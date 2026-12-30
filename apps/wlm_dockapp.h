/* ========================================================================= */
/**
 * @file wlm_dockapp.h
 *
 * Minimal scaffold for icon-protocol dock-apps: Handles argument parsing,
 * client and icon setup, double-buffering, periodic updates and pointer
 * button events. Apps provide state, an update and a draw callback.
 *
 * Drawing is expected to scale with the icon's size: The draw callback
 * receives the buffer's dimensions, and @ref wlm_dockapp_scale offers a
 * convenience to design for the classic 64x64 dock-app size.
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
#ifndef __WLM_DOCKAPP_H__
#define __WLM_DOCKAPP_H__

#include <cairo.h>
#include <libbase/libbase.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif  // __cplusplus

/** Configuration of a dock-app. */
typedef struct {
    /** Application ID, eg. "wlmaker.wlmcube". */
    const char                *app_id_ptr;
    /** Optional commandline arguments, terminated by BS_ARG_SENTINEL. */
    const bs_arg_t            *args_ptr;

    /**
     * Interval between calls to @ref wlm_dockapp_config_t::update_fn, in
     * microseconds. Ticks are aligned to multiples of the interval, so that
     * eg. a 1s interval ticks on the full second. 0 disables the timer.
     */
    uint64_t                  interval_usec;
    /**
     * Optional. If set, points to the interval in milliseconds, and overrides
     * @ref wlm_dockapp_config_t::interval_usec. Read after argument parsing,
     * so it can be set from a commandline argument.
     */
    const uint32_t            *interval_msec_ptr;

    /**
     * Optional. Called once after arguments are parsed, before the icon is
     * set up. Return false to abort.
     */
    bool (*init_fn)(void *state_ptr);
    /**
     * Optional. Called at every tick. Returns whether to redraw.
     */
    bool (*update_fn)(void *state_ptr);
    /**
     * Draws the icon.
     *
     * The surface is cleared to transparent before. Width and height are
     * the buffer dimensions, in pixels.
     */
    void (*draw_fn)(void *state_ptr, cairo_t *cairo_ptr,
                    unsigned width, unsigned height);
    /**
     * Optional. Called on pointer button events on the icon. Coordinates are
     * in buffer pixels. `button` is a linux/input-event-codes.h code.
     * Returns whether to redraw.
     */
    bool (*button_fn)(void *state_ptr, double x, double y,
                      uint32_t button, bool pressed);
    /** Optional. Called on exit, to release resources. */
    void (*fini_fn)(void *state_ptr);

    /** Application state, passed to all callbacks. */
    void                      *state_ptr;
} wlm_dockapp_config_t;

/**
 * Runs the dock-app until terminated.
 *
 * @param argc
 * @param argv
 * @param config_ptr
 *
 * @return EXIT_SUCCESS or EXIT_FAILURE.
 */
int wlm_dockapp_run(int argc, const char **argv,
                    const wlm_dockapp_config_t *config_ptr);

/**
 * Applies a cairo scale such that drawing can use the 64x64 coordinate
 * space of classic dock-apps, independent of the actual buffer size.
 *
 * @param cairo_ptr
 * @param width
 * @param height
 */
void wlm_dockapp_scale(cairo_t *cairo_ptr, unsigned width, unsigned height);

/**
 * Draws a sunken, dark panel, as the background of an LCD-style display.
 *
 * @param cairo_ptr
 * @param x
 * @param y
 * @param width
 * @param height
 * @param color               ARGB8888 background color of the panel.
 */
void wlm_dockapp_draw_panel(cairo_t *cairo_ptr,
                            double x, double y,
                            double width, double height,
                            uint32_t color);

/**
 * Draws a string with the built-in 5x7 pixel font.
 *
 * Glyphs are rendered as whole device pixels, at an integer magnification
 * derived from `size` and the current transformation. This keeps text crisp
 * at any icon size, including the 56x56 content size of the default theme.
 * Supports printable ASCII and the degree sign (UTF-8 U+00B0).
 *
 * @param cairo_ptr
 * @param x                   Left position.
 * @param y                   Baseline position.
 * @param size                Nominal font size, in user units. One pixel of
 *                            the font is about size / 7 units, rounded to
 *                            whole device pixels.
 * @param color               ARGB8888 color.
 * @param text_ptr
 */
void wlm_dockapp_draw_text(cairo_t *cairo_ptr,
                           double x, double y,
                           double size,
                           uint32_t color,
                           const char *text_ptr);

/**
 * Like @ref wlm_dockapp_draw_text, but horizontally centered at `x`.
 *
 * @param cairo_ptr
 * @param x                   Center position.
 * @param y                   Baseline position.
 * @param size                Nominal font size, in user units.
 * @param color               ARGB8888 color.
 * @param text_ptr
 */
void wlm_dockapp_draw_text_centered(cairo_t *cairo_ptr,
                                    double x, double y,
                                    double size,
                                    uint32_t color,
                                    const char *text_ptr);

/**
 * Computes the width that @ref wlm_dockapp_draw_text would use.
 *
 * @param cairo_ptr
 * @param size                Nominal font size, in user units.
 * @param text_ptr
 *
 * @return Width of the text, in user units.
 */
double wlm_dockapp_text_width(cairo_t *cairo_ptr,
                              double size,
                              const char *text_ptr);

/**
 * Formats a rate in bytes per second compactly, eg. "512B", "1.5K", "23M".
 * Units are powers of 1024.
 *
 * @param buf_ptr
 * @param size
 * @param rate                Bytes per second.
 */
void wlm_dockapp_format_rate(char *buf_ptr, size_t size, double rate);

/** Classic LCD-style foreground color, as used by many dock-apps. */
#define WLM_DOCKAPP_COLOR_LCD     0xff20b2aa
/** Dimmed LCD-style color. */
#define WLM_DOCKAPP_COLOR_LCD_DIM 0xff0f4f4b
/** Background color of LCD-style panels. */
#define WLM_DOCKAPP_COLOR_PANEL   0xff111111

#ifdef __cplusplus
}  // extern "C"
#endif  // __cplusplus

#endif /* __WLM_DOCKAPP_H__ */
/* == End of wlm_dockapp.h ================================================= */
