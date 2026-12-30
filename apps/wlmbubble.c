/* ========================================================================= */
/**
 * @file wlmbubble.c
 *
 * System monitor dock-app, in the spirit of wmbubble: A tank of water,
 * where the water level shows memory usage and the rate of rising bubbles
 * shows CPU load. A duck swims on the surface. Swap usage tints the water.
 *
 * Clicking the icon toggles the numerical CPU and memory readout.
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
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "wlm_dockapp.h"
#include "wlm_sysstat.h"

/* == Declarations ========================================================= */

/** Maximum number of bubbles at any time. */
#define MAX_BUBBLES 48

/** A bubble. */
typedef struct {
    /** Horizontal position, in 64x64 coordinates. */
    double                    x;
    /** Vertical position, in 64x64 coordinates. */
    double                    y;
    /** Radius. */
    double                    r;
    /** Rising speed per frame. */
    double                    speed;
    /** Phase of the sideways wobble. */
    double                    phase;
    /** Whether the bubble is in use. */
    bool                      active;
} bubble_t;

/** State of the bubble app. */
typedef struct {
    /** Whether to show the duck. */
    bool                      show_duck;
    /** Whether to show CPU and memory percentages. */
    bool                      show_stats;
    /** Bubbles. */
    bubble_t                  bubbles[MAX_BUBBLES];
    /** Most recent CPU sample. */
    wlm_cpu_times_t           prev;
    /** Time of the most recent sample, in usec. */
    uint64_t                  prev_usec;
    /** Current CPU load, [0, 1]. */
    double                    load;
    /** Memory usage, [0, 1]. */
    double                    mem;
    /** Swap usage, [0, 1]. */
    double                    swap;
    /** Displayed water level, smoothly following `mem`. */
    double                    level;
    /** Accumulated bubble "budget"; a bubble spawns whenever it exceeds 1. */
    double                    spawn_acc;
    /** Duck's horizontal position. */
    double                    duck_x;
    /** Duck's swimming direction: +1 right, -1 left. */
    double                    duck_dir;
    /** Frame counter. */
    uint64_t                  frame;
} bubble_state_t;

/** Frame interval, in microseconds. */
static const uint64_t _frame_usec = 40000;
/** Interval for sampling system statistics, in microseconds. */
static const uint64_t _sample_usec = 1000000;
/** Left, top, right, bottom of the tank, in 64x64 coordinates. */
static const double _tank[4] = { 3, 3, 61, 61 };

/** Application state. */
static bubble_state_t _state;

/** Commandline arguments. */
static const bs_arg_t _args[] = {
    BS_ARG_BOOL("duck", "Show the duck.", true, &_state.show_duck),
    BS_ARG_BOOL("stats", "Show CPU and memory percentages. Click the icon to "
                "toggle.", false, &_state.show_stats),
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
/** @return Y coordinate of the water surface at `x`, including waves. */
static double _surface_y(const bubble_state_t *s, double x)
{
    double base = _tank[3] - s->level * (_tank[3] - _tank[1] - 4);
    double t = s->frame * 0.12;
    return base + 0.8 * sin(x * 0.35 + t) + 0.4 * sin(x * 0.9 - t * 1.7);
}

/* ------------------------------------------------------------------------- */
/** Samples CPU, memory and swap. */
static void _sample(bubble_state_t *s)
{
    wlm_cpu_times_t curr;
    if (wlm_sysstat_read_cpu(&curr)) {
        s->load = wlm_sysstat_cpu_load(&s->prev, &curr);
        s->prev = curr;
    }
    wlm_mem_info_t mem;
    if (wlm_sysstat_read_mem(&mem)) {
        s->mem = 1.0 - (double)mem.available / (double)mem.total;
        s->swap = 0 < mem.swap_total ?
            1.0 - (double)mem.swap_free / (double)mem.swap_total : 0.0;
    }
}

/* ------------------------------------------------------------------------- */
/** Initializes: Takes initial samples. */
static bool _init(void *state_ptr)
{
    bubble_state_t *s = state_ptr;
    srand((unsigned)bs_usec());
    wlm_sysstat_read_cpu(&s->prev);
    s->prev_usec = bs_usec();
    _sample(s);
    s->level = s->mem;
    s->duck_x = 32;
    s->duck_dir = 1;
    return true;
}

/* ------------------------------------------------------------------------- */
/** Advances the animation, and samples statistics once per second. */
static bool _update(void *state_ptr)
{
    bubble_state_t *s = state_ptr;
    s->frame++;

    uint64_t now = bs_usec();
    if (now - s->prev_usec >= _sample_usec) {
        _sample(s);
        s->prev_usec = now;
    }
    s->level += 0.05 * (s->mem - s->level);

    // Spawn bubbles: Up to ~25 per second at full load.
    s->spawn_acc += s->load * 1.0;
    while (s->spawn_acc >= 1.0) {
        s->spawn_acc -= 1.0;
        for (int i = 0; i < MAX_BUBBLES; ++i) {
            bubble_t *b = &s->bubbles[i];
            if (b->active) continue;
            b->active = true;
            b->x = _tank[0] + 3 + _rnd() * (_tank[2] - _tank[0] - 6);
            b->y = _tank[3] - 1;
            b->r = 0.8 + _rnd() * 1.4;
            b->speed = 0.4 + _rnd() * 0.6;
            b->phase = _rnd() * 2 * M_PI;
            break;
        }
    }

    // Rise, and pop at the surface.
    for (int i = 0; i < MAX_BUBBLES; ++i) {
        bubble_t *b = &s->bubbles[i];
        if (!b->active) continue;
        b->y -= b->speed;
        b->speed *= 1.01;
        b->phase += 0.25;
        if (b->y - b->r <= _surface_y(s, b->x)) b->active = false;
    }

    // The duck paddles about, turning at the walls.
    s->duck_x += 0.15 * s->duck_dir;
    if (s->duck_x > _tank[2] - 10) s->duck_dir = -1;
    if (s->duck_x < _tank[0] + 10) s->duck_dir = 1;
    return true;
}

/* ------------------------------------------------------------------------- */
/** Draws a duck at (x, y) = waterline center, facing `dir`. */
static void _draw_duck(cairo_t *cairo_ptr, double x, double y,
                       double dir, double tilt)
{
    cairo_save(cairo_ptr);
    cairo_translate(cairo_ptr, x, y);
    cairo_rotate(cairo_ptr, tilt);
    cairo_scale(cairo_ptr, dir, 1.0);

    // Body: A rounded hull with a raised tail.
    cairo_set_source_rgb(cairo_ptr, 1.0, 0.85, 0.1);
    cairo_move_to(cairo_ptr, -8, -4.5);
    cairo_curve_to(cairo_ptr, -6, -3, -4, -4.5, 0, -4.5);
    cairo_curve_to(cairo_ptr, 5, -4.5, 7, -2, 6.5, 0.5);
    cairo_curve_to(cairo_ptr, 6, 2.5, 3, 3, 0, 3);
    cairo_curve_to(cairo_ptr, -5, 3, -7.5, 1, -8, -4.5);
    cairo_close_path(cairo_ptr);
    cairo_fill_preserve(cairo_ptr);
    cairo_set_source_rgb(cairo_ptr, 0.55, 0.4, 0.0);
    cairo_set_line_width(cairo_ptr, 0.5);
    cairo_stroke(cairo_ptr);

    // Wing.
    cairo_set_source_rgb(cairo_ptr, 0.9, 0.7, 0.05);
    cairo_move_to(cairo_ptr, -4, -2.5);
    cairo_curve_to(cairo_ptr, -2, -0.5, 1.5, -0.5, 2.5, -2.5);
    cairo_curve_to(cairo_ptr, 0.5, -1.8, -2, -1.8, -4, -2.5);
    cairo_fill(cairo_ptr);

    // Head.
    cairo_set_source_rgb(cairo_ptr, 1.0, 0.85, 0.1);
    cairo_arc(cairo_ptr, 3.8, -7.0, 3.0, 0, 2 * M_PI);
    cairo_fill_preserve(cairo_ptr);
    cairo_set_source_rgb(cairo_ptr, 0.55, 0.4, 0.0);
    cairo_stroke(cairo_ptr);

    // Beak.
    cairo_set_source_rgb(cairo_ptr, 1.0, 0.45, 0.05);
    cairo_move_to(cairo_ptr, 6.3, -7.6);
    cairo_curve_to(cairo_ptr, 8.0, -7.8, 9.2, -7.0, 9.0, -6.3);
    cairo_curve_to(cairo_ptr, 8.0, -5.6, 7.0, -5.8, 6.3, -6.0);
    cairo_close_path(cairo_ptr);
    cairo_fill(cairo_ptr);

    // Eye.
    cairo_set_source_rgb(cairo_ptr, 0, 0, 0);
    cairo_arc(cairo_ptr, 4.6, -7.8, 0.6, 0, 2 * M_PI);
    cairo_fill(cairo_ptr);
    cairo_restore(cairo_ptr);
}

/* ------------------------------------------------------------------------- */
/** Draws the tank. */
static void _draw(void *state_ptr, cairo_t *cairo_ptr,
                  unsigned width, unsigned height)
{
    bubble_state_t *s = state_ptr;
    wlm_dockapp_scale(cairo_ptr, width, height);

    wlm_dockapp_draw_panel(cairo_ptr, 2, 2, 60, 60, 0xff0a0a14);
    cairo_rectangle(cairo_ptr, _tank[0], _tank[1],
                    _tank[2] - _tank[0], _tank[3] - _tank[1]);
    cairo_clip(cairo_ptr);

    // Water: Blue, tinted towards red with swap usage.
    double sw = s->swap;
    cairo_move_to(cairo_ptr, _tank[0], _tank[3]);
    for (double x = _tank[0]; x <= _tank[2]; x += 1.0) {
        cairo_line_to(cairo_ptr, x, _surface_y(s, x));
    }
    cairo_line_to(cairo_ptr, _tank[2], _tank[3]);
    cairo_close_path(cairo_ptr);
    cairo_pattern_t *water_ptr = cairo_pattern_create_linear(
        0, _surface_y(s, 32), 0, _tank[3]);
    cairo_pattern_add_color_stop_rgb(
        water_ptr, 0.0, 0.15 + 0.6 * sw, 0.45 - 0.25 * sw, 0.85 - 0.5 * sw);
    cairo_pattern_add_color_stop_rgb(
        water_ptr, 1.0, 0.05 + 0.3 * sw, 0.12 - 0.08 * sw, 0.35 - 0.2 * sw);
    cairo_set_source(cairo_ptr, water_ptr);
    cairo_fill(cairo_ptr);
    cairo_pattern_destroy(water_ptr);

    // Surface highlight.
    cairo_set_source_rgba(cairo_ptr, 0.7, 0.9, 1.0, 0.6);
    cairo_set_line_width(cairo_ptr, 0.6);
    cairo_move_to(cairo_ptr, _tank[0], _surface_y(s, _tank[0]));
    for (double x = _tank[0]; x <= _tank[2]; x += 1.0) {
        cairo_line_to(cairo_ptr, x, _surface_y(s, x));
    }
    cairo_stroke(cairo_ptr);

    // Bubbles: Thin outlines with a glint.
    cairo_set_line_width(cairo_ptr, 0.5);
    for (int i = 0; i < MAX_BUBBLES; ++i) {
        const bubble_t *b = &s->bubbles[i];
        if (!b->active) continue;
        double x = b->x + 0.7 * sin(b->phase);
        cairo_set_source_rgba(cairo_ptr, 0.85, 0.95, 1.0, 0.85);
        cairo_arc(cairo_ptr, x, b->y, b->r, 0, 2 * M_PI);
        cairo_stroke(cairo_ptr);
        cairo_set_source_rgba(cairo_ptr, 1, 1, 1, 0.9);
        cairo_arc(cairo_ptr, x - b->r * 0.35, b->y - b->r * 0.35,
                  b->r * 0.25, 0, 2 * M_PI);
        cairo_fill(cairo_ptr);
    }

    if (s->show_duck) {
        double y = _surface_y(s, s->duck_x) + 1.0;
        double slope = _surface_y(s, s->duck_x + 2) -
            _surface_y(s, s->duck_x - 2);
        _draw_duck(cairo_ptr, s->duck_x, y, s->duck_dir, atan2(slope, 4.0));
    }

    if (s->show_stats) {
        char buf[16];
        snprintf(buf, sizeof(buf), "C%d%%", (int)(s->load * 100 + 0.5));
        wlm_dockapp_draw_text(cairo_ptr, 5, 11, 7, 0xffffffff, buf);
        snprintf(buf, sizeof(buf), "M%d%%", (int)(s->mem * 100 + 0.5));
        wlm_dockapp_draw_text(
            cairo_ptr, 59 - wlm_dockapp_text_width(cairo_ptr, 7, buf), 11, 7,
            0xffffffff, buf);
    }
}

/* ------------------------------------------------------------------------- */
/** Toggles the stats display on a left click. */
static bool _button(void *state_ptr,
                    __UNUSED__ double x, __UNUSED__ double y,
                    uint32_t button, bool pressed)
{
    bubble_state_t *s = state_ptr;
    if (BTN_LEFT != button || !pressed) return false;
    s->show_stats = !s->show_stats;
    return true;
}

/* == Main program ========================================================= */
/** Main program. */
int main(int argc, const char **argv)
{
    const wlm_dockapp_config_t config = {
        .app_id_ptr = "wlmaker.wlmbubble",
        .args_ptr = _args,
        .interval_usec = _frame_usec,
        .init_fn = _init,
        .update_fn = _update,
        .draw_fn = _draw,
        .button_fn = _button,
        .state_ptr = &_state,
    };
    return wlm_dockapp_run(argc, argv, &config);
}

/* == End of wlmbubble.c =================================================== */
