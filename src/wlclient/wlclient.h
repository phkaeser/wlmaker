/* ========================================================================= */
/**
 * @file wlclient.h
 *
 * @copyright
 * Copyright (c) 2026 Philipp Kaeser (kaeser@gubbe.ch)
 * Copyright 2023 Google LLC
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
#ifndef __WLMAKER_WLCLIENT_H__
#define __WLMAKER_WLCLIENT_H__

#include <inttypes.h>
#include <libbase/libbase.h>
#include <libbase/signal.h>
#include <stdbool.h>
#include <wayland-server-core.h>
#include <xkbcommon/xkbcommon.h>

struct wl_interface;

/** Forward declaration: Wayland client handle. */
typedef struct _wlmcl_client_t wlmcl_client_t;

#ifdef __cplusplus
extern "C" {
#endif  // __cplusplus

/**
 * A client's callback, as used in @ref wlmcl_client_register_timer.
 *
 * @param wlmcl_client_ptr
 * @param ud_ptr
 */
typedef void (*wlmcl_client_callback_t)(
    wlmcl_client_t *wlmcl_client_ptr,
    void *ud_ptr);

/** Accessor to 'public' client attributes. */
struct wlmcl_client_attributes {
    /** The bound Input Observation. */
    struct ext_input_observation_manager_v1 *input_observation_manager_ptr;
    /** Wayland display connection. */
    struct wl_display         *wl_display_ptr;
    /** The bound compositor interface. */
    struct wl_compositor      *wl_compositor_ptr;
    /** Pointer state, if & when the seat has the capability. */
    struct wl_pointer         *wl_pointer_ptr;
    /** The bound seat. */
    struct wl_seat            *wl_seat_ptr;
    /** The bound SHM interface. */
    struct wl_shm             *wl_shm_ptr;
    /** The bound cursor shape manager. Will be NULL if not supported. */
    struct wp_cursor_shape_manager_v1 *cursor_shape_manager_ptr;
    /** The bound XDG wm_base interface. */
    struct xdg_wm_base        *xdg_wm_base_ptr;
    /** The bound Toplevel Icon Manager. Will be NULL if not supported. */
    struct zwlmaker_icon_manager_v1 *icon_manager_ptr;
    /** The bound XDG decoration manager. NULL if not supported. */
    struct zxdg_decoration_manager_v1 *xdg_decoration_manager_ptr;
    /** Application ID, as a string. Or NULL, if not set. */
    const char                *app_id_ptr;
};

/** Events of the client. */
struct wlmcl_client_events {
    /** A key was pressed. */
    struct wl_signal          key;
    /** Keymap was updated. Provides struct xkb_keymap*. */
    struct wl_signal          keymap;
    /** Keyboard repeat information was updated. No argument. */
    struct wl_signal          keyboard_repeat_info;
    /** Indicates the outputs have changed. A bs_dllist_t of outputs. */
    struct bs_signal          outputs_changed;
    /**
     * A pointer button was pressed or released on one of the client's
     * surfaces. Provides struct wlmcl_client_pointer_button_event *.
     */
    struct wl_signal          pointer_button;
};

/** Key event. */
struct wlmcl_client_key_event {
    /** The key. */
    xkb_keysym_t              keysym;
    /** Wheter it was pressed (true) or released. */
    bool                      pressed;
};

/** Pointer button event. */
struct wlmcl_client_pointer_button_event {
    /** The surface that has pointer focus. */
    struct wl_surface         *wl_surface_ptr;
    /** Pointer X position, in surface-local coordinates. */
    double                    x;
    /** Pointer Y position, in surface-local coordinates. */
    double                    y;
    /** The button, as a linux/input-event-codes.h code (eg. BTN_LEFT). */
    uint32_t                  button;
    /** Whether it was pressed (true) or released. */
    bool                      pressed;
};

/**
 * Creates a wayland client for simple buffer interactions.
 *
 * @param app_id_ptr          Application ID or NULL if not set.
 *
 * @return The client state, or NULL on error. The state needs to be free'd
 *     via @ref wlmcl_client_destroy.
 */
wlmcl_client_t *wlmcl_client_create(const char *app_id_ptr);

/**
 * Destroys the wayland client, as created by @ref wlmcl_client_create.
 *
 * @param wlmcl_client_ptr
 */
void wlmcl_client_destroy(wlmcl_client_t *wlmcl_client_ptr);

/**
 * Registers an interface to be set up by the client.
 *
 * @param client_ptr
 * @param wl_interface_ptr
 * @param desired_version
 * @param required
 * @param setup
 * @param userdata_ptr
 *
 * @return The bound interface, or NULL on errror.
 */
struct wlmcl_client_interface *wlmcl_client_register_interface(
    wlmcl_client_t *client_ptr,
    const struct wl_interface *wl_interface_ptr,
    uint32_t desired_version,
    bool required,
    void (*setup)(void *userdata_ptr, void *bound_interface_ptr, uint32_t name),
    void *userdata_ptr);

/**
 * Performs wl_display_roundtrip for initializing the interfaces.
 *
 * @param client_ptr
 *
 * @return whether all registered required interfaces were initialized.
 */
bool wlmcl_client_initialize(wlmcl_client_t *client_ptr);

/**
 * Gets the active keymap of the client.
 *
 * @param wlmcl_client_ptr
 *
 * @return Pointer to struct xkb_keymap or NULL if not set.
 */
struct xkb_keymap *wlmcl_client_get_keymap(wlmcl_client_t *wlmcl_client_ptr);

/**
 * Gets keyboard repeat information.
 *
 * @param wlmcl_client_ptr
 * @param rate_ptr
 * @param delay_ptr
 *
 * @return false, if repat_info has not been set by the compositor yet.
 */
bool wlmcl_client_get_repeat_info(
    wlmcl_client_t *wlmcl_client_ptr,
    int32_t *rate_ptr,
    int32_t *delay_ptr);

/**
 * Gets the client attributes.
 *
 * @param wlmcl_client_ptr
 *
 * @return A pointer to the attributes.
 */
const struct wlmcl_client_attributes *wlmcl_client_attributes(
    const wlmcl_client_t *wlmcl_client_ptr);

/** @return A pointer to @ref wlmcl_client_t::events. */
struct wlmcl_client_events *wlmcl_client_events(wlmcl_client_t *wlmcl_client_ptr);

/** @return The signal file descriptor monitored by the client. */
int wlmcl_client_signal_fd(wlmcl_client_t *wlmcl_client_ptr);

/**
 * Runs the client's mainloop.
 *
 * @param wlmcl_client_ptr
 */
void wlmcl_client_run(wlmcl_client_t *wlmcl_client_ptr);

/**
 * Requests termination of the client-s mainloop. This takes effect only once
 * the mainloop wraps up an iteration.
 *
 * @param wlmcl_client_ptr
 */
void wlmcl_client_request_terminate(wlmcl_client_t *wlmcl_client_ptr);

/** Returns the list of outputs. */
bs_dllist_t *wlmcl_client_outputs(wlmcl_client_t *wlmcl_client_ptr);

/**
 * Registers a timer with the client.
 *
 * Once the system clock reaches (or has passed) `target_usec`, `callback` will
 * be called with the provided arguments. This is a one-time registration. For
 * repeated calls, clients need to re-register.
 *
 * @param wlmcl_client_ptr
 * @param target_usec
 * @param callback
 * @param callback_ud_ptr
 *
 * @return true on success.
 */
bool wlmcl_client_register_timer(
    wlmcl_client_t *wlmcl_client_ptr,
    uint64_t target_usec,
    wlmcl_client_callback_t callback,
    void *callback_ud_ptr);

#ifdef __cplusplus
}  // extern "C"
#endif  // __cplusplus

#endif /* __WLMAKER_WLCLIENT_H__ */
/* == End of wlclient.h ==================================================== */
