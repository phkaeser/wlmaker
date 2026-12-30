/* ========================================================================= */
/**
 * @file wlmweather.c
 *
 * Weather dock-app, in the spirit of wmweather+: Periodically fetches the
 * current METAR observation for an ICAO station from NOAA, and shows
 * conditions, temperature, wind, pressure and relative humidity.
 *
 * Fetching is delegated to `curl`, run as a child process, so the dock-app
 * never blocks on the network. Left-click triggers an immediate refresh.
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
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <libbase/libbase.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "wlm_dockapp.h"

/* == Declarations ========================================================= */

/** URL template for NOAA's current METAR, per station. */
#define METAR_URL \
    "https://tgftp.nws.noaa.gov/data/observations/metar/stations/%s.TXT"

/** Maximum size of a response. */
#define RESPONSE_SIZE 4096

/** Coarse classification of the conditions, for the pictogram. */
typedef enum {
    COND_UNKNOWN,
    COND_CLEAR,
    COND_PARTLY,
    COND_CLOUDY,
    COND_FOG,
    COND_RAIN,
    COND_SNOW,
    COND_THUNDER,
} condition_t;

/** A parsed observation. */
typedef struct {
    /** Whether the observation is valid. */
    bool                      valid;
    /** Observation time, "HH:MM" UTC. */
    char                      time[8];
    /** Temperature, in °C. */
    double                    temp_c;
    /** Dew point, in °C. */
    double                    dew_c;
    /** Whether temperature & dew point are available. */
    bool                      have_temp;
    /** Wind direction, in degrees. Negative if variable. */
    int                       wind_dir;
    /** Wind speed, in knots. */
    double                    wind_kt;
    /** Gust speed, in knots. 0 if none. */
    double                    gust_kt;
    /** Whether wind is available. */
    bool                      have_wind;
    /** Pressure, in hPa. */
    double                    pressure_hpa;
    /** Whether pressure is available. */
    bool                      have_pressure;
    /** Conditions. */
    condition_t               condition;
} observation_t;

/** State of the weather app. */
typedef struct {
    /** ICAO station identifier. */
    char                      *station_ptr;
    /** Refresh interval, in minutes. */
    uint32_t                  refresh_min;
    /** Whether to use metric units. */
    bool                      metric;

    /** Most recent observation. */
    observation_t             obs;
    /** Error message to show, or NULL. */
    const char                *error_ptr;

    /** PID of the running fetch, or 0. */
    pid_t                     child_pid;
    /** Read end of the pipe from the child, or -1. */
    int                       pipe_fd;
    /** Response buffer. */
    char                      response[RESPONSE_SIZE];
    /** Bytes in `response`. */
    size_t                    response_len;
    /** Time of the next scheduled fetch, in usec. */
    uint64_t                  next_fetch_usec;
    /** Time when the running fetch was started, in usec. */
    uint64_t                  fetch_start_usec;
} weather_state_t;

/** Text color. */
static const uint32_t _color_text = WLM_DOCKAPP_COLOR_LCD;
/** Color for the big temperature. */
static const uint32_t _color_temp = 0xffe8e8e8;
/** Timeout for a fetch, in usec. */
static const uint64_t _fetch_timeout_usec = 60 * 1000000ULL;
/** Retry delay after a failed fetch, in usec. */
static const uint64_t _retry_usec = 120 * 1000000ULL;

/** Application state. */
static weather_state_t _state = { .pipe_fd = -1 };

/** Commandline arguments. */
static const bs_arg_t _args[] = {
    BS_ARG_STRING("station", "ICAO identifier of the weather station, eg. "
                  "LSZH, KSFO or EGLL.", "LSZH", &_state.station_ptr),
    BS_ARG_UINT32("refresh", "Refresh interval, in minutes.",
                  15, 5, 1440, &_state.refresh_min),
    BS_ARG_BOOL("metric", "Use metric units (°C, km/h, hPa). Otherwise: "
                "°F, mph, inHg.", true, &_state.metric),
    BS_ARG_SENTINEL(),
};

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/** Parses a METAR temperature, like "12" or "M03". */
static bool _parse_temp(const char *p, const char *end_ptr, double *t_ptr)
{
    bool neg = false;
    if ('M' == *p) { neg = true; p++; }
    if (end_ptr - p != 2 || !isdigit(p[0]) || !isdigit(p[1])) return false;
    *t_ptr = (p[0] - '0') * 10 + (p[1] - '0');
    if (neg) *t_ptr = -*t_ptr;
    return true;
}

/* ------------------------------------------------------------------------- */
/** Returns whether all characters in [p, p + n) are digits. */
static bool _digits(const char *p, size_t n)
{
    for (size_t i = 0; i < n; ++i) if (!isdigit((unsigned char)p[i])) return false;
    return true;
}

/* ------------------------------------------------------------------------- */
/**
 * Parses NOAA's station file: A "YYYY/MM/DD HH:MM" line, then the METAR.
 *
 * @param text_ptr
 * @param obs_ptr
 *
 * @return true if a METAR line was found and parsed.
 */
static bool _parse_metar(const char *text_ptr, observation_t *obs_ptr)
{
    memset(obs_ptr, 0, sizeof(*obs_ptr));
    obs_ptr->condition = COND_UNKNOWN;

    int year, month, day, hour, minute;
    if (5 != sscanf(text_ptr, "%d/%d/%d %d:%d",
                    &year, &month, &day, &hour, &minute)) return false;
    snprintf(obs_ptr->time, sizeof(obs_ptr->time), "%02d:%02d",
             hour % 24, minute % 60);
    const char *line_ptr = strchr(text_ptr, '\n');
    if (NULL == line_ptr) return false;
    line_ptr++;

    int cloud_rank = -1;  // -1: unknown, 0: clear, 1: few/sct, 2: bkn/ovc.
    condition_t wx = COND_UNKNOWN;
    int token_idx = 0;
    const char *p = line_ptr;
    while ('\0' != *p && '\n' != *p) {
        while (' ' == *p) p++;
        const char *start = p;
        while ('\0' != *p && ' ' != *p && '\n' != *p) p++;
        size_t len = p - start;
        if (0 == len) break;
        token_idx++;
        if (1 == token_idx) continue;  // Station.

        // Remarks and trend forecasts are not part of the observation.
        if ((len == 3 && 0 == strncmp(start, "RMK", 3)) ||
            (len == 5 && 0 == strncmp(start, "TEMPO", 5)) ||
            (len == 5 && 0 == strncmp(start, "BECMG", 5)) ||
            (len == 5 && 0 == strncmp(start, "NOSIG", 5))) break;

        // Wind: dddff(Ggg)KT, VRBffKT, or MPS.
        const char *unit_ptr = NULL;
        double unit = 1.0;
        if (len >= 7 && 0 == strncmp(start + len - 2, "KT", 2)) {
            unit_ptr = start + len - 2;
        } else if (len >= 8 && 0 == strncmp(start + len - 3, "MPS", 3)) {
            unit_ptr = start + len - 3;
            unit = 1.943844;
        }
        if (NULL != unit_ptr &&
            (_digits(start, 3) || 0 == strncmp(start, "VRB", 3))) {
            obs_ptr->wind_dir = isdigit((unsigned char)start[0]) ?
                (start[0] - '0') * 100 + (start[1] - '0') * 10 +
                (start[2] - '0') : -1;
            const char *g_ptr = memchr(start, 'G', unit_ptr - start);
            obs_ptr->wind_kt = strtol(start + 3, NULL, 10) * unit;
            if (NULL != g_ptr) obs_ptr->gust_kt = strtol(g_ptr + 1, NULL, 10) * unit;
            obs_ptr->have_wind = true;
            continue;
        }

        // Temperature / dew point: TT/DD, with M prefix for negative.
        const char *slash_ptr = memchr(start, '/', len);
        if (NULL != slash_ptr && len >= 5 && len <= 7 &&
            _parse_temp(start, slash_ptr, &obs_ptr->temp_c) &&
            _parse_temp(slash_ptr + 1, start + len, &obs_ptr->dew_c)) {
            obs_ptr->have_temp = true;
            continue;
        }

        // Pressure: Qhhhh (hPa) or Annnn (inHg * 100).
        if (5 == len && 'Q' == start[0] && _digits(start + 1, 4)) {
            obs_ptr->pressure_hpa = atoi(start + 1);
            obs_ptr->have_pressure = true;
            continue;
        }
        if (5 == len && 'A' == start[0] && _digits(start + 1, 4)) {
            obs_ptr->pressure_hpa = atoi(start + 1) / 100.0 * 33.8639;
            obs_ptr->have_pressure = true;
            continue;
        }

        // Clouds.
        if (0 == strncmp(start, "CAVOK", 5) || 0 == strncmp(start, "CLR", 3) ||
            0 == strncmp(start, "SKC", 3) || 0 == strncmp(start, "NSC", 3) ||
            0 == strncmp(start, "NCD", 3)) {
            if (cloud_rank < 0) cloud_rank = 0;
            continue;
        }
        if (len >= 6 && _digits(start + 3, 3)) {
            if (0 == strncmp(start, "FEW", 3) || 0 == strncmp(start, "SCT", 3)) {
                if (cloud_rank < 1) cloud_rank = 1;
                continue;
            }
            if (0 == strncmp(start, "BKN", 3) || 0 == strncmp(start, "OVC", 3)) {
                cloud_rank = 2;
                continue;
            }
        }

        // Vertical visibility: Obscured sky.
        if (len >= 5 && 0 == strncmp(start, "VV", 2) && _digits(start + 2, 3)) {
            cloud_rank = 2;
            continue;
        }

        // Present weather. Skip vicinity reports (VC) and "recent" (RE).
        if (0 == strncmp(start, "VC", 2) || 0 == strncmp(start, "RE", 2)) {
            continue;
        }
        char tok[16];
        snprintf(tok, sizeof(tok), "%.*s", (int)(len < 15 ? len : 15), start);
        condition_t c = COND_UNKNOWN;
        if (NULL != strstr(tok, "TS")) c = COND_THUNDER;
        else if (NULL != strstr(tok, "SN") || NULL != strstr(tok, "SG") ||
                 NULL != strstr(tok, "PL") || NULL != strstr(tok, "GR") ||
                 NULL != strstr(tok, "GS")) c = COND_SNOW;
        else if (NULL != strstr(tok, "RA") || NULL != strstr(tok, "DZ") ||
                 NULL != strstr(tok, "UP")) c = COND_RAIN;
        else if ((NULL != strstr(tok, "FG") || NULL != strstr(tok, "BR") ||
                  NULL != strstr(tok, "HZ")) && len <= 6) c = COND_FOG;
        if (c > wx) wx = c;
    }

    if (COND_UNKNOWN != wx) {
        obs_ptr->condition = wx;
    } else if (2 == cloud_rank) {
        obs_ptr->condition = COND_CLOUDY;
    } else if (1 == cloud_rank) {
        obs_ptr->condition = COND_PARTLY;
    } else if (0 == cloud_rank) {
        obs_ptr->condition = COND_CLEAR;
    }
    obs_ptr->valid = obs_ptr->have_temp || obs_ptr->have_wind ||
        obs_ptr->have_pressure;
    return obs_ptr->valid;
}

/* ------------------------------------------------------------------------- */
/** Starts a fetch via curl, unless one is running. */
static void _start_fetch(weather_state_t *s)
{
    if (0 != s->child_pid) return;

    char url[256];
    snprintf(url, sizeof(url), METAR_URL, s->station_ptr);
    int fds[2];
    if (0 != pipe(fds)) {
        bs_log(BS_ERROR | BS_ERRNO, "Failed pipe()");
        s->error_ptr = "pipe err";
        return;
    }
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(
        &actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    char *argv[] = {
        "curl", "--silent", "--fail", "--location", "--max-time", "30",
        "--max-filesize", "4000", url, NULL };
    extern char **environ;
    pid_t pid;
    int rv = posix_spawnp(&pid, "curl", &actions, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    close(fds[1]);
    if (0 != rv) {
        bs_log(BS_ERROR, "Failed to spawn curl: %s", strerror(rv));
        close(fds[0]);
        s->error_ptr = "no curl";
        s->next_fetch_usec = bs_usec() + _retry_usec;
        return;
    }
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
    s->child_pid = pid;
    s->pipe_fd = fds[0];
    s->response_len = 0;
    s->fetch_start_usec = bs_usec();
}

/* ------------------------------------------------------------------------- */
/** Completes a fetch: Reaps the child and parses the response. */
static void _finish_fetch(weather_state_t *s, bool timed_out)
{
    close(s->pipe_fd);
    s->pipe_fd = -1;
    if (timed_out) kill(s->child_pid, SIGTERM);
    int status = 0;
    waitpid(s->child_pid, &status, 0);
    s->child_pid = 0;

    s->response[s->response_len] = '\0';
    observation_t obs;
    if (!timed_out && WIFEXITED(status) && 0 == WEXITSTATUS(status) &&
        _parse_metar(s->response, &obs)) {
        s->obs = obs;
        s->error_ptr = NULL;
        s->next_fetch_usec = bs_usec() + s->refresh_min * 60 * 1000000ULL;
    } else {
        bs_log(BS_WARNING, "Failed fetching METAR for %s (status %d)",
               s->station_ptr, status);
        s->error_ptr = timed_out ? "timeout" : "no data";
        s->next_fetch_usec = bs_usec() + _retry_usec;
    }
}

/* ------------------------------------------------------------------------- */
/** Drains the pipe from the child; finishes the fetch on EOF. */
static bool _poll_fetch(weather_state_t *s)
{
    if (0 > s->pipe_fd) return false;
    for (;;) {
        char buf[512];
        ssize_t n = read(s->pipe_fd, buf, sizeof(buf));
        if (0 < n) {
            size_t space = RESPONSE_SIZE - 1 - s->response_len;
            size_t copy = (size_t)n < space ? (size_t)n : space;
            memcpy(s->response + s->response_len, buf, copy);
            s->response_len += copy;
            continue;
        }
        if (0 == n) {
            _finish_fetch(s, false);
            return true;
        }
        if (EINTR == errno) continue;
        break;  // EAGAIN: No more data, for now.
    }
    if (bs_usec() - s->fetch_start_usec > _fetch_timeout_usec) {
        _finish_fetch(s, true);
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/** Validates arguments, and triggers the first fetch. */
static bool _init(void *state_ptr)
{
    weather_state_t *s = state_ptr;
    size_t len = strlen(s->station_ptr);
    if (4 != len) {
        bs_log(BS_ERROR, "Station must be a 4-letter ICAO code: '%s'",
               s->station_ptr);
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        if (!isalnum((unsigned char)s->station_ptr[i])) {
            bs_log(BS_ERROR, "Invalid station '%s'", s->station_ptr);
            return false;
        }
        s->station_ptr[i] = toupper((unsigned char)s->station_ptr[i]);
    }
    s->error_ptr = "loading";
    _start_fetch(s);
    return true;
}

/* ------------------------------------------------------------------------- */
/** Polls a running fetch, or starts one when due. */
static bool _update(void *state_ptr)
{
    weather_state_t *s = state_ptr;
    if (0 != s->child_pid) return _poll_fetch(s);
    if (bs_usec() >= s->next_fetch_usec) _start_fetch(s);
    return false;
}

/* ------------------------------------------------------------------------- */
/** Draws a cloud centered at (x, y), of the given size and gray level. */
static void _draw_cloud(cairo_t *cairo_ptr, double x, double y, double size,
                        double gray)
{
    cairo_set_source_rgb(cairo_ptr, gray, gray, gray);
    cairo_new_sub_path(cairo_ptr);
    cairo_arc(cairo_ptr, x - 0.45 * size, y + 0.1 * size, 0.3 * size,
              0, 2 * M_PI);
    cairo_new_sub_path(cairo_ptr);
    cairo_arc(cairo_ptr, x, y - 0.12 * size, 0.42 * size, 0, 2 * M_PI);
    cairo_new_sub_path(cairo_ptr);
    cairo_arc(cairo_ptr, x + 0.45 * size, y + 0.1 * size, 0.3 * size,
              0, 2 * M_PI);
    cairo_fill(cairo_ptr);
    cairo_rectangle(cairo_ptr, x - 0.45 * size, y + 0.05 * size,
                    0.9 * size, 0.35 * size);
    cairo_fill(cairo_ptr);
}

/* ------------------------------------------------------------------------- */
/** Draws a sun centered at (x, y). */
static void _draw_sun(cairo_t *cairo_ptr, double x, double y, double r)
{
    cairo_set_source_rgb(cairo_ptr, 1.0, 0.8, 0.1);
    cairo_arc(cairo_ptr, x, y, r, 0, 2 * M_PI);
    cairo_fill(cairo_ptr);
    cairo_set_line_width(cairo_ptr, 1.2);
    cairo_set_line_cap(cairo_ptr, CAIRO_LINE_CAP_ROUND);
    for (int i = 0; i < 8; ++i) {
        double a = i * M_PI / 4.0;
        cairo_move_to(cairo_ptr, x + 1.4 * r * cos(a), y + 1.4 * r * sin(a));
        cairo_line_to(cairo_ptr, x + 1.9 * r * cos(a), y + 1.9 * r * sin(a));
    }
    cairo_stroke(cairo_ptr);
}

/* ------------------------------------------------------------------------- */
/** Draws the pictogram for `cond`, within a 22x22 box at (x, y). */
static void _draw_condition(cairo_t *cairo_ptr, condition_t cond,
                            double x, double y)
{
    double cx = x + 11, cy = y + 11;
    cairo_save(cairo_ptr);
    cairo_set_line_cap(cairo_ptr, CAIRO_LINE_CAP_ROUND);
    switch (cond) {
    case COND_CLEAR:
        _draw_sun(cairo_ptr, cx, cy, 5.0);
        break;
    case COND_PARTLY:
        _draw_sun(cairo_ptr, cx - 3, cy - 3, 4.0);
        _draw_cloud(cairo_ptr, cx + 2, cy + 3, 13, 0.85);
        break;
    case COND_CLOUDY:
        _draw_cloud(cairo_ptr, cx - 3, cy - 3, 11, 0.55);
        _draw_cloud(cairo_ptr, cx + 2, cy + 2, 14, 0.8);
        break;
    case COND_FOG:
        cairo_set_source_rgb(cairo_ptr, 0.7, 0.7, 0.7);
        cairo_set_line_width(cairo_ptr, 1.6);
        for (int i = 0; i < 4; ++i) {
            double o = (i % 2) * 3;
            cairo_move_to(cairo_ptr, x + 3 + o, y + 5 + i * 4);
            cairo_line_to(cairo_ptr, x + 16 + o, y + 5 + i * 4);
        }
        cairo_stroke(cairo_ptr);
        break;
    case COND_RAIN:
        _draw_cloud(cairo_ptr, cx, cy - 3, 15, 0.7);
        cairo_set_source_rgb(cairo_ptr, 0.3, 0.6, 1.0);
        cairo_set_line_width(cairo_ptr, 1.2);
        for (int i = 0; i < 4; ++i) {
            cairo_move_to(cairo_ptr, cx - 6 + i * 4, cy + 4);
            cairo_line_to(cairo_ptr, cx - 7.5 + i * 4, cy + 9);
        }
        cairo_stroke(cairo_ptr);
        break;
    case COND_SNOW:
        _draw_cloud(cairo_ptr, cx, cy - 3, 15, 0.7);
        cairo_set_source_rgb(cairo_ptr, 1.0, 1.0, 1.0);
        for (int i = 0; i < 4; ++i) {
            cairo_arc(cairo_ptr, cx - 6 + i * 4, cy + 6 + (i % 2) * 3,
                      1.1, 0, 2 * M_PI);
            cairo_fill(cairo_ptr);
        }
        break;
    case COND_THUNDER:
        _draw_cloud(cairo_ptr, cx, cy - 3, 15, 0.45);
        cairo_set_source_rgb(cairo_ptr, 1.0, 0.85, 0.1);
        cairo_move_to(cairo_ptr, cx + 1, cy + 1);
        cairo_line_to(cairo_ptr, cx - 3, cy + 6);
        cairo_line_to(cairo_ptr, cx, cy + 6);
        cairo_line_to(cairo_ptr, cx - 2, cy + 11);
        cairo_line_to(cairo_ptr, cx + 4, cy + 4);
        cairo_line_to(cairo_ptr, cx + 1, cy + 4);
        cairo_close_path(cairo_ptr);
        cairo_fill(cairo_ptr);
        break;
    default:
        wlm_dockapp_draw_text_centered(cairo_ptr, cx, cy + 4, 14,
                                       WLM_DOCKAPP_COLOR_LCD_DIM, "?");
        break;
    }
    cairo_restore(cairo_ptr);
}

/* ------------------------------------------------------------------------- */
/** @return 16-point compass name for `deg`. */
static const char *_compass(int deg)
{
    static const char *names[] = {
        "N", "NNE", "NE", "ENE", "E", "ESE", "SE", "SSE",
        "S", "SSW", "SW", "WSW", "W", "WNW", "NW", "NNW" };
    return names[((deg * 4 + 45) / 90) % 16];
}

/* ------------------------------------------------------------------------- */
/** Draws the weather display. */
static void _draw(void *state_ptr, cairo_t *cairo_ptr,
                  unsigned width, unsigned height)
{
    weather_state_t *s = state_ptr;
    const observation_t *o = &s->obs;
    wlm_dockapp_scale(cairo_ptr, width, height);
    wlm_dockapp_draw_panel(cairo_ptr, 2, 2, 60, 60, WLM_DOCKAPP_COLOR_PANEL);

    // Layout is in 64x64 units. Text lines are 10 units apart, which leaves
    // a gap between the 5x7 pixel font's lines at the dock's 56px, too.
    const double left = 5, right = 59;
    char buf[32];
    wlm_dockapp_draw_text(cairo_ptr, left, 10, 7, _color_text,
                          s->station_ptr);
    if (NULL != s->error_ptr && !o->valid) {
        wlm_dockapp_draw_text_centered(cairo_ptr, 32, 36, 7,
                                       0xffe06060, s->error_ptr);
        return;
    }
    // Observation time, if it fits next to the station.
    double tw = wlm_dockapp_text_width(cairo_ptr, 7, o->time);
    if (right - tw >= left + wlm_dockapp_text_width(
            cairo_ptr, 7, s->station_ptr) + 2) {
        wlm_dockapp_draw_text(cairo_ptr, right - tw, 10, 7,
                              NULL != s->error_ptr ?
                              0xffe06060 : WLM_DOCKAPP_COLOR_LCD_DIM,
                              o->time);
    }

    cairo_save(cairo_ptr);
    // Pictograms extend slightly beyond their nominal 22x22 box.
    cairo_translate(cairo_ptr, 2, 14);
    cairo_scale(cairo_ptr, 0.65, 0.65);
    _draw_condition(cairo_ptr, o->condition, 0, 0);
    cairo_restore(cairo_ptr);

    if (o->have_temp) {
        double t = s->metric ? o->temp_c : o->temp_c * 9.0 / 5.0 + 32.0;
        snprintf(buf, sizeof(buf), "%d°", (int)lround(t));
        // Large, unless too wide to fit next to the pictogram.
        double size = 14;
        double w = wlm_dockapp_text_width(cairo_ptr, size, buf);
        if (right - w < 19) {
            size = 7;
            w = wlm_dockapp_text_width(cairo_ptr, size, buf);
        }
        wlm_dockapp_draw_text(cairo_ptr, right - w, 29, size,
                              _color_temp, buf);
    }

    double y = 39;
    const double max_w = right - left + 1;
    if (o->have_wind) {
        double speed = s->metric ? o->wind_kt * 1.852 : o->wind_kt * 1.15078;
        const char *dir = 0 > o->wind_dir ? "VRB" : _compass(o->wind_dir);
        const char *unit = s->metric ? "km/h" : "mph";
        int v = (int)lround(speed);
        if (0 == o->wind_kt) {
            snprintf(buf, sizeof(buf), "calm");
        } else {
            // Progressively more compact, until it fits.
            snprintf(buf, sizeof(buf), "%s %d%s", dir, v, unit);
            if (wlm_dockapp_text_width(cairo_ptr, 7, buf) > max_w) {
                snprintf(buf, sizeof(buf), "%s%d%s", dir, v, unit);
            }
            if (wlm_dockapp_text_width(cairo_ptr, 7, buf) > max_w) {
                snprintf(buf, sizeof(buf), "%s %d", dir, v);
            }
        }
        wlm_dockapp_draw_text(cairo_ptr, left, y, 7, _color_text, buf);
        y += 10;
    }
    if (o->have_pressure) {
        if (s->metric) {
            snprintf(buf, sizeof(buf), "%dhPa", (int)lround(o->pressure_hpa));
        } else {
            snprintf(buf, sizeof(buf), "%.2fin", o->pressure_hpa / 33.8639);
        }
        wlm_dockapp_draw_text(cairo_ptr, left, y, 7, _color_text, buf);
        y += 10;
    }
    if (o->have_temp && y < 62) {
        // Relative humidity from temperature & dew point (Magnus formula).
        double rh = 100.0 *
            exp(17.625 * o->dew_c / (243.04 + o->dew_c)) /
            exp(17.625 * o->temp_c / (243.04 + o->temp_c));
        snprintf(buf, sizeof(buf), "RH %d%%", (int)lround(rh));
        wlm_dockapp_draw_text(cairo_ptr, left, y, 7, _color_text, buf);
    }
}

/* ------------------------------------------------------------------------- */
/** Refreshes on left-click. */
static bool _button(void *state_ptr,
                    __UNUSED__ double x, __UNUSED__ double y,
                    uint32_t button, bool pressed)
{
    weather_state_t *s = state_ptr;
    if (BTN_LEFT != button || !pressed) return false;
    _start_fetch(s);
    return false;
}

/* ------------------------------------------------------------------------- */
/** Terminates a running fetch. */
static void _fini(void *state_ptr)
{
    weather_state_t *s = state_ptr;
    if (0 != s->child_pid) _finish_fetch(s, true);
}

/* == Main program ========================================================= */
/** Main program. */
int main(int argc, const char **argv)
{
    const wlm_dockapp_config_t config = {
        .app_id_ptr = "wlmaker.wlmweather",
        .args_ptr = _args,
        .interval_usec = 1000000,
        .init_fn = _init,
        .update_fn = _update,
        .draw_fn = _draw,
        .button_fn = _button,
        .fini_fn = _fini,
        .state_ptr = &_state,
    };
    return wlm_dockapp_run(argc, argv, &config);
}

/* == End of wlmweather.c ================================================== */
