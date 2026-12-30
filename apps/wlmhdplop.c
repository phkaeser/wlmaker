/* ========================================================================= */
/**
 * @file wlmhdplop.c
 *
 * Disk activity dock-app, in the spirit of wmhdplop: Disk reads and writes
 * make "plops" -- ripples spreading on a dark surface, cyan for reads and
 * orange for writes, more and larger with higher throughput. Shows the
 * current read and write rates, the hottest drive's temperature, and lights
 * up a marker on swap activity.
 *
 * Throughput is summed over physical disks (block devices backed by a
 * device), or taken from the disk given by `--disk`.
 *
 * @copyright
 * Copyright (c) 2026 Philipp Kaeser (kaeser@gubbe.ch)
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * https://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <cairo.h>
#include <inttypes.h>
#include <libbase/libbase.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "wlm_dockapp.h"

/* == Declarations ========================================================= */

/** Maximum number of plops alive at a time. */
#define MAX_PLOPS 64
/** Maximum number of hwmon devices scanned for drive temperatures. */
#define MAX_HWMON 64

/** A plop: An expanding, fading ripple. */
typedef struct {
    /** Center, in 64x64 coordinates. */
    double                    x, y;
    /** Current radius. */
    double                    r;
    /** Final radius. */
    double                    r_max;
    /** Whether it is a write (else: a read). */
    bool                      write;
    /** Whether it is in use. */
    bool                      active;
} plop_t;

/** State of the disk monitor. */
typedef struct {
    /** Disk to monitor, or empty for all physical disks. */
    char                      *disk_ptr;
    /** Whether to show the drive temperature. */
    bool                      show_temp;

    /** Previous sector counters. */
    uint64_t                  prev_read, prev_written;
    /** Previous swap page counters. */
    uint64_t                  prev_swap;
    /** Time of the previous sample, in usec. */
    uint64_t                  prev_usec;
    /** Whether the previous counters are valid. */
    bool                      have_prev;

    /** Current read rate, bytes/s. */
    double                    read_rate;
    /** Current write rate, bytes/s. */
    double                    write_rate;
    /** Whether swapping happened in the most recent interval. */
    bool                      swapping;
    /** Hottest drive temperature, in °C. Negative if unavailable. */
    int                       temp_c;

    /** Spawn budgets for read and write plops. */
    double                    read_acc, write_acc;
    /** The plops. */
    plop_t                    plops[MAX_PLOPS];
} hdplop_state_t;

/** Frame interval, in microseconds. */
static const uint64_t _frame_usec = 40000;
/** Sampling interval, in microseconds. */
static const uint64_t _sample_usec = 500000;
/** Animation area: Left, top, right, bottom, in 64x64 coordinates. */
static const double _area[4] = { 4, 13, 60, 41 };
/** Color of reads. */
static const uint32_t _color_read = 0xff40d0ff;
/** Color of writes. */
static const uint32_t _color_write = 0xffff9030;

/** Application state. */
static hdplop_state_t _state;

/** Commandline arguments. */
static const bs_arg_t _args[] = {
    BS_ARG_STRING("disk", "Disk to monitor, eg. nvme0n1 or sda. Default: All "
                  "physical disks.", "", &_state.disk_ptr),
    BS_ARG_BOOL("temp", "Show the hottest drive's temperature, from the "
                "drivetemp or nvme hwmon sensors.", true, &_state.show_temp),
    BS_ARG_SENTINEL(),
};

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/** @return A random number in [0, 1). */
static double _rnd(void)
{
    return (double)rand() / ((double)RAND_MAX + 1.0);
}

/* ------------------------------------------------------------------------- */
/** @return Whether `name_ptr` is a physical disk, ie. has a backing device. */
static bool _is_physical_disk(const char *name_ptr)
{
    char path[512];
    snprintf(path, sizeof(path), "/sys/block/%s/device", name_ptr);
    return 0 == access(path, F_OK);
}

/* ------------------------------------------------------------------------- */
/**
 * Reads sectors read & written, summed over the monitored disks.
 *
 * @return false if /proc/diskstats could not be read.
 */
static bool _read_diskstats(const hdplop_state_t *s,
                            uint64_t *read_ptr, uint64_t *written_ptr)
{
    FILE *fp = fopen("/proc/diskstats", "r");
    if (NULL == fp) return false;

    *read_ptr = 0;
    *written_ptr = 0;
    char line[512];
    while (NULL != fgets(line, sizeof(line), fp)) {
        char name[64];
        uint64_t f[7];
        // major minor name reads merged sectors ms writes merged sectors.
        if (8 != sscanf(line, " %*u %*u %63s %" SCNu64 " %" SCNu64 " %" SCNu64
                        " %" SCNu64 " %" SCNu64 " %" SCNu64 " %" SCNu64,
                        name, &f[0], &f[1], &f[2], &f[3], &f[4], &f[5],
                        &f[6])) continue;
        if ('\0' != s->disk_ptr[0]) {
            if (0 != strcmp(name, s->disk_ptr)) continue;
        } else if (!_is_physical_disk(name)) {
            continue;
        }
        *read_ptr += f[2];
        *written_ptr += f[6];
    }
    fclose(fp);
    return true;
}

/* ------------------------------------------------------------------------- */
/** @return Pages swapped in + out, or 0 if unavailable. */
static uint64_t _read_swap_pages(void)
{
    FILE *fp = fopen("/proc/vmstat", "r");
    if (NULL == fp) return 0;
    uint64_t total = 0, v;
    char line[128];
    while (NULL != fgets(line, sizeof(line), fp)) {
        if (1 == sscanf(line, "pswpin %" SCNu64, &v) ||
            1 == sscanf(line, "pswpout %" SCNu64, &v)) {
            total += v;
        }
    }
    fclose(fp);
    return total;
}

/* ------------------------------------------------------------------------- */
/** @return The hottest drive temperature in °C, or -1 if unavailable. */
static int _read_drive_temp(void)
{
    int hottest = -1;
    for (int i = 0; i < MAX_HWMON; ++i) {
        char path[128], name[64];
        snprintf(path, sizeof(path), "/sys/class/hwmon/hwmon%d/name", i);
        FILE *fp = fopen(path, "r");
        if (NULL == fp) continue;
        bool ok = (NULL != fgets(name, sizeof(name), fp));
        fclose(fp);
        if (!ok) continue;
        name[strcspn(name, "\n")] = '\0';
        if (0 != strcmp(name, "drivetemp") && 0 != strcmp(name, "nvme")) {
            continue;
        }

        snprintf(path, sizeof(path), "/sys/class/hwmon/hwmon%d/temp1_input", i);
        fp = fopen(path, "r");
        if (NULL == fp) continue;
        long milli;
        if (1 == fscanf(fp, "%ld", &milli) && milli / 1000 > hottest) {
            hottest = (int)(milli / 1000);
        }
        fclose(fp);
    }
    return hottest;
}

/* ------------------------------------------------------------------------- */
/** Takes a sample of disk and swap counters. */
static void _sample(hdplop_state_t *s)
{
    uint64_t read, written;
    uint64_t now = bs_usec();
    uint64_t swap = _read_swap_pages();
    if (!_read_diskstats(s, &read, &written)) return;

    if (s->have_prev && now > s->prev_usec) {
        double dt = (now - s->prev_usec) / 1e6;
        // Sectors in /proc/diskstats are always 512 bytes.
        s->read_rate = read >= s->prev_read ?
            (read - s->prev_read) * 512.0 / dt : 0;
        s->write_rate = written >= s->prev_written ?
            (written - s->prev_written) * 512.0 / dt : 0;
        s->swapping = swap > s->prev_swap;
    }
    s->prev_read = read;
    s->prev_written = written;
    s->prev_swap = swap;
    s->prev_usec = now;
    s->have_prev = true;
    if (s->show_temp) s->temp_c = _read_drive_temp();
}

/* ------------------------------------------------------------------------- */
/** Initializes: Primes counters. */
static bool _init(void *state_ptr)
{
    hdplop_state_t *s = state_ptr;
    srand((unsigned)bs_usec());
    s->temp_c = -1;
    _sample(s);
    if (!s->have_prev) {
        bs_log(BS_ERROR | BS_ERRNO, "Failed to read /proc/diskstats");
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/** Spawns a plop. `intensity` in [0, 1] scales its size. */
static void _spawn(hdplop_state_t *s, bool write, double intensity)
{
    for (int i = 0; i < MAX_PLOPS; ++i) {
        plop_t *p = &s->plops[i];
        if (p->active) continue;
        p->active = true;
        p->write = write;
        p->x = _area[0] + 3 + _rnd() * (_area[2] - _area[0] - 6);
        p->y = _area[1] + 3 + _rnd() * (_area[3] - _area[1] - 6);
        p->r = 0.5;
        p->r_max = 4.0 + intensity * (8.0 + 6.0 * _rnd());
        return;
    }
}

/* ------------------------------------------------------------------------- */
/**
 * Maps a rate to [0, 1] on a log scale: 4 KiB/s -> 0, 400 MiB/s -> 1.
 */
static double _intensity(double rate)
{
    if (rate < 4096.0) return 0;
    double v = log10(rate / 4096.0) / 5.0;
    return v > 1.0 ? 1.0 : v;
}

/* ------------------------------------------------------------------------- */
/** Samples periodically, spawns and grows plops. */
static bool _update(void *state_ptr)
{
    hdplop_state_t *s = state_ptr;
    if (bs_usec() - s->prev_usec >= _sample_usec) _sample(s);

    // Up to ~15 plops per second per direction, at high throughput.
    double ri = _intensity(s->read_rate), wi = _intensity(s->write_rate);
    s->read_acc += 0 < ri ? 0.05 + 0.55 * ri : 0;
    s->write_acc += 0 < wi ? 0.05 + 0.55 * wi : 0;
    while (s->read_acc >= 1.0) {
        s->read_acc -= 1.0;
        _spawn(s, false, ri);
    }
    while (s->write_acc >= 1.0) {
        s->write_acc -= 1.0;
        _spawn(s, true, wi);
    }

    for (int i = 0; i < MAX_PLOPS; ++i) {
        plop_t *p = &s->plops[i];
        if (!p->active) continue;
        p->r += 0.35 + 0.04 * p->r;
        if (p->r >= p->r_max) p->active = false;
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/** Draws the monitor. */
static void _draw(void *state_ptr, cairo_t *cairo_ptr,
                  unsigned width, unsigned height)
{
    hdplop_state_t *s = state_ptr;
    wlm_dockapp_scale(cairo_ptr, width, height);
    wlm_dockapp_draw_panel(cairo_ptr, 2, 2, 60, 60, WLM_DOCKAPP_COLOR_PANEL);

    char buf[16];
    if (0 <= s->temp_c) {
        snprintf(buf, sizeof(buf), "%d°C", s->temp_c);
        uint32_t color = s->temp_c >= 60 ? 0xffff5050 :
            (s->temp_c >= 50 ? 0xffffc040 : WLM_DOCKAPP_COLOR_LCD);
        wlm_dockapp_draw_text(cairo_ptr, 5, 10, 7, color, buf);
    } else {
        wlm_dockapp_draw_text(cairo_ptr, 5, 10, 7, WLM_DOCKAPP_COLOR_LCD,
                              '\0' != s->disk_ptr[0] ? s->disk_ptr : "disk");
    }
    wlm_dockapp_draw_text(
        cairo_ptr, 59 - wlm_dockapp_text_width(cairo_ptr, 7, "SW"), 10, 7,
        s->swapping ? 0xffff5050 : WLM_DOCKAPP_COLOR_LCD_DIM, "SW");

    // The plops, clipped to the animation area.
    cairo_save(cairo_ptr);
    cairo_rectangle(cairo_ptr, _area[0], _area[1],
                    _area[2] - _area[0], _area[3] - _area[1]);
    cairo_clip(cairo_ptr);
    cairo_set_source_rgb(cairo_ptr, 0.02, 0.03, 0.06);
    cairo_paint(cairo_ptr);
    for (int i = 0; i < MAX_PLOPS; ++i) {
        const plop_t *p = &s->plops[i];
        if (!p->active) continue;
        double fade = 1.0 - p->r / p->r_max;
        uint32_t c = p->write ? _color_write : _color_read;
        double r = ((c >> 16) & 0xff) / 255.0;
        double g = ((c >> 8) & 0xff) / 255.0;
        double b = (c & 0xff) / 255.0;
        // A bright drop at first, then a spreading ring.
        if (p->r < 2.0) {
            cairo_set_source_rgba(cairo_ptr, r, g, b, fade);
            cairo_arc(cairo_ptr, p->x, p->y, 1.2, 0, 2 * M_PI);
            cairo_fill(cairo_ptr);
        }
        cairo_set_source_rgba(cairo_ptr, r, g, b, fade);
        cairo_set_line_width(cairo_ptr, 1.0);
        cairo_arc(cairo_ptr, p->x, p->y, p->r, 0, 2 * M_PI);
        cairo_stroke(cairo_ptr);
        cairo_set_source_rgba(cairo_ptr, r, g, b, 0.4 * fade);
        cairo_set_line_width(cairo_ptr, 0.7);
        cairo_arc(cairo_ptr, p->x, p->y, p->r * 0.6, 0, 2 * M_PI);
        cairo_stroke(cairo_ptr);
    }
    cairo_restore(cairo_ptr);

    // Read and write rates.
    wlm_dockapp_draw_text(cairo_ptr, 5, 50, 7, _color_read, "R");
    wlm_dockapp_format_rate(buf, sizeof(buf), s->read_rate);
    wlm_dockapp_draw_text(
        cairo_ptr, 59 - wlm_dockapp_text_width(cairo_ptr, 7, buf), 50, 7,
        WLM_DOCKAPP_COLOR_LCD, buf);
    wlm_dockapp_draw_text(cairo_ptr, 5, 60, 7, _color_write, "W");
    wlm_dockapp_format_rate(buf, sizeof(buf), s->write_rate);
    wlm_dockapp_draw_text(
        cairo_ptr, 59 - wlm_dockapp_text_width(cairo_ptr, 7, buf), 60, 7,
        WLM_DOCKAPP_COLOR_LCD, buf);
}

/* == Main program ========================================================= */
/** Main program. */
int main(int argc, const char **argv)
{
    const wlm_dockapp_config_t config = {
        .app_id_ptr = "wlmaker.wlmhdplop",
        .args_ptr = _args,
        .interval_usec = _frame_usec,
        .init_fn = _init,
        .update_fn = _update,
        .draw_fn = _draw,
        .state_ptr = &_state,
    };
    return wlm_dockapp_run(argc, argv, &config);
}

/* == End of wlmhdplop.c =================================================== */
