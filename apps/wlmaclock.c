/* ========================================================================= */
/**
 * @file wlmaclock.c
 *
 * Analog clock dock-app, in the spirit of aclock / asclock: A full-size
 * clock face with hour, minute and (optionally) second hands, plus the
 * weekday and date.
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
#include <time.h>

#include "wlm_dockapp.h"

/* == Declarations ========================================================= */

/** State of the clock. */
typedef struct {
    /** Whether to show the seconds hand. */
    bool                      show_seconds;
    /** Whether to show weekday and date. */
    bool                      show_date;
    /** Whether to draw hour numerals. */
    bool                      show_numerals;
} aclock_state_t;

/** Color of the clock face. */
static const uint32_t _color_face = 0xff1a1a1a;
/** Color of ticks, numerals and hour/minute hands. */
static const uint32_t _color_hands = 0xffe0e0e0;
/** Color of the seconds hand. */
static const uint32_t _color_seconds = 0xffff5050;
/** Color of the date text. */
static const uint32_t _color_date = WLM_DOCKAPP_COLOR_LCD;

/** Application state. */
static aclock_state_t _state;

/** Commandline arguments. */
static const bs_arg_t _args[] = {
    BS_ARG_BOOL("seconds", "Show the seconds hand.",
                true, &_state.show_seconds),
    BS_ARG_BOOL("date", "Show weekday and day of month.",
                true, &_state.show_date),
    BS_ARG_BOOL("numerals", "Show numerals at 12, 3, 6 and 9 o'clock.",
                false, &_state.show_numerals),
    BS_ARG_SENTINEL(),
};

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/** Draws a hand from the center, at `angle` (radians, clockwise from 12). */
static void _draw_hand(cairo_t *cairo_ptr,
                       double angle,
                       double length,
                       double tail,
                       double width,
                       uint32_t color)
{
    cairo_set_source_argb8888(cairo_ptr, color);
    cairo_set_line_width(cairo_ptr, width);
    cairo_set_line_cap(cairo_ptr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to(cairo_ptr, -tail * sin(angle), tail * cos(angle));
    cairo_line_to(cairo_ptr, length * sin(angle), -length * cos(angle));
    cairo_stroke(cairo_ptr);
}

/* ------------------------------------------------------------------------- */
/** Draws the clock. */
static void _draw(void *state_ptr, cairo_t *cairo_ptr,
                  unsigned width, unsigned height)
{
    aclock_state_t *s = state_ptr;
    wlm_dockapp_scale(cairo_ptr, width, height);

    // Face: A dark disc with a subtle bevelled rim.
    cairo_translate(cairo_ptr, 32, 32);
    cairo_pattern_t *rim_ptr = cairo_pattern_create_linear(-30, -30, 30, 30);
    cairo_pattern_add_color_stop_rgb(rim_ptr, 0.0, 0.75, 0.75, 0.75);
    cairo_pattern_add_color_stop_rgb(rim_ptr, 1.0, 0.25, 0.25, 0.25);
    cairo_set_source(cairo_ptr, rim_ptr);
    cairo_arc(cairo_ptr, 0, 0, 30.5, 0, 2 * M_PI);
    cairo_fill(cairo_ptr);
    cairo_pattern_destroy(rim_ptr);
    cairo_set_source_argb8888(cairo_ptr, _color_face);
    cairo_arc(cairo_ptr, 0, 0, 28.5, 0, 2 * M_PI);
    cairo_fill(cairo_ptr);

    // Ticks: Minute ticks are dots, hour ticks are bars.
    cairo_set_source_argb8888(cairo_ptr, _color_hands);
    for (int i = 0; i < 60; ++i) {
        double a = i * 2 * M_PI / 60.0;
        if (0 == i % 5) {
            if (s->show_numerals && 0 == i % 15) continue;
            cairo_set_line_width(cairo_ptr, 0 == i % 15 ? 2.0 : 1.2);
            cairo_move_to(cairo_ptr, 22.5 * sin(a), -22.5 * cos(a));
            cairo_line_to(cairo_ptr, 27.0 * sin(a), -27.0 * cos(a));
            cairo_stroke(cairo_ptr);
        } else {
            cairo_arc(cairo_ptr, 26.0 * sin(a), -26.0 * cos(a),
                      0.45, 0, 2 * M_PI);
            cairo_fill(cairo_ptr);
        }
    }
    if (s->show_numerals) {
        static const char *numerals[] = { "12", "3", "6", "9" };
        for (int i = 0; i < 4; ++i) {
            double a = i * M_PI / 2.0;
            wlm_dockapp_draw_text_centered(
                cairo_ptr, 23.5 * sin(a), -23.5 * cos(a) + 2.5,
                7.5, _color_hands, numerals[i]);
        }
    }

    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);

    if (s->show_date) {
        char buf[16];
        strftime(buf, sizeof(buf), "%a", &tm);
        wlm_dockapp_draw_text_centered(
            cairo_ptr, 0, -9, 7, _color_date, buf);
        snprintf(buf, sizeof(buf), "%d", tm.tm_mday);
        wlm_dockapp_draw_text_centered(
            cairo_ptr, 0, 15, 7, _color_date, buf);
    }

    double sec = tm.tm_sec;
    double min = tm.tm_min + sec / 60.0;
    double hour = (tm.tm_hour % 12) + min / 60.0;
    _draw_hand(cairo_ptr, hour * 2 * M_PI / 12.0, 14.0, 3.0, 3.0,
               _color_hands);
    _draw_hand(cairo_ptr, min * 2 * M_PI / 60.0, 22.0, 3.0, 2.0,
               _color_hands);
    if (s->show_seconds) {
        _draw_hand(cairo_ptr, sec * 2 * M_PI / 60.0, 24.0, 6.0, 0.8,
                   _color_seconds);
    }
    cairo_set_source_argb8888(
        cairo_ptr, s->show_seconds ? _color_seconds : _color_hands);
    cairo_arc(cairo_ptr, 0, 0, 1.8, 0, 2 * M_PI);
    cairo_fill(cairo_ptr);
}

/* ------------------------------------------------------------------------- */
/** Ticks every second, but redraws only on a minute change without seconds. */
static bool _update(void *state_ptr)
{
    aclock_state_t *s = state_ptr;
    if (s->show_seconds) return true;
    return 0 == time(NULL) % 60;
}

/* == Main program ========================================================= */
/** Main program. */
int main(int argc, const char **argv)
{
    const wlm_dockapp_config_t config = {
        .app_id_ptr = "wlmaker.wlmaclock",
        .args_ptr = _args,
        .interval_usec = 1000000,
        .update_fn = _update,
        .draw_fn = _draw,
        .state_ptr = &_state,
    };
    return wlm_dockapp_run(argc, argv, &config);
}

/* == End of wlmaclock.c =================================================== */
