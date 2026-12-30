/* ========================================================================= */
/**
 * @file wlmnetmon.c
 *
 * Network monitor dock-app, in the spirit of wmnd: Shows the interface
 * name, current receive and transmit rates, and a history graph with
 * received traffic growing upwards and transmitted traffic growing downwards
 * from a center line. The graph scales automatically.
 *
 * Left-click cycles through the available interfaces.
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
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wlm_dockapp.h"

/* == Declarations ========================================================= */

/** Number of history samples kept. Enough for 4x scale. */
#define HISTORY_SIZE 256
/** Maximum length of an interface name, including NUL. */
#define IFNAME_SIZE 32

/** State of the network monitor. */
typedef struct {
    /** Interface name from the commandline, or NULL/empty for automatic. */
    char                      *ifname_arg_ptr;
    /** Update interval, in milliseconds. */
    uint32_t                  interval_msec;
    /** Currently monitored interface. */
    char                      ifname[IFNAME_SIZE];
    /** Previous byte counters. */
    uint64_t                  prev_rx, prev_tx;
    /** Time of the previous sample, in usec. */
    uint64_t                  prev_usec;
    /** Whether the previous counters are valid. */
    bool                      have_prev;
    /** History of receive rates, in bytes/s. Index 0 is the newest. */
    double                    rx_hist[HISTORY_SIZE];
    /** History of transmit rates, in bytes/s. */
    double                    tx_hist[HISTORY_SIZE];
    /** Whether the interface was found in the most recent sample. */
    bool                      present;
} netmon_state_t;

/** Color for received traffic. */
static const uint32_t _color_rx = 0xff30d060;
/** Color for transmitted traffic. */
static const uint32_t _color_tx = 0xffe08030;
/** Color for text. */
static const uint32_t _color_text = WLM_DOCKAPP_COLOR_LCD;

/** Application state. */
static netmon_state_t _state;

/** Commandline arguments. */
static const bs_arg_t _args[] = {
    BS_ARG_STRING("interface", "Network interface to monitor. Default: The "
                  "busiest non-loopback interface.", "", &_state.ifname_arg_ptr),
    BS_ARG_UINT32("interval", "Update interval, in milliseconds.",
                  1000, 100, 60000, &_state.interval_msec),
    BS_ARG_SENTINEL(),
};

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/**
 * Iterates over /proc/net/dev.
 *
 * @param callback            Called for each interface. Return false to stop.
 * @param ud_ptr
 *
 * @return false if /proc/net/dev could not be read.
 */
static bool _for_each_interface(
    bool (*callback)(const char *name_ptr, uint64_t rx, uint64_t tx,
                     void *ud_ptr),
    void *ud_ptr)
{
    FILE *fp = fopen("/proc/net/dev", "r");
    if (NULL == fp) return false;

    char line[512];
    while (NULL != fgets(line, sizeof(line), fp)) {
        char *colon_ptr = strchr(line, ':');
        if (NULL == colon_ptr) continue;  // Header lines.
        *colon_ptr = '\0';
        char *name_ptr = line;
        while (' ' == *name_ptr) name_ptr++;

        uint64_t f[9];
        if (9 != sscanf(colon_ptr + 1,
                        "%" SCNu64 " %" SCNu64 " %" SCNu64 " %" SCNu64
                        " %" SCNu64 " %" SCNu64 " %" SCNu64 " %" SCNu64
                        " %" SCNu64,
                        &f[0], &f[1], &f[2], &f[3], &f[4], &f[5], &f[6],
                        &f[7], &f[8])) continue;
        if (!callback(name_ptr, f[0], f[8], ud_ptr)) break;
    }
    fclose(fp);
    return true;
}

/** Context for finding the busiest interface. */
typedef struct {
    /** Name of the busiest interface found so far. */
    char                      name[IFNAME_SIZE];
    /** Its total byte count. */
    uint64_t                  bytes;
} busiest_t;

/* ------------------------------------------------------------------------- */
/** Callback: Keeps track of the busiest non-loopback interface. */
static bool _find_busiest(const char *name_ptr, uint64_t rx, uint64_t tx,
                          void *ud_ptr)
{
    busiest_t *b = ud_ptr;
    if (0 == strcmp(name_ptr, "lo")) return true;
    if ('\0' == b->name[0] || rx + tx > b->bytes) {
        snprintf(b->name, sizeof(b->name), "%s", name_ptr);
        b->bytes = rx + tx;
    }
    return true;
}

/** Context for cycling to the next interface. */
typedef struct {
    /** Current interface name. */
    const char                *current_ptr;
    /** Name of the first interface listed. */
    char                      first[IFNAME_SIZE];
    /** Name of the interface following `current_ptr`. */
    char                      next[IFNAME_SIZE];
    /** Whether `current_ptr` was seen. */
    bool                      seen_current;
} cycle_t;

/* ------------------------------------------------------------------------- */
/** Callback: Finds the interface after the current one. */
static bool _find_next(const char *name_ptr,
                       __UNUSED__ uint64_t rx, __UNUSED__ uint64_t tx,
                       void *ud_ptr)
{
    cycle_t *c = ud_ptr;
    if ('\0' == c->first[0]) snprintf(c->first, sizeof(c->first), "%s", name_ptr);
    if (c->seen_current) {
        snprintf(c->next, sizeof(c->next), "%s", name_ptr);
        return false;
    }
    if (0 == strcmp(name_ptr, c->current_ptr)) c->seen_current = true;
    return true;
}

/** Context for reading one interface's counters. */
typedef struct {
    /** Interface name. */
    const char                *name_ptr;
    /** Received bytes. */
    uint64_t                  rx;
    /** Transmitted bytes. */
    uint64_t                  tx;
    /** Whether the interface was found. */
    bool                      found;
} lookup_t;

/* ------------------------------------------------------------------------- */
/** Callback: Reads counters of the interface with the given name. */
static bool _lookup(const char *name_ptr, uint64_t rx, uint64_t tx,
                    void *ud_ptr)
{
    lookup_t *l = ud_ptr;
    if (0 != strcmp(name_ptr, l->name_ptr)) return true;
    l->rx = rx;
    l->tx = tx;
    l->found = true;
    return false;
}

/* ------------------------------------------------------------------------- */
/** Switches to interface `name_ptr`, and resets the history. */
static void _select_interface(netmon_state_t *s, const char *name_ptr)
{
    snprintf(s->ifname, sizeof(s->ifname), "%s", name_ptr);
    memset(s->rx_hist, 0, sizeof(s->rx_hist));
    memset(s->tx_hist, 0, sizeof(s->tx_hist));
    s->have_prev = false;
}

/* ------------------------------------------------------------------------- */
/** Takes a sample, and pushes it onto the history. */
static bool _update(void *state_ptr)
{
    netmon_state_t *s = state_ptr;
    lookup_t l = { .name_ptr = s->ifname };
    _for_each_interface(_lookup, &l);
    uint64_t now = bs_usec();
    s->present = l.found;

    double rx_rate = 0, tx_rate = 0;
    if (l.found && s->have_prev && now > s->prev_usec) {
        double dt = (now - s->prev_usec) / 1e6;
        // Counters may reset, eg. when the interface is re-created.
        if (l.rx >= s->prev_rx) rx_rate = (l.rx - s->prev_rx) / dt;
        if (l.tx >= s->prev_tx) tx_rate = (l.tx - s->prev_tx) / dt;
    }
    s->have_prev = l.found;
    s->prev_rx = l.rx;
    s->prev_tx = l.tx;
    s->prev_usec = now;

    memmove(&s->rx_hist[1], &s->rx_hist[0],
            (HISTORY_SIZE - 1) * sizeof(double));
    memmove(&s->tx_hist[1], &s->tx_hist[0],
            (HISTORY_SIZE - 1) * sizeof(double));
    s->rx_hist[0] = rx_rate;
    s->tx_hist[0] = tx_rate;
    return true;
}

/* ------------------------------------------------------------------------- */
/** Initializes: Picks the interface, and primes the counters. */
static bool _init(void *state_ptr)
{
    netmon_state_t *s = state_ptr;
    if (NULL != s->ifname_arg_ptr && '\0' != s->ifname_arg_ptr[0]) {
        _select_interface(s, s->ifname_arg_ptr);
    } else {
        busiest_t b = {};
        if (!_for_each_interface(_find_busiest, &b)) {
            bs_log(BS_ERROR | BS_ERRNO, "Failed to read /proc/net/dev");
            return false;
        }
        _select_interface(s, '\0' != b.name[0] ? b.name : "lo");
    }
    _update(s);
    s->rx_hist[0] = 0;
    s->tx_hist[0] = 0;
    return true;
}

/* ------------------------------------------------------------------------- */
/** Draws the monitor. */
static void _draw(void *state_ptr, cairo_t *cairo_ptr,
                  unsigned width, unsigned height)
{
    netmon_state_t *s = state_ptr;
    wlm_dockapp_scale(cairo_ptr, width, height);
    wlm_dockapp_draw_panel(cairo_ptr, 2, 2, 60, 60, WLM_DOCKAPP_COLOR_PANEL);

    // Interface name, dimmed if not present.
    char name[9];
    snprintf(name, sizeof(name), "%.8s", s->ifname);
    wlm_dockapp_draw_text(cairo_ptr, 5, 10, 7,
                          s->present ? _color_text : WLM_DOCKAPP_COLOR_LCD_DIM,
                          name);

    // Graph area. Drawn in device pixels, one sample per pixel column, so
    // that bars stay crisp at any icon size.
    double gx0 = 4, gy0 = 13, gx1 = 60, gy1 = 39;
    cairo_user_to_device(cairo_ptr, &gx0, &gy0);
    cairo_user_to_device(cairo_ptr, &gx1, &gy1);
    int x0 = (int)lround(gx0), y0 = (int)lround(gy0);
    int x1 = (int)lround(gx1), y1 = (int)lround(gy1);
    int samples = x1 - x0;
    if (samples > HISTORY_SIZE) samples = HISTORY_SIZE;
    int half = (y1 - y0) / 2;
    int mid = y0 + half;

    double max = 1024.0;  // Floor of the scale: 1 KiB/s.
    for (int i = 0; i < samples; ++i) {
        if (s->rx_hist[i] > max) max = s->rx_hist[i];
        if (s->tx_hist[i] > max) max = s->tx_hist[i];
    }

    cairo_save(cairo_ptr);
    cairo_identity_matrix(cairo_ptr);
    cairo_set_source_argb8888(cairo_ptr, WLM_DOCKAPP_COLOR_LCD_DIM);
    cairo_rectangle(cairo_ptr, x0, mid, samples, 1);
    cairo_fill(cairo_ptr);
    for (int i = 0; i < samples; ++i) {
        int x = x0 + samples - 1 - i;
        int rx = (int)lround(s->rx_hist[i] / max * (half - 1));
        int tx = (int)lround(s->tx_hist[i] / max * (half - 1));
        if (0 == rx && 0 < s->rx_hist[i]) rx = 1;
        if (0 == tx && 0 < s->tx_hist[i]) tx = 1;
        if (0 < rx) {
            cairo_set_source_argb8888(cairo_ptr, _color_rx);
            cairo_rectangle(cairo_ptr, x, mid - rx, 1, rx);
            cairo_fill(cairo_ptr);
        }
        if (0 < tx) {
            cairo_set_source_argb8888(cairo_ptr, _color_tx);
            cairo_rectangle(cairo_ptr, x, mid + 1, 1, tx);
            cairo_fill(cairo_ptr);
        }
    }
    cairo_restore(cairo_ptr);

    // Current rates, right-aligned, with arrows as direction markers.
    char buf[16];
    wlm_dockapp_format_rate(buf, sizeof(buf), s->rx_hist[0]);
    cairo_set_source_argb8888(cairo_ptr, _color_rx);
    cairo_move_to(cairo_ptr, 5, 43.5);
    cairo_line_to(cairo_ptr, 12, 43.5);
    cairo_line_to(cairo_ptr, 8.5, 49);
    cairo_close_path(cairo_ptr);
    cairo_fill(cairo_ptr);
    wlm_dockapp_draw_text(cairo_ptr, 59 - wlm_dockapp_text_width(
                              cairo_ptr, 7, buf), 50, 7, _color_text, buf);

    wlm_dockapp_format_rate(buf, sizeof(buf), s->tx_hist[0]);
    cairo_set_source_argb8888(cairo_ptr, _color_tx);
    cairo_move_to(cairo_ptr, 5, 59);
    cairo_line_to(cairo_ptr, 12, 59);
    cairo_line_to(cairo_ptr, 8.5, 53.5);
    cairo_close_path(cairo_ptr);
    cairo_fill(cairo_ptr);
    wlm_dockapp_draw_text(cairo_ptr, 59 - wlm_dockapp_text_width(
                              cairo_ptr, 7, buf), 60, 7, _color_text, buf);
}

/* ------------------------------------------------------------------------- */
/** Cycles interfaces on left-click. */
static bool _button(void *state_ptr,
                    __UNUSED__ double x, __UNUSED__ double y,
                    uint32_t button, bool pressed)
{
    netmon_state_t *s = state_ptr;
    if (BTN_LEFT != button || !pressed) return false;
    cycle_t c = { .current_ptr = s->ifname };
    _for_each_interface(_find_next, &c);
    const char *next_ptr = '\0' != c.next[0] ? c.next : c.first;
    if ('\0' == next_ptr[0]) return false;
    _select_interface(s, next_ptr);
    _update(s);
    s->rx_hist[0] = 0;
    s->tx_hist[0] = 0;
    return true;
}

/* == Main program ========================================================= */
/** Main program. */
int main(int argc, const char **argv)
{
    const wlm_dockapp_config_t config = {
        .app_id_ptr = "wlmaker.wlmnetmon",
        .args_ptr = _args,
        .interval_msec_ptr = &_state.interval_msec,
        .init_fn = _init,
        .update_fn = _update,
        .draw_fn = _draw,
        .button_fn = _button,
        .state_ptr = &_state,
    };
    return wlm_dockapp_run(argc, argv, &config);
}

/* == End of wlmnetmon.c =================================================== */
