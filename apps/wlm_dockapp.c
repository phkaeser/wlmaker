/* ========================================================================= */
/**
 * @file wlm_dockapp.c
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

#include "wlm_dockapp.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <wayland-client-core.h>
#include <wayland-server-core.h>
#include <wayland-util.h>

#include "wlclient/dblbuf.h"
#include "wlclient/icon.h"
#include "wlclient/wlclient.h"

/* == Declarations ========================================================= */

/** State of the dock-app scaffold. */
typedef struct {
    /** Configuration. */
    const wlm_dockapp_config_t *config_ptr;
    /** The client. */
    wlmcl_client_t            *wlclient_ptr;
    /** The icon. */
    wlmcl_icon_t              *icon_ptr;
    /** Double buffer for the icon. Created on configure. */
    wlmcl_dblbuf_t            *dblbuf_ptr;
    /** Tick interval, in microseconds. 0 if disabled. */
    uint64_t                  interval_usec;
    /** Listener for @ref wlmcl_client_events::pointer_button. */
    struct wl_listener        pointer_button_listener;
} wlm_dockapp_t;

/** Width of a glyph of the pixel font. */
#define WLM_DOCKAPP_FONT_COLS 5
/** Rows of a glyph: 7 above the baseline, 1 descender. */
#define WLM_DOCKAPP_FONT_ROWS 8

/**
 * 5x7 pixel font for printable ASCII (32..126), with a descender row. Each
 * row holds 5 bits, MSB (0x10) is the leftmost column.
 */
static const uint8_t _wlm_dockapp_font[95][WLM_DOCKAPP_FONT_ROWS] = {
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },  // ' '
    { 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04, 0x00 },  // '!'
    { 0x0a, 0x0a, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00 },  // '"'
    { 0x0a, 0x0a, 0x1f, 0x0a, 0x1f, 0x0a, 0x0a, 0x00 },  // '#'
    { 0x04, 0x0f, 0x14, 0x0e, 0x05, 0x1e, 0x04, 0x00 },  // '$'
    { 0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03, 0x00 },  // '%'
    { 0x0c, 0x12, 0x14, 0x08, 0x15, 0x12, 0x0d, 0x00 },  // '&'
    { 0x04, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00 },  // '\''
    { 0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02, 0x00 },  // '('
    { 0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08, 0x00 },  // ')'
    { 0x00, 0x04, 0x15, 0x0e, 0x15, 0x04, 0x00, 0x00 },  // '*'
    { 0x00, 0x04, 0x04, 0x1f, 0x04, 0x04, 0x00, 0x00 },  // '+'
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x04, 0x08 },  // ','
    { 0x00, 0x00, 0x00, 0x1f, 0x00, 0x00, 0x00, 0x00 },  // '-'
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x0c, 0x0c, 0x00 },  // '.'
    { 0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x00, 0x00 },  // '/'
    { 0x0e, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0e, 0x00 },  // '0'
    { 0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e, 0x00 },  // '1'
    { 0x0e, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1f, 0x00 },  // '2'
    { 0x1f, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0e, 0x00 },  // '3'
    { 0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02, 0x00 },  // '4'
    { 0x1f, 0x10, 0x1e, 0x01, 0x01, 0x11, 0x0e, 0x00 },  // '5'
    { 0x06, 0x08, 0x10, 0x1e, 0x11, 0x11, 0x0e, 0x00 },  // '6'
    { 0x1f, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08, 0x00 },  // '7'
    { 0x0e, 0x11, 0x11, 0x0e, 0x11, 0x11, 0x0e, 0x00 },  // '8'
    { 0x0e, 0x11, 0x11, 0x0f, 0x01, 0x02, 0x0c, 0x00 },  // '9'
    { 0x00, 0x0c, 0x0c, 0x00, 0x0c, 0x0c, 0x00, 0x00 },  // ':'
    { 0x00, 0x0c, 0x0c, 0x00, 0x0c, 0x0c, 0x08, 0x00 },  // ';'
    { 0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02, 0x00 },  // '<'
    { 0x00, 0x00, 0x1f, 0x00, 0x1f, 0x00, 0x00, 0x00 },  // '='
    { 0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08, 0x00 },  // '>'
    { 0x0e, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04, 0x00 },  // '?'
    { 0x0e, 0x11, 0x01, 0x0d, 0x15, 0x15, 0x0e, 0x00 },  // '@'
    { 0x0e, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11, 0x00 },  // 'A'
    { 0x1e, 0x11, 0x11, 0x1e, 0x11, 0x11, 0x1e, 0x00 },  // 'B'
    { 0x0e, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0e, 0x00 },  // 'C'
    { 0x1c, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1c, 0x00 },  // 'D'
    { 0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f, 0x00 },  // 'E'
    { 0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x10, 0x00 },  // 'F'
    { 0x0e, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0f, 0x00 },  // 'G'
    { 0x11, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11, 0x00 },  // 'H'
    { 0x0e, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e, 0x00 },  // 'I'
    { 0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0c, 0x00 },  // 'J'
    { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11, 0x00 },  // 'K'
    { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f, 0x00 },  // 'L'
    { 0x11, 0x1b, 0x15, 0x15, 0x11, 0x11, 0x11, 0x00 },  // 'M'
    { 0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x00 },  // 'N'
    { 0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e, 0x00 },  // 'O'
    { 0x1e, 0x11, 0x11, 0x1e, 0x10, 0x10, 0x10, 0x00 },  // 'P'
    { 0x0e, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0d, 0x00 },  // 'Q'
    { 0x1e, 0x11, 0x11, 0x1e, 0x14, 0x12, 0x11, 0x00 },  // 'R'
    { 0x0f, 0x10, 0x10, 0x0e, 0x01, 0x01, 0x1e, 0x00 },  // 'S'
    { 0x1f, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x00 },  // 'T'
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e, 0x00 },  // 'U'
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0a, 0x04, 0x00 },  // 'V'
    { 0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0a, 0x00 },  // 'W'
    { 0x11, 0x11, 0x0a, 0x04, 0x0a, 0x11, 0x11, 0x00 },  // 'X'
    { 0x11, 0x11, 0x0a, 0x04, 0x04, 0x04, 0x04, 0x00 },  // 'Y'
    { 0x1f, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1f, 0x00 },  // 'Z'
    { 0x0e, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0e, 0x00 },  // '['
    { 0x00, 0x10, 0x08, 0x04, 0x02, 0x01, 0x00, 0x00 },  // '\\'
    { 0x0e, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0e, 0x00 },  // ']'
    { 0x04, 0x0a, 0x11, 0x00, 0x00, 0x00, 0x00, 0x00 },  // '^'
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1f, 0x00 },  // '_'
    { 0x08, 0x04, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00 },  // '`'
    { 0x00, 0x00, 0x0e, 0x01, 0x0f, 0x11, 0x0f, 0x00 },  // 'a'
    { 0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x1e, 0x00 },  // 'b'
    { 0x00, 0x00, 0x0e, 0x10, 0x10, 0x11, 0x0e, 0x00 },  // 'c'
    { 0x01, 0x01, 0x0d, 0x13, 0x11, 0x11, 0x0f, 0x00 },  // 'd'
    { 0x00, 0x00, 0x0e, 0x11, 0x1f, 0x10, 0x0e, 0x00 },  // 'e'
    { 0x06, 0x09, 0x08, 0x1c, 0x08, 0x08, 0x08, 0x00 },  // 'f'
    { 0x00, 0x00, 0x0f, 0x11, 0x11, 0x0f, 0x01, 0x0e },  // 'g'
    { 0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x11, 0x00 },  // 'h'
    { 0x04, 0x00, 0x0c, 0x04, 0x04, 0x04, 0x0e, 0x00 },  // 'i'
    { 0x02, 0x00, 0x06, 0x02, 0x02, 0x02, 0x12, 0x0c },  // 'j'
    { 0x10, 0x10, 0x12, 0x14, 0x18, 0x14, 0x12, 0x00 },  // 'k'
    { 0x0c, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e, 0x00 },  // 'l'
    { 0x00, 0x00, 0x1a, 0x15, 0x15, 0x11, 0x11, 0x00 },  // 'm'
    { 0x00, 0x00, 0x16, 0x19, 0x11, 0x11, 0x11, 0x00 },  // 'n'
    { 0x00, 0x00, 0x0e, 0x11, 0x11, 0x11, 0x0e, 0x00 },  // 'o'
    { 0x00, 0x00, 0x1e, 0x11, 0x11, 0x1e, 0x10, 0x10 },  // 'p'
    { 0x00, 0x00, 0x0f, 0x11, 0x11, 0x0f, 0x01, 0x01 },  // 'q'
    { 0x00, 0x00, 0x16, 0x19, 0x10, 0x10, 0x10, 0x00 },  // 'r'
    { 0x00, 0x00, 0x0f, 0x10, 0x0e, 0x01, 0x1e, 0x00 },  // 's'
    { 0x08, 0x08, 0x1c, 0x08, 0x08, 0x09, 0x06, 0x00 },  // 't'
    { 0x00, 0x00, 0x11, 0x11, 0x11, 0x13, 0x0d, 0x00 },  // 'u'
    { 0x00, 0x00, 0x11, 0x11, 0x11, 0x0a, 0x04, 0x00 },  // 'v'
    { 0x00, 0x00, 0x11, 0x11, 0x15, 0x15, 0x0a, 0x00 },  // 'w'
    { 0x00, 0x00, 0x11, 0x0a, 0x04, 0x0a, 0x11, 0x00 },  // 'x'
    { 0x00, 0x00, 0x11, 0x11, 0x11, 0x0f, 0x01, 0x0e },  // 'y'
    { 0x00, 0x00, 0x1f, 0x02, 0x04, 0x08, 0x1f, 0x00 },  // 'z'
    { 0x02, 0x04, 0x04, 0x08, 0x04, 0x04, 0x02, 0x00 },  // '{'
    { 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x00 },  // '|'
    { 0x08, 0x04, 0x04, 0x02, 0x04, 0x04, 0x08, 0x00 },  // '}'
    { 0x00, 0x00, 0x08, 0x15, 0x02, 0x00, 0x00, 0x00 },  // '~'
};

/** Glyph for the degree sign. */
static const uint8_t _wlm_dockapp_font_degree[WLM_DOCKAPP_FONT_ROWS] = {
    0x0c, 0x12, 0x12, 0x0c, 0x00, 0x00, 0x00, 0x00 };

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/** Draws into the buffer, through the app's draw callback. */
static bool _wlm_dockapp_draw(bs_gfxbuf_t *gfxbuf_ptr, void *ud_ptr)
{
    wlm_dockapp_t *dockapp_ptr = ud_ptr;
    bs_gfxbuf_clear(gfxbuf_ptr, 0);

    cairo_t *cairo_ptr = cairo_create_from_bs_gfxbuf(gfxbuf_ptr);
    if (NULL == cairo_ptr) {
        bs_log(BS_ERROR, "Failed cairo_create_from_bs_gfxbuf(%p)", gfxbuf_ptr);
        return false;
    }
    dockapp_ptr->config_ptr->draw_fn(
        dockapp_ptr->config_ptr->state_ptr,
        cairo_ptr,
        gfxbuf_ptr->width,
        gfxbuf_ptr->height);
    cairo_destroy(cairo_ptr);
    return true;
}

/* ------------------------------------------------------------------------- */
/** Requests a redraw, once the buffer is ready. */
static void _wlm_dockapp_request_redraw(wlm_dockapp_t *dockapp_ptr)
{
    if (NULL == dockapp_ptr->dblbuf_ptr) return;
    wlmcl_dblbuf_register_ready_callback(
        dockapp_ptr->dblbuf_ptr, _wlm_dockapp_draw, dockapp_ptr);
}

/* ------------------------------------------------------------------------- */
/** Returns the next tick time, aligned to multiples of the interval. */
static uint64_t _wlm_dockapp_next_tick(uint64_t interval_usec)
{
    return (bs_usec() / interval_usec + 1) * interval_usec;
}

/* ------------------------------------------------------------------------- */
/** Timer callback: Updates state and re-arms the timer. */
static void _wlm_dockapp_timer(wlmcl_client_t *client_ptr, void *ud_ptr)
{
    wlm_dockapp_t *dockapp_ptr = ud_ptr;
    const wlm_dockapp_config_t *config_ptr = dockapp_ptr->config_ptr;

    if (NULL == config_ptr->update_fn ||
        config_ptr->update_fn(config_ptr->state_ptr)) {
        _wlm_dockapp_request_redraw(dockapp_ptr);
    }
    wlmcl_client_register_timer(
        client_ptr,
        _wlm_dockapp_next_tick(dockapp_ptr->interval_usec),
        _wlm_dockapp_timer,
        dockapp_ptr);
}

/* ------------------------------------------------------------------------- */
/** Handles icon configure events: (Re)creates the double buffer. */
static void _wlm_dockapp_configure(void *ud_ptr, uint32_t width, uint32_t height)
{
    wlm_dockapp_t *dockapp_ptr = ud_ptr;
    if (NULL != dockapp_ptr->dblbuf_ptr) {
        wlmcl_dblbuf_destroy(dockapp_ptr->dblbuf_ptr);
    }
    dockapp_ptr->dblbuf_ptr = wlmcl_dblbuf_create(
        wlmcl_client_attributes(dockapp_ptr->wlclient_ptr)->app_id_ptr,
        wlmcl_icon_wl_surface(dockapp_ptr->icon_ptr),
        wlmcl_client_attributes(dockapp_ptr->wlclient_ptr)->wl_shm_ptr,
        width,
        height);
    if (NULL == dockapp_ptr->dblbuf_ptr) {
        bs_log(BS_FATAL, "Failed wlmcl_dblbuf_create.");
        return;
    }
    _wlm_dockapp_request_redraw(dockapp_ptr);
}

/* ------------------------------------------------------------------------- */
/** Forwards pointer button events on the icon to the app. */
static void _wlm_dockapp_handle_pointer_button(
    struct wl_listener *listener_ptr,
    void *data_ptr)
{
    wlm_dockapp_t *dockapp_ptr = BS_CONTAINER_OF(
        listener_ptr, wlm_dockapp_t, pointer_button_listener);
    struct wlmcl_client_pointer_button_event *event_ptr = data_ptr;
    const wlm_dockapp_config_t *config_ptr = dockapp_ptr->config_ptr;

    if (event_ptr->wl_surface_ptr !=
        wlmcl_icon_wl_surface(dockapp_ptr->icon_ptr)) return;
    if (config_ptr->button_fn(config_ptr->state_ptr,
                              event_ptr->x, event_ptr->y,
                              event_ptr->button, event_ptr->pressed)) {
        _wlm_dockapp_request_redraw(dockapp_ptr);
    }
}

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
int wlm_dockapp_run(int argc, const char **argv,
                    const wlm_dockapp_config_t *config_ptr)
{
    static const bs_arg_t no_args[] = { BS_ARG_SENTINEL() };
    const bs_arg_t *args_ptr = config_ptr->args_ptr;
    if (NULL == args_ptr) args_ptr = no_args;

    if (!bs_arg_parse(args_ptr, BS_ARG_MODE_NO_EXTRA, &argc, argv)) {
        fprintf(stderr, "Usage: %s [options]\n", argv[0]);
        bs_arg_print_usage(stderr, args_ptr);
        return EXIT_FAILURE;
    }

    int rv = EXIT_FAILURE;
    if (NULL != config_ptr->init_fn &&
        !config_ptr->init_fn(config_ptr->state_ptr)) {
        bs_arg_cleanup(args_ptr);
        return EXIT_FAILURE;
    }

    wlm_dockapp_t dockapp = {
        .config_ptr = config_ptr,
        .interval_usec = config_ptr->interval_usec
    };
    if (NULL != config_ptr->interval_msec_ptr) {
        dockapp.interval_usec = *config_ptr->interval_msec_ptr * 1000ULL;
    }
    dockapp.wlclient_ptr = wlmcl_client_create(config_ptr->app_id_ptr);
    if (NULL == dockapp.wlclient_ptr) goto cleanup;

    // TODO(kaeser@gubbe.ch): Move icon_protocol to @ref wlmcl_client_register,
    // and permit clients to be registerd as 'required'.
    wl_display_roundtrip(
        wlmcl_client_attributes(dockapp.wlclient_ptr)->wl_display_ptr);
    wl_display_roundtrip(
        wlmcl_client_attributes(dockapp.wlclient_ptr)->wl_display_ptr);
    if (!wlmcl_icon_supported(dockapp.wlclient_ptr)) {
        bs_log(BS_ERROR, "icon protocol is not supported.");
        goto cleanup;
    }

    dockapp.icon_ptr = wlmcl_icon_create(dockapp.wlclient_ptr);
    if (NULL == dockapp.icon_ptr) {
        bs_log(BS_ERROR, "Failed wlmcl_icon_create(%p)", dockapp.wlclient_ptr);
        goto cleanup;
    }
    wlmcl_icon_register_configure_callback(
        dockapp.icon_ptr, _wlm_dockapp_configure, &dockapp);

    if (NULL != config_ptr->button_fn) {
        dockapp.pointer_button_listener.notify =
            _wlm_dockapp_handle_pointer_button;
        wl_signal_add(
            &wlmcl_client_events(dockapp.wlclient_ptr)->pointer_button,
            &dockapp.pointer_button_listener);
    }

    if (0 < dockapp.interval_usec) {
        wlmcl_client_register_timer(
            dockapp.wlclient_ptr,
            _wlm_dockapp_next_tick(dockapp.interval_usec),
            _wlm_dockapp_timer,
            &dockapp);
    }

    wlmcl_client_run(dockapp.wlclient_ptr);
    rv = EXIT_SUCCESS;

cleanup:
    if (NULL != dockapp.pointer_button_listener.notify) {
        wl_list_remove(&dockapp.pointer_button_listener.link);
    }
    if (NULL != dockapp.icon_ptr) wlmcl_icon_destroy(dockapp.icon_ptr);
    if (NULL != dockapp.dblbuf_ptr) wlmcl_dblbuf_destroy(dockapp.dblbuf_ptr);
    if (NULL != dockapp.wlclient_ptr) wlmcl_client_destroy(dockapp.wlclient_ptr);
    if (NULL != config_ptr->fini_fn) config_ptr->fini_fn(config_ptr->state_ptr);
    bs_arg_cleanup(args_ptr);
    return rv;
}

/* ------------------------------------------------------------------------- */
void wlm_dockapp_scale(cairo_t *cairo_ptr, unsigned width, unsigned height)
{
    cairo_scale(cairo_ptr, width / 64.0, height / 64.0);
}

/* ------------------------------------------------------------------------- */
void wlm_dockapp_draw_panel(cairo_t *cairo_ptr,
                            double x, double y,
                            double width, double height,
                            uint32_t color)
{
    // Snap to device pixels, so the bezel lines stay crisp.
    double x1 = x + width, y1 = y + height, bw = 1.0, bh = 0;
    cairo_user_to_device(cairo_ptr, &x, &y);
    cairo_user_to_device(cairo_ptr, &x1, &y1);
    cairo_user_to_device_distance(cairo_ptr, &bw, &bh);
    int ix = (int)lround(x), iy = (int)lround(y);
    int iw = (int)lround(x1) - ix, ih = (int)lround(y1) - iy;
    int b = bw < 1.5 ? 1 : (int)lround(bw);

    cairo_save(cairo_ptr);
    cairo_identity_matrix(cairo_ptr);
    cairo_set_antialias(cairo_ptr, CAIRO_ANTIALIAS_NONE);
    cairo_set_source_argb8888(cairo_ptr, color);
    cairo_rectangle(cairo_ptr, ix, iy, iw, ih);
    cairo_fill(cairo_ptr);

    // A sunken bezel: Dark at top-left, bright at bottom-right.
    cairo_set_source_rgba(cairo_ptr, 0.0, 0.0, 0.0, 0.6);
    cairo_rectangle(cairo_ptr, ix, iy, iw, b);
    cairo_rectangle(cairo_ptr, ix, iy + b, b, ih - b);
    cairo_fill(cairo_ptr);
    cairo_set_source_rgba(cairo_ptr, 1.0, 1.0, 1.0, 0.4);
    cairo_rectangle(cairo_ptr, ix + b, iy + ih - b, iw - b, b);
    cairo_rectangle(cairo_ptr, ix + iw - b, iy + b, b, ih - 2 * b);
    cairo_fill(cairo_ptr);
    cairo_restore(cairo_ptr);
}

/* ------------------------------------------------------------------------- */
/** Returns the glyph for the UTF-8 sequence at `*p_ptr`, and advances it. */
static const uint8_t *_wlm_dockapp_next_glyph(const char **p_ptr)
{
    const unsigned char *p = (const unsigned char*)*p_ptr;
    if (0xc2 == p[0] && 0xb0 == p[1]) {
        *p_ptr += 2;
        return _wlm_dockapp_font_degree;
    }
    *p_ptr += 1;
    if (p[0] < 32 || p[0] > 126) return _wlm_dockapp_font['?' - 32];
    return _wlm_dockapp_font[p[0] - 32];
}

/* ------------------------------------------------------------------------- */
/** Returns the number of glyphs in `text_ptr`. */
static unsigned _wlm_dockapp_glyph_count(const char *text_ptr)
{
    unsigned n = 0;
    while ('\0' != *text_ptr) {
        _wlm_dockapp_next_glyph(&text_ptr);
        n++;
    }
    return n;
}

/* ------------------------------------------------------------------------- */
/** Returns the magnification: Device pixels per font pixel. */
static int _wlm_dockapp_font_scale(cairo_t *cairo_ptr, double size)
{
    double dx = size, dy = 0;
    cairo_user_to_device_distance(cairo_ptr, &dx, &dy);
    int scale = (int)floor(sqrt(dx * dx + dy * dy) / 7.0 + 0.3);
    return scale < 1 ? 1 : scale;
}

/* ------------------------------------------------------------------------- */
/** Draws text at a device pixel position (left, baseline). */
static void _wlm_dockapp_draw_text_device(cairo_t *cairo_ptr,
                                          double dx, double dy,
                                          int scale,
                                          uint32_t color,
                                          const char *text_ptr)
{
    int x = (int)lround(dx), baseline = (int)lround(dy);
    cairo_save(cairo_ptr);
    cairo_identity_matrix(cairo_ptr);
    cairo_set_antialias(cairo_ptr, CAIRO_ANTIALIAS_NONE);
    cairo_set_source_argb8888(cairo_ptr, color);
    while ('\0' != *text_ptr) {
        const uint8_t *glyph_ptr = _wlm_dockapp_next_glyph(&text_ptr);
        for (int row = 0; row < WLM_DOCKAPP_FONT_ROWS; ++row) {
            for (int col = 0; col < WLM_DOCKAPP_FONT_COLS; ++col) {
                if (0 == (glyph_ptr[row] & (0x10 >> col))) continue;
                cairo_rectangle(
                    cairo_ptr,
                    x + col * scale,
                    baseline + (row - 7) * scale,
                    scale, scale);
            }
        }
        x += (WLM_DOCKAPP_FONT_COLS + 1) * scale;
    }
    cairo_fill(cairo_ptr);
    cairo_restore(cairo_ptr);
}

/* ------------------------------------------------------------------------- */
void wlm_dockapp_draw_text(cairo_t *cairo_ptr,
                           double x, double y,
                           double size,
                           uint32_t color,
                           const char *text_ptr)
{
    cairo_user_to_device(cairo_ptr, &x, &y);
    _wlm_dockapp_draw_text_device(
        cairo_ptr, x, y, _wlm_dockapp_font_scale(cairo_ptr, size),
        color, text_ptr);
}

/* ------------------------------------------------------------------------- */
/** Returns the width of the text, in device pixels. */
static int _wlm_dockapp_text_width_device(int scale, const char *text_ptr)
{
    unsigned n = _wlm_dockapp_glyph_count(text_ptr);
    return 0 < n ? (int)n * (WLM_DOCKAPP_FONT_COLS + 1) * scale - scale : 0;
}

/* ------------------------------------------------------------------------- */
double wlm_dockapp_text_width(cairo_t *cairo_ptr,
                              double size,
                              const char *text_ptr)
{
    double w = _wlm_dockapp_text_width_device(
        _wlm_dockapp_font_scale(cairo_ptr, size), text_ptr);
    double h = 0;
    cairo_device_to_user_distance(cairo_ptr, &w, &h);
    return w;
}

/* ------------------------------------------------------------------------- */
void wlm_dockapp_draw_text_centered(cairo_t *cairo_ptr,
                                    double x, double y,
                                    double size,
                                    uint32_t color,
                                    const char *text_ptr)
{
    int scale = _wlm_dockapp_font_scale(cairo_ptr, size);
    int width = _wlm_dockapp_text_width_device(scale, text_ptr);
    cairo_user_to_device(cairo_ptr, &x, &y);
    _wlm_dockapp_draw_text_device(
        cairo_ptr, floor(x - width / 2.0), y, scale, color, text_ptr);
}

/* ------------------------------------------------------------------------- */
void wlm_dockapp_format_rate(char *buf_ptr, size_t size, double rate)
{
    static const char units[] = { 'B', 'K', 'M', 'G', 'T' };
    unsigned u = 0;
    while (rate >= 1000.0 && u < sizeof(units) - 1) {
        rate /= 1024.0;
        u++;
    }
    if (0 < u && rate < 10.0) {
        snprintf(buf_ptr, size, "%.1f%c", rate, units[u]);
    } else {
        snprintf(buf_ptr, size, "%.0f%c", rate, units[u]);
    }
}

/* == End of wlm_dockapp.c ================================================= */
