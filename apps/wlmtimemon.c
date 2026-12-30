/* ========================================================================= */
/**
 * @file wlmtimemon.c
 *
 * CPU time monitor dock-app, in the spirit of TimeMon.app: Shows how CPU
 * time is distributed between user, nice, system, I/O wait and idle as a pie
 * chart. The inner pie shows the most recent interval, the outer ring shows a
 * long-term (exponentially decaying) average.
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
#include <libbase/libbase.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "wlm_dockapp.h"
#include "wlm_sysstat.h"

/* == Declarations ========================================================= */

/** Categories shown, in drawing order. */
enum {
    CAT_USER = 0,
    CAT_NICE,
    CAT_SYSTEM,
    CAT_IOWAIT,
    CAT_IDLE,
    CAT_NUM
};

/** State of the time monitor. */
typedef struct {
    /** Update interval, in milliseconds. */
    uint32_t                  interval_msec;
    /** Time constant of the long-term average, in seconds. */
    uint32_t                  average_sec;
    /** Previous CPU times. */
    wlm_cpu_times_t           prev;
    /** Whether `prev` holds a valid sample. */
    bool                      have_prev;
    /** Shares of the most recent interval, summing up to 1. */
    double                    recent[CAT_NUM];
    /** Long-term average shares, summing up to 1. */
    double                    average[CAT_NUM];
} timemon_state_t;

/** Colors for each category. */
static const uint32_t _colors[CAT_NUM] = {
    0xff30c050,  // user: green.
    0xff3080e0,  // nice: blue.
    0xffe04040,  // system: red.
    0xffe0c030,  // iowait: yellow.
    0xff202020,  // idle: near-black.
};

/** Application state. */
static timemon_state_t _state;

/** Commandline arguments. */
static const bs_arg_t _args[] = {
    BS_ARG_UINT32("interval", "Update interval, in milliseconds.",
                  1000, 100, 60000, &_state.interval_msec),
    BS_ARG_UINT32("average", "Time constant of the outer ring's long-term "
                  "average, in seconds.",
                  60, 1, 86400, &_state.average_sec),
    BS_ARG_SENTINEL(),
};

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/** Initializes: Takes an initial sample. */
static bool _init(void *state_ptr)
{
    timemon_state_t *s = state_ptr;
    s->have_prev = wlm_sysstat_read_cpu(&s->prev);
    s->recent[CAT_IDLE] = 1.0;
    s->average[CAT_IDLE] = 1.0;
    return true;
}

/* ------------------------------------------------------------------------- */
/** Samples CPU times and updates recent and long-term shares. */
static bool _update(void *state_ptr)
{
    timemon_state_t *s = state_ptr;
    wlm_cpu_times_t curr;
    if (!wlm_sysstat_read_cpu(&curr)) return false;
    if (!s->have_prev) {
        s->prev = curr;
        s->have_prev = true;
        return false;
    }

    double total = wlm_sysstat_cpu_total(&curr) -
        (double)wlm_sysstat_cpu_total(&s->prev);
    if (0 >= total) return false;
    double delta[CAT_NUM] = {
        [CAT_USER] = (double)curr.user - s->prev.user,
        [CAT_NICE] = (double)curr.nice - s->prev.nice,
        [CAT_SYSTEM] = (double)curr.system - s->prev.system,
        [CAT_IOWAIT] = (double)curr.iowait - s->prev.iowait,
        [CAT_IDLE] = (double)curr.idle - s->prev.idle,
    };
    s->prev = curr;

    double alpha = 1.0 - exp(-(s->interval_msec / 1000.0) / s->average_sec);
    for (int i = 0; i < CAT_NUM; ++i) {
        double share = delta[i] > 0 ? delta[i] / total : 0.0;
        s->recent[i] = share;
        s->average[i] += alpha * (share - s->average[i]);
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/** Draws a pie (or ring) of the given shares. */
static void _draw_pie(cairo_t *cairo_ptr,
                      const double shares[CAT_NUM],
                      double r_inner,
                      double r_outer)
{
    double angle = -M_PI / 2.0;
    for (int i = 0; i < CAT_NUM; ++i) {
        double sweep = shares[i] * 2 * M_PI;
        if (0 >= sweep) continue;
        cairo_set_source_argb8888(cairo_ptr, _colors[i]);
        if (0 < r_inner) {
            cairo_arc(cairo_ptr, 0, 0, r_outer, angle, angle + sweep);
            cairo_arc_negative(cairo_ptr, 0, 0, r_inner, angle + sweep, angle);
        } else {
            cairo_move_to(cairo_ptr, 0, 0);
            cairo_arc(cairo_ptr, 0, 0, r_outer, angle, angle + sweep);
        }
        cairo_close_path(cairo_ptr);
        cairo_fill(cairo_ptr);
        angle += sweep;
    }
}

/* ------------------------------------------------------------------------- */
/** Draws the time monitor. */
static void _draw(void *state_ptr, cairo_t *cairo_ptr,
                  unsigned width, unsigned height)
{
    timemon_state_t *s = state_ptr;
    wlm_dockapp_scale(cairo_ptr, width, height);
    cairo_translate(cairo_ptr, 32, 32);

    // Outer bevelled rim.
    cairo_pattern_t *rim_ptr = cairo_pattern_create_linear(-30, -30, 30, 30);
    cairo_pattern_add_color_stop_rgb(rim_ptr, 0.0, 0.3, 0.3, 0.3);
    cairo_pattern_add_color_stop_rgb(rim_ptr, 1.0, 0.8, 0.8, 0.8);
    cairo_set_source(cairo_ptr, rim_ptr);
    cairo_arc(cairo_ptr, 0, 0, 30.5, 0, 2 * M_PI);
    cairo_fill(cairo_ptr);
    cairo_pattern_destroy(rim_ptr);

    _draw_pie(cairo_ptr, s->average, 22.0, 29.0);
    cairo_set_source_rgb(cairo_ptr, 0.05, 0.05, 0.05);
    cairo_arc(cairo_ptr, 0, 0, 22.0, 0, 2 * M_PI);
    cairo_fill(cairo_ptr);
    _draw_pie(cairo_ptr, s->recent, 0, 20.5);

    // Subtle separators, to make the two rings distinct.
    cairo_set_line_width(cairo_ptr, 0.6);
    cairo_set_source_rgba(cairo_ptr, 0, 0, 0, 0.8);
    cairo_arc(cairo_ptr, 0, 0, 29.0, 0, 2 * M_PI);
    cairo_stroke(cairo_ptr);
    cairo_arc(cairo_ptr, 0, 0, 20.5, 0, 2 * M_PI);
    cairo_stroke(cairo_ptr);
}

/* == Main program ========================================================= */
/** Main program. */
int main(int argc, const char **argv)
{
    const wlm_dockapp_config_t config = {
        .app_id_ptr = "wlmaker.wlmtimemon",
        .args_ptr = _args,
        .interval_msec_ptr = &_state.interval_msec,
        .init_fn = _init,
        .update_fn = _update,
        .draw_fn = _draw,
        .state_ptr = &_state,
    };
    return wlm_dockapp_run(argc, argv, &config);
}

/* == End of wlmtimemon.c ================================================== */
