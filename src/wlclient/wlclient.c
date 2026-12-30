/* ========================================================================= */
/**
 * @file wlclient.c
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

#include "wlclient.h"

#include <errno.h>
#include <inttypes.h>
#include <libbase/libbase.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/types.h>
#include <unistd.h>
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>
#include <wayland-server-core.h>
#include <wayland-util.h>
#include <xkbcommon/xkbcommon.h>

#include "wlmaker-icon-unstable-v1-client-protocol.h"
#include "ext-input-observation-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"
#include "xdg-decoration-client-protocol.h"
#include "cursor-shape-v1-client-protocol.h"

#include "output.h"

struct wl_keyboard;
struct wl_pointer;
struct wl_registry;
struct wl_seat;
struct wl_surface;

/* == Declarations ========================================================= */

/** State of the wayland client. */
struct _wlmcl_client_t {
    /** Shareable attributes. */
    struct wlmcl_client_attributes attributes;

    /** Events. */
    struct wlmcl_client_events events;

    /** Registered interfaces, through @ref wlmcl_client_interface::dlnode. */
    bs_dllist_t               registered_interfaces;

    /** XKB context. */
    struct xkb_context        *xkb_context_ptr;
    /** XKB keymap. */
    struct xkb_keymap         *xkb_keymap_ptr;
    /** XKB state. */
    struct xkb_state          *xkb_state_ptr;

    /** Repeat rate, if given. */
    int32_t                   keyboard_repeat_rate;
    /** Repeat delay, if given. */
    int32_t                   keyboard_repeat_delay;
    /** Whether repeat info was set by the compositor. */
    bool                      keyboard_repeat_set;

    /** Registry singleton for the above connection. */
    struct wl_registry        *wl_registry_ptr;
    /** Pointer state, if & when the seat has the capability. */
    struct wl_pointer         *wl_pointer_ptr;
    /** Keyboard state, if & when the seat has the capability. */
    struct wl_keyboard        *wl_keyboard_ptr;

    /** The surface that currently has pointer focus, or NULL. */
    struct wl_surface         *pointer_wl_surface_ptr;
    /** Most recent pointer X position, surface-local. */
    double                    pointer_x;
    /** Most recent pointer Y position, surface-local. */
    double                    pointer_y;

    /** List of registered timers. TODO(kaeser@gubbe.ch): Replace with HEAP. */
    bs_dllist_t               timers;

    /** Output interface data. */
    struct wlmcl_output_interface *output_interface_ptr;

    /** File descriptor to monitor SIGINT. */
    int                       signal_fd;
    /** Whether @ref wlmcl_client_initialize was executed. */
    bool                      initialized;

    /** Whether to keep the client running. */
    volatile bool             keep_running;
};

/** State of a registered timer. */
typedef struct {
    /** Node within the list of timers, see `wlmcl_client_t.timers`. */
    bs_dllist_node_t          dlnode;
    /** Target time, in usec since epoch. */
    uint64_t                  target_usec;
    /** Callback once the timer is triggered. */
    wlmcl_client_callback_t       callback;
    /** Argument to the callback. */
    void                      *callback_ud_ptr;
} wlmcl_client_timer_t;

/** Descriptor for a wayland object to bind to. */
typedef struct {
    /** The interface definition. */
    const struct wl_interface *wl_interface_ptr;
    /** Version desired to bind to. */
    uint32_t                  desired_version;
    /** Offset of the bound interface, relative to `wlmcl_client_t`. */
    size_t                    bound_ptr_offset;
    /** Additional setup for this wayland object. */
    void (*setup)(wlmcl_client_t *client_ptr, void *bound_ptr, uint32_t name);
} object_t;

/** A client interface. */
struct wlmcl_client_interface {
    /** Member of @ref wlmcl_client_t::registered_interfaces. */
    bs_dllist_node_t          dlnode;

    /** The interface definition. */
    const struct wl_interface *wl_interface_ptr;
    /** Version desired to bind to. */
    uint32_t                  desired_version;
    /** Whether this interface is required. */
    bool                      required;
    /** Bindings for this interface. */
    size_t                    bindings;
    /** Additional setup for this wayland object. */
    void (*setup)(void *userdata_ptr, void *bound_interface_ptr, uint32_t name);
    /** Argument to @ref wlmcl_client_interface::setup. */
    void *userdata_ptr;
};

static void wl_to_bs_log(
    const char *fmt,
    va_list args);
static void _wlmcl_client_register_node_destroy(
    bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr);

static void handle_global_announce(
    void *data_ptr,
    struct wl_registry *wl_registry_ptr,
    uint32_t name,
    const char *interface_ptr,
    uint32_t version);
static void handle_global_remove(
    void *data_ptr,
    struct wl_registry *registry,
    uint32_t name);

static wlmcl_client_timer_t *wlmcl_client_timer_create(
    wlmcl_client_t *client_ptr,
    uint64_t target_usec,
    wlmcl_client_callback_t callback,
    void *callback_ud_ptr);
static void wlmcl_client_timer_destroy(
    wlmcl_client_timer_t *timer_ptr);

static void wlmcl_client_seat_setup(
    wlmcl_client_t *client_ptr,
    void *bound_interface_ptr,
    uint32_t name);
static void wlmcl_client_seat_handle_capabilities(
    void *data_ptr,
    struct wl_seat *wl_seat_ptr,
    uint32_t capabilities);
static void wlmcl_client_seat_handle_name(
    void *data_ptr,
    struct wl_seat *wl_seat_ptr,
    const char *name_ptr);

static void wlmcl_client_pointer_handle_enter(
    void *data_ptr,
    struct wl_pointer *wl_pointer,
    uint32_t serial,
    struct wl_surface *surface,
    wl_fixed_t surface_x,
    wl_fixed_t surface_y);
static void wlmcl_client_pointer_handle_leave(
    void *data,
    struct wl_pointer *wl_pointer,
    uint32_t serial,
    struct wl_surface *surface);
static void wlmcl_client_pointer_handle_motion(
    void *data,
    struct wl_pointer *wl_pointer,
    uint32_t time,
    wl_fixed_t surface_x,
    wl_fixed_t surface_y);
static void wlmcl_client_pointer_handle_button(
    void *data,
    struct wl_pointer *wl_pointer,
    uint32_t serial,
    uint32_t time,
    uint32_t button,
    uint32_t state);
static void wlmcl_client_pointer_handle_axis(
    void *data,
    struct wl_pointer *wl_pointer,
    uint32_t time,
    uint32_t axis,
    wl_fixed_t value);
static void wlmcl_client_pointer_handle_frame(
    void *data,
    struct wl_pointer *wl_pointer);
static void wlmcl_client_pointer_handle_axis_source(
    void *data,
    struct wl_pointer *wl_pointer,
    uint32_t axis_source);
static void wlmcl_client_pointer_handle_axis_stop(
    void *data,
    struct wl_pointer *wl_pointer,
    uint32_t time,
    uint32_t axis);
static void wlmcl_client_pointer_handle_axis_discrete(
    void *data,
    struct wl_pointer *wl_pointer,
    uint32_t axis,
    int32_t discrete);

static void _wlmcl_client_keyboard_handle_keymap(
    void *data_ptr,
    struct wl_keyboard *wl_keyboard_ptr,
    uint32_t format,
    int32_t fd,
    uint32_t size);
static void _wlmcl_client_keyboard_handle_enter(
    void *data_ptr,
    struct wl_keyboard *wl_keyboard_ptr,
    uint32_t serial,
    struct wl_surface *wl_surface_ptr,
    struct wl_array *keys);
static void _wlmcl_client_keyboard_handle_leave(
    void *data_ptr,
    struct wl_keyboard *wl_keyboard_ptr,
    uint32_t serial,
    struct wl_surface *wl_surface_ptr);
static void _wlmcl_client_keyboard_handle_key(
    void *data_ptr,
    struct wl_keyboard *wl_keyboard_ptr,
    uint32_t serial,
    uint32_t time,
    uint32_t key,
    uint32_t state);
static void _wlmcl_client_keyboard_handle_modifiers(
    void *data_ptr,
    struct wl_keyboard *wl_keyboard_ptr,
    uint32_t serial,
    uint32_t mods_depressed,
    uint32_t mods_latched,
    uint32_t mods_locked,
    uint32_t group);
static void _wlmcl_client_keyboard_handle_repeat_info(
    void *data_ptr,
    struct wl_keyboard *wl_keyboard_ptr,
    int32_t rate,
    int32_t delay);

/* == Data ================================================================= */

/** Listener for the registry, taking note of registry updates. */
static const struct wl_registry_listener registry_listener = {
    .global = handle_global_announce,
    .global_remove = handle_global_remove,
};

/** Listeners for the seat. */
static const struct wl_seat_listener wlmcl_client_seat_listener = {
    .capabilities = wlmcl_client_seat_handle_capabilities,
    .name = wlmcl_client_seat_handle_name,
};

/** Listeners for the pointer. */
static const struct wl_pointer_listener wlmcl_client_pointer_listener = {
    .enter = wlmcl_client_pointer_handle_enter,
    .leave = wlmcl_client_pointer_handle_leave,
    .motion = wlmcl_client_pointer_handle_motion,
    .button = wlmcl_client_pointer_handle_button,
    .axis = wlmcl_client_pointer_handle_axis,
    .frame = wlmcl_client_pointer_handle_frame,
    .axis_source = wlmcl_client_pointer_handle_axis_source,
    .axis_stop = wlmcl_client_pointer_handle_axis_stop,
    .axis_discrete = wlmcl_client_pointer_handle_axis_discrete,
};

/** Listeners for the keyboard. */
static const struct wl_keyboard_listener wlmcl_client_keyboard_listener = {
    .keymap = _wlmcl_client_keyboard_handle_keymap,
    .enter = _wlmcl_client_keyboard_handle_enter,
    .leave = _wlmcl_client_keyboard_handle_leave,
    .key = _wlmcl_client_keyboard_handle_key,
    .modifiers = _wlmcl_client_keyboard_handle_modifiers,
    .repeat_info = _wlmcl_client_keyboard_handle_repeat_info
};

/** List of wayland objects we want to bind to. */
static const object_t objects[] = {
    { &wp_cursor_shape_manager_v1_interface, 1,
      offsetof(struct wlmcl_client_attributes, cursor_shape_manager_ptr), NULL },
    { &zwlmaker_icon_manager_v1_interface, 1,
      offsetof(struct wlmcl_client_attributes, icon_manager_ptr), NULL },
    { &ext_input_observation_manager_v1_interface, 1,
      offsetof(struct wlmcl_client_attributes, input_observation_manager_ptr), NULL },
    { &wl_compositor_interface, 4,
      offsetof(struct wlmcl_client_attributes, wl_compositor_ptr), NULL },
    { &wl_seat_interface, 5,
      offsetof(struct wlmcl_client_attributes, wl_seat_ptr), wlmcl_client_seat_setup },
    { &wl_shm_interface, 1,
      offsetof(struct wlmcl_client_attributes, wl_shm_ptr), NULL },
    { &zxdg_decoration_manager_v1_interface, 1,
      offsetof(struct wlmcl_client_attributes, xdg_decoration_manager_ptr), NULL },
    { &xdg_wm_base_interface, 1,
      offsetof(struct wlmcl_client_attributes, xdg_wm_base_ptr), NULL },

    { NULL, 0, 0, NULL }  // sentinel.
};

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
wlmcl_client_t *wlmcl_client_create(const char *app_id_ptr)
{
    wlmcl_client_t *wlclient_ptr = logged_calloc(1, sizeof(*wlclient_ptr));
    if (NULL == wlclient_ptr) return NULL;
    wl_log_set_handler_client(wl_to_bs_log);

    wl_signal_init(&wlclient_ptr->events.key);
    wl_signal_init(&wlclient_ptr->events.keymap);
    wl_signal_init(&wlclient_ptr->events.keyboard_repeat_info);
    wl_signal_init(&wlclient_ptr->events.pointer_button);

    if (NULL != app_id_ptr) {
        wlclient_ptr->attributes.app_id_ptr = logged_strdup(app_id_ptr);
        if (NULL == wlclient_ptr->attributes.app_id_ptr) {
            wlmcl_client_destroy(wlclient_ptr);
            return NULL;
        }
    }

    sigset_t signal_set;
    if (sigemptyset(&signal_set)) {
        bs_log(BS_ERROR | BS_ERRNO, "Failed sigemptyset(%p)", &signal_set);
        wlmcl_client_destroy(wlclient_ptr);
        return NULL;
    }
    if (sigaddset(&signal_set, SIGINT)) {
        bs_log(BS_ERROR | BS_ERRNO, "Failed sigemptyset(%p, %d)",
               &signal_set, SIGINT);
        wlmcl_client_destroy(wlclient_ptr);
        return NULL;
    }
    if (sigprocmask(SIG_BLOCK, &signal_set, NULL) == -1) {
        bs_log(BS_ERROR | BS_ERRNO, "Failed sigprocmask(SIG_BLOCK, %p, NULL)",
               &signal_set);
        wlmcl_client_destroy(wlclient_ptr);
        return NULL;
    }
    wlclient_ptr->signal_fd = signalfd(-1, &signal_set, SFD_NONBLOCK);
    if (0 >= wlclient_ptr->signal_fd) {
        bs_log(BS_ERROR | BS_ERRNO, "Failed signalfd(-1, %p, SFD_NONBLOCK)",
               &signal_set);
        wlmcl_client_destroy(wlclient_ptr);
        return NULL;
    }

    wlclient_ptr->xkb_context_ptr = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (NULL == wlclient_ptr->xkb_context_ptr) {
        bs_log(BS_ERROR, "Failex xkb_context_new(XKB_CONTEXT_NO_FLAGS)");
        wlmcl_client_destroy(wlclient_ptr);
        return NULL;
    }

    wlclient_ptr->attributes.wl_display_ptr = wl_display_connect(NULL);
    if (NULL == wlclient_ptr->attributes.wl_display_ptr) {
        bs_log(BS_ERROR, "Failed wl_display_connect(NULL).");
        wlmcl_client_destroy(wlclient_ptr);
        return NULL;
    }

    wlclient_ptr->wl_registry_ptr = wl_display_get_registry(
        wlclient_ptr->attributes.wl_display_ptr);
    if (NULL == wlclient_ptr->wl_registry_ptr) {
        bs_log(BS_ERROR, "Failed wl_display_get_registry(%p).",
               wlclient_ptr->wl_registry_ptr);
        wlmcl_client_destroy(wlclient_ptr);
        return NULL;
    }

    if (0 != wl_registry_add_listener(
            wlclient_ptr->wl_registry_ptr,
            &registry_listener,
            &wlclient_ptr->attributes)) {
        bs_log(BS_ERROR, "Failed wl_registry_add_listener(%p, %p, %p).",
               wlclient_ptr->wl_registry_ptr,
               &registry_listener,
               &wlclient_ptr->attributes);
        wlmcl_client_destroy(wlclient_ptr);
        return NULL;
    }

    wlclient_ptr->output_interface_ptr = wlmcl_output_interface_register(
        wlclient_ptr);
    if (NULL == wlclient_ptr->output_interface_ptr) {
        wlmcl_client_destroy(wlclient_ptr);
        return NULL;
    }

    return wlclient_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmcl_client_destroy(wlmcl_client_t *wlclient_ptr)
{
    if (NULL != wlclient_ptr->output_interface_ptr) {
        wlmcl_output_interface_unregister(wlclient_ptr->output_interface_ptr);
        wlclient_ptr->output_interface_ptr = NULL;
    }

    bs_dllist_node_t *dlnode_ptr;
    while (NULL != (dlnode_ptr = bs_dllist_pop_front(&wlclient_ptr->timers))) {
        wlmcl_client_timer_destroy((wlmcl_client_timer_t*)dlnode_ptr);
    }

    if (NULL != wlclient_ptr->wl_registry_ptr) {
        wl_registry_destroy(wlclient_ptr->wl_registry_ptr);
        wlclient_ptr->wl_registry_ptr = NULL;
    }

    if (NULL != wlclient_ptr->attributes.wl_display_ptr) {
        wl_display_disconnect(wlclient_ptr->attributes.wl_display_ptr);
        wlclient_ptr->attributes.wl_display_ptr = NULL;
    }

    if (NULL != wlclient_ptr->xkb_state_ptr) {
        xkb_state_unref(wlclient_ptr->xkb_state_ptr);
        wlclient_ptr->xkb_state_ptr = NULL;
    }
    if (NULL != wlclient_ptr->xkb_keymap_ptr) {
        xkb_keymap_unref(wlclient_ptr->xkb_keymap_ptr);
        wlclient_ptr->xkb_keymap_ptr = NULL;
    }
    if (NULL != wlclient_ptr->xkb_context_ptr) {
        xkb_context_unref(wlclient_ptr->xkb_context_ptr);
        wlclient_ptr->xkb_context_ptr = NULL;
    }

    if (0 < wlclient_ptr->signal_fd) {
        close(wlclient_ptr->signal_fd);
        wlclient_ptr->signal_fd = 0;
    }

    if (NULL != wlclient_ptr->attributes.app_id_ptr) {
        // Cheated when saying it's const...
        free((char*)wlclient_ptr->attributes.app_id_ptr);
        wlclient_ptr->attributes.app_id_ptr = NULL;
    }

    bs_dllist_for_each(
        &wlclient_ptr->registered_interfaces,
        _wlmcl_client_register_node_destroy,
        NULL);

    free(wlclient_ptr);
}

/* ------------------------------------------------------------------------- */
struct xkb_keymap *wlmcl_client_get_keymap(wlmcl_client_t *wlmcl_client_ptr)
{
    return wlmcl_client_ptr->xkb_keymap_ptr;
}

/* ------------------------------------------------------------------------- */
struct wlmcl_client_interface *wlmcl_client_register_interface(
    wlmcl_client_t *client_ptr,
    const struct wl_interface *wl_interface_ptr,
    uint32_t desired_version,
    bool required,
    void (*setup)(void *userdata_ptr, void *bound_interface_ptr, uint32_t name),
    void *userdata_ptr)
{
    struct wlmcl_client_interface *interface_ptr = logged_calloc(
        1, sizeof(*interface_ptr));
    if (NULL == interface_ptr) return NULL;

    interface_ptr->wl_interface_ptr = wl_interface_ptr;
    interface_ptr->desired_version = desired_version;
    interface_ptr->required = required;
    interface_ptr->setup = setup;
    interface_ptr->userdata_ptr = userdata_ptr;

    bs_dllist_push_back(
        &client_ptr->registered_interfaces,
        &interface_ptr->dlnode);
    return interface_ptr;
}

/* ------------------------------------------------------------------------- */
bool wlmcl_client_initialize(wlmcl_client_t *client_ptr)
{
    if (!client_ptr->initialized) {
        // Ensure there's 2 roundtrips for registering the main protocols and
        // 1st level derivatives (seats, outputs, shm formats).
        wl_display_roundtrip(client_ptr->attributes.wl_display_ptr);
        wl_display_roundtrip(client_ptr->attributes.wl_display_ptr);
        client_ptr->initialized = true;
    }

    for (bs_dllist_node_t *n = client_ptr->registered_interfaces.head_ptr;
         NULL != n;
         n = bs_dllist_node_iterator_forward(n)) {
        struct wlmcl_client_interface *interface_ptr = BS_CONTAINER_OF(
            n, struct wlmcl_client_interface, dlnode);
        if (interface_ptr->required && 0 >= interface_ptr->bindings) {
            bs_log(BS_ERROR, "Required interface %s not bound.",
                   interface_ptr->wl_interface_ptr->name);
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------------- */
bool wlmcl_client_get_repeat_info(
    wlmcl_client_t *client_ptr,
    int32_t *rate_ptr,
    int32_t *delay_ptr)
{
    if (NULL != rate_ptr) *rate_ptr = client_ptr->keyboard_repeat_rate;
    if (NULL != delay_ptr) *delay_ptr = client_ptr->keyboard_repeat_delay;
    return client_ptr->keyboard_repeat_set;
}

/* ------------------------------------------------------------------------- */
const struct wlmcl_client_attributes *wlmcl_client_attributes(
    const wlmcl_client_t *wlclient_ptr)
{
    return &wlclient_ptr->attributes;
}

/* ------------------------------------------------------------------------- */
struct wlmcl_client_events *wlmcl_client_events(wlmcl_client_t *wlclient_ptr)
{
    return &wlclient_ptr->events;
}

/* ------------------------------------------------------------------------- */
int wlmcl_client_signal_fd(wlmcl_client_t *wlclient_ptr)
{
    return wlclient_ptr->signal_fd;
}


/* ------------------------------------------------------------------------- */
// TODO(kaeser@gubbe.ch): Clean up.
void wlmcl_client_run(wlmcl_client_t *wlclient_ptr)
{
    wlmcl_client_initialize(wlclient_ptr);

    if (NULL == wlclient_ptr->attributes.wl_compositor_ptr) {
        bs_log(BS_ERROR, "'wl_compositor' interface not found on Wayland.");
        wlmcl_client_destroy(wlclient_ptr);
        return;
    }
    if (NULL == wlclient_ptr->attributes.wl_shm_ptr) {
        bs_log(BS_ERROR, "'wl_shm' interface not found on Wayland.");
        wlmcl_client_destroy(wlclient_ptr);
        return;
    }
    if (NULL == wlclient_ptr->attributes.xdg_wm_base_ptr) {
        bs_log(BS_ERROR, "'xdg_wm_base' interface not found on Wayland.");
        wlmcl_client_destroy(wlclient_ptr);
        return;
    }

    wlclient_ptr->keep_running = true;
    do {

        while (0 != wl_display_prepare_read(wlclient_ptr->attributes.wl_display_ptr)) {
            if (0 > wl_display_dispatch_pending(wlclient_ptr->attributes.wl_display_ptr)) {
                bs_log(BS_ERROR | BS_ERRNO,
                       "Failed wl_display_dispatch_pending(%p)",
                       wlclient_ptr->attributes.wl_display_ptr);
                break;   // Error (?)
            }
        }

        if (0 > wl_display_flush(wlclient_ptr->attributes.wl_display_ptr)) {
            if (EAGAIN != errno) {
                bs_log(BS_ERROR | BS_ERRNO,
                       "Failed wl_display_flush(%p)", wlclient_ptr->attributes.wl_display_ptr);
                wl_display_cancel_read(wlclient_ptr->attributes.wl_display_ptr);
                break;  // Error!
            }
        }

        struct pollfd pollfds[2];
        pollfds[0].fd = wl_display_get_fd(wlclient_ptr->attributes.wl_display_ptr);
        pollfds[0].events = POLLIN;
        pollfds[0].revents = 0;

        pollfds[1].fd = wlclient_ptr->signal_fd;
        pollfds[1].events = POLLIN;
        pollfds[1].revents = 0;

        int rv = poll(&pollfds[0], 2, 100);
        if (0 > rv && EINTR != errno) {
            bs_log(BS_ERROR | BS_ERRNO, "Failed poll(%p, 1, 100)", &pollfds);
            wl_display_cancel_read(wlclient_ptr->attributes.wl_display_ptr);
            break;  // Error!
        }

        if (pollfds[0].revents & POLLIN) {
            if (0 > wl_display_read_events(wlclient_ptr->attributes.wl_display_ptr)) {
                bs_log(BS_ERROR | BS_ERRNO, "Failed wl_display_read_events(%p)",
                       wlclient_ptr->attributes.wl_display_ptr);
                break;  // Error!
            }
        } else {
            wl_display_cancel_read(wlclient_ptr->attributes.wl_display_ptr);
        }

        if (pollfds[1].revents & POLLIN) {
            struct signalfd_siginfo siginfo;
            ssize_t rd = read(wlclient_ptr->signal_fd, &siginfo, sizeof(siginfo));
            if (0 > rd) {
                bs_log(BS_ERROR, "Failed read(%d, %p, %zu)",
                       wlclient_ptr->signal_fd, &siginfo, sizeof(siginfo));
                break;
            } else if ((size_t)rd != sizeof(siginfo)) {
                bs_log(BS_ERROR, "Bytes read from signal_fd %zu != %zd",
                       sizeof(siginfo), rd);
                break;
            }
            bs_log(BS_ERROR, "Signal caught: %d", siginfo.ssi_signo);
            wlclient_ptr->keep_running = false;
        }

        if (0 > wl_display_dispatch_pending(wlclient_ptr->attributes.wl_display_ptr)) {
            bs_log(BS_ERROR | BS_ERRNO,
                   "Failed wl_display_dispatch_queue_pending(%p)",
                   wlclient_ptr->attributes.wl_display_ptr);

            int err = wl_display_get_error(wlclient_ptr->attributes.wl_display_ptr);
            if (0 != err) {
                bs_log(BS_ERROR, "Display error %d", err);
            }
            uint32_t id;
            const struct wl_interface *wl_interface_ptr;
            uint32_t perr = wl_display_get_protocol_error(
                wlclient_ptr->attributes.wl_display_ptr, &wl_interface_ptr, &id);
            if (0 != perr) {
                bs_log(BS_ERROR,
                       "Protocol error %"PRIu32", interface %s id %"PRIu32,
                       perr, wl_interface_ptr->name, id);
            }
            break;  // Error!
        }

        // Flush the timer queue.
        uint64_t current_usec = bs_usec();
        bs_dllist_node_t *dlnode_ptr;
        while (NULL != (dlnode_ptr = wlclient_ptr->timers.head_ptr) &&
               ((wlmcl_client_timer_t*)dlnode_ptr)->target_usec <= current_usec) {
            bs_dllist_pop_front(&wlclient_ptr->timers);

            wlmcl_client_timer_t *timer_ptr = (wlmcl_client_timer_t*)dlnode_ptr;
            timer_ptr->callback(wlclient_ptr, timer_ptr->callback_ud_ptr);
            wlmcl_client_timer_destroy(timer_ptr);
        }

    } while (wlclient_ptr->keep_running);
}

/* ------------------------------------------------------------------------- */
void wlmcl_client_request_terminate(wlmcl_client_t *wlclient_ptr)
{
    wlclient_ptr->keep_running = false;
}

/* ------------------------------------------------------------------------- */
bs_dllist_t *wlmcl_client_outputs(wlmcl_client_t *wlmcl_client_ptr)
{
    return wlmcl_outputs(wlmcl_client_ptr->output_interface_ptr);
}

/* ------------------------------------------------------------------------- */
bool wlmcl_client_register_timer(
    wlmcl_client_t *wlclient_ptr,
    uint64_t target_usec,
    wlmcl_client_callback_t callback,
    void *callback_ud_ptr)
{
    wlmcl_client_timer_t *timer_ptr = wlmcl_client_timer_create(
        wlclient_ptr, target_usec, callback, callback_ud_ptr);
    return (timer_ptr != NULL);
}

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/**
 * Redirects a wayland log call into s_log.
 *
 * @param fmt_ptr
 * @param args
 */
void wl_to_bs_log(
    const char *fmt_ptr,
    va_list args)
{
    bs_log_vwrite(BS_ERROR, __FILE__, __LINE__, fmt_ptr, args);
}

/* ------------------------------------------------------------------------- */
/** Destroys a registered client interface. For `bs_dllist_for_each`. */
void _wlmcl_client_register_node_destroy(
    bs_dllist_node_t *dlnode_ptr,
    __UNUSED__ void *ud_ptr)
{
    struct wlmcl_client_interface *interface_ptr = BS_CONTAINER_OF(
        dlnode_ptr, struct wlmcl_client_interface, dlnode);
    free(interface_ptr);
}

/* ------------------------------------------------------------------------- */
/**
 * Handles the announcement of a global object.
 *
 * Called by `struct wl_registry_listener` `global` callback, invoked to notify
 * clients of global objects.
 *
 * @param data_ptr            Points to a @ref wlmcl_client_t.
 * @param wl_registry_ptr     The `struct wl_registry` this is invoked for.
 * @param name                Numeric name of the global object.
 * @param interface_name_ptr  Name of the interface implemented by the object.
 * @param version             Interface version.
 */
void handle_global_announce(
    void *data_ptr,
    struct wl_registry *wl_registry_ptr,
    uint32_t name,
    const char *interface_name_ptr,
    uint32_t version)
{
    for (const object_t *object_ptr = &objects[0];
         NULL != object_ptr->wl_interface_ptr;
         ++object_ptr) {
        // Proceed, if the interface name doesn't match.
        if (0 != strcmp(interface_name_ptr,
                        object_ptr->wl_interface_ptr->name)) {
            continue;
        }

        void *bound_ptr = wl_registry_bind(
            wl_registry_ptr, name,
            object_ptr->wl_interface_ptr,
            object_ptr->desired_version);
        if (NULL == bound_ptr) {
            bs_log(BS_ERROR,
                   "Failed wl_registry_bind(%p, %"PRIu32", %p, %"PRIu32") "
                   "for interface %s, version %"PRIu32".",
                   wl_registry_ptr, name,
                   object_ptr->wl_interface_ptr,
                   object_ptr->desired_version,
                   interface_name_ptr, version);
            continue;
        }

        ((void**)((uint8_t*)data_ptr + object_ptr->bound_ptr_offset))[0] =
            bound_ptr;
        bs_log(BS_INFO, "Bound interface %s to %p",
               interface_name_ptr, bound_ptr);

        if (NULL != object_ptr->setup) object_ptr->setup(
            data_ptr, bound_ptr, name);
        return;
    }

    wlmcl_client_t *client_ptr = BS_CONTAINER_OF(
        data_ptr, wlmcl_client_t, attributes);
    for (bs_dllist_node_t *n = client_ptr->registered_interfaces.head_ptr;
         NULL != n;
         n = bs_dllist_node_iterator_forward(n)) {
        struct wlmcl_client_interface *interface_ptr = BS_CONTAINER_OF(
            n, struct wlmcl_client_interface, dlnode);
        if (0 != strcmp(interface_name_ptr,
                        interface_ptr->wl_interface_ptr->name)) continue;

        void *bound_interface_ptr = wl_registry_bind(
            wl_registry_ptr,
            name,
            interface_ptr->wl_interface_ptr,
            interface_ptr->desired_version);
        if (NULL == bound_interface_ptr) {
            bs_log(BS_ERROR,
                   "Failed wl_registry_bind(%p, %"PRIu32", %p, %"PRIu32") "
                   "for interface %s, version %"PRIu32".",
                   wl_registry_ptr,
                   name,
                   interface_ptr->wl_interface_ptr,
                   interface_ptr->desired_version,
                   interface_name_ptr,
                   version);
            continue;
        }
        interface_ptr->bindings++;

        bs_log(BS_INFO, "Bound interface %s to %p",
               interface_name_ptr, bound_interface_ptr);
        interface_ptr->setup(
            interface_ptr->userdata_ptr,
            bound_interface_ptr,
            name);
        return;
    }
}

/* ------------------------------------------------------------------------- */
/**
 * Handles the removal of a wayland global object.
 *
 * Called by `struct wl_registry_listener` `global_remove`, invoked to notify
 * clients of removed global objects.
 *
 * @param data_ptr            Points to a @ref wlmcl_client_t.
 * @param wl_registry_ptr     The `struct wl_registry` this is invoked for.
 * @param name                Numeric name of the global object.
 */
void handle_global_remove(
    void *data_ptr,
    struct wl_registry *wl_registry_ptr,
    uint32_t name)
{
    // TODO(kaeser@gubbe.ch): Add implementation.
    bs_log(BS_INFO, "handle_global_remove(%p, %p, %"PRIu32").",
           data_ptr, wl_registry_ptr, name);

    // This should be a more targeted removal.
    wlmcl_client_t *client_ptr = data_ptr;
    wlmcl_output_teardown(client_ptr->output_interface_ptr, name);
}

/* ------------------------------------------------------------------------- */
/**
 * Creates a timer and registers it with the client.
 *
 * @param client_ptr
 * @param target_usec
 * @param callback
 * @param callback_ud_ptr
 *
 * @return A pointer to the created timer, or NULL on error. The pointer must
 *     be destroyed by @ref wlmcl_client_timer_destroy.
 */
wlmcl_client_timer_t *wlmcl_client_timer_create(
    wlmcl_client_t *client_ptr,
    uint64_t target_usec,
    wlmcl_client_callback_t callback,
    void *callback_ud_ptr)
{
    wlmcl_client_timer_t *timer_ptr = logged_calloc(1, sizeof(wlmcl_client_timer_t));
    if (NULL == timer_ptr) return NULL;

    timer_ptr->target_usec = target_usec;
    timer_ptr->callback = callback;
    timer_ptr->callback_ud_ptr = callback_ud_ptr;

    // TODO(kaeser@gubbe.ch): This should be a HEAP.
    bs_dllist_node_t *dlnode_ptr = client_ptr->timers.head_ptr;
    for (; dlnode_ptr != NULL; dlnode_ptr = dlnode_ptr->next_ptr) {
        wlmcl_client_timer_t *ref_timer_ptr = (wlmcl_client_timer_t *)dlnode_ptr;
        if (timer_ptr->target_usec > ref_timer_ptr->target_usec) continue;
        bs_dllist_insert_node_before(
            &client_ptr->timers, dlnode_ptr, &timer_ptr->dlnode);
        break;
    }
    if (NULL == dlnode_ptr) {
        bs_dllist_push_back(&client_ptr->timers, &timer_ptr->dlnode);
    }

    return timer_ptr;
}

/* ------------------------------------------------------------------------- */
/**
 * Destroys the timer. Note: The timer will NOT be unregistered first.
 *
 * @param timer_ptr
 */
void wlmcl_client_timer_destroy(wlmcl_client_timer_t *timer_ptr)
{
    free(timer_ptr);
}

/* ------------------------------------------------------------------------- */
/** Set up the seat: Registers the client's seat listeners. */
void wlmcl_client_seat_setup(
    wlmcl_client_t *client_ptr,
    __UNUSED__ void *bound_interface_ptr,
    __UNUSED__ uint32_t name)
{
    wl_seat_add_listener(
        client_ptr->attributes.wl_seat_ptr,
        &wlmcl_client_seat_listener,
        client_ptr);
}

/* ------------------------------------------------------------------------- */
/**
 * Handles the seat's capability updates.
 *
 * Un-/Registers listeners for the pointer, if the capability is available.
 *
 * @param data_ptr
 * @param wl_seat_ptr
 * @param capabilities
 */
void wlmcl_client_seat_handle_capabilities(
    void *data_ptr,
    struct wl_seat *wl_seat_ptr,
    uint32_t capabilities)
{
    wlmcl_client_t *client_ptr = data_ptr;

    bool supports_pointer = capabilities & WL_SEAT_CAPABILITY_POINTER;
    if (supports_pointer && NULL == client_ptr->attributes.wl_pointer_ptr) {
        client_ptr->attributes.wl_pointer_ptr =
            wl_seat_get_pointer(wl_seat_ptr);
        wl_pointer_add_listener(
            client_ptr->attributes.wl_pointer_ptr,
            &wlmcl_client_pointer_listener,
            client_ptr);
    } else if (!supports_pointer &&
               NULL != client_ptr->attributes.wl_pointer_ptr) {
        wl_pointer_release(client_ptr->attributes.wl_pointer_ptr);
        client_ptr->attributes.wl_pointer_ptr = NULL;
    }

    bool supports_keyboard = capabilities & WL_SEAT_CAPABILITY_KEYBOARD;
    if (supports_keyboard && NULL == client_ptr->wl_keyboard_ptr) {
        client_ptr->wl_keyboard_ptr = wl_seat_get_keyboard(wl_seat_ptr);
        wl_keyboard_add_listener(
            client_ptr->wl_keyboard_ptr,
            &wlmcl_client_keyboard_listener,
            client_ptr);
    } else if (!supports_keyboard && NULL != client_ptr->wl_pointer_ptr) {
        wl_keyboard_release(client_ptr->wl_keyboard_ptr);
        client_ptr->wl_keyboard_ptr = NULL;
    }
}

/* ------------------------------------------------------------------------- */
/** Handles the unique identifier callback. */
void wlmcl_client_seat_handle_name(
    void *data_ptr,
    struct wl_seat *wl_seat_ptr,
    const char *name_ptr)
{
    bs_log(BS_DEBUG, "Client %p bound to seat %p: %s",
           data_ptr, wl_seat_ptr, name_ptr);
}

/* ------------------------------------------------------------------------- */
/** Called when the client obtains pointer focus. */
void wlmcl_client_pointer_handle_enter(
    void *data_ptr,
    struct wl_pointer *wl_pointer,
    uint32_t serial,
    struct wl_surface *surface,
    wl_fixed_t surface_x,
    wl_fixed_t surface_y)
{
    wlmcl_client_t *client_ptr = data_ptr;
    client_ptr->pointer_wl_surface_ptr = surface;
    client_ptr->pointer_x = wl_fixed_to_double(surface_x);
    client_ptr->pointer_y = wl_fixed_to_double(surface_y);

    if (NULL == client_ptr->attributes.cursor_shape_manager_ptr) return;

    struct wp_cursor_shape_device_v1 *shape_device_ptr =
        wp_cursor_shape_manager_v1_get_pointer(
            client_ptr->attributes.cursor_shape_manager_ptr,
            wl_pointer);
    if (NULL != shape_device_ptr) {
        wp_cursor_shape_device_v1_set_shape(
            shape_device_ptr,
            serial,
            WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
        wp_cursor_shape_device_v1_destroy(shape_device_ptr);
    }
}

/* ------------------------------------------------------------------------- */
/** Called when the client looses pointer focus. */
void wlmcl_client_pointer_handle_leave(
    void *data,
    __UNUSED__ struct wl_pointer *wl_pointer,
    __UNUSED__ uint32_t serial,
    __UNUSED__ struct wl_surface *surface)
{
    wlmcl_client_t *client_ptr = data;
    client_ptr->pointer_wl_surface_ptr = NULL;
}

/* ------------------------------------------------------------------------- */
/** Called upon pointer motion. */
void wlmcl_client_pointer_handle_motion(
    void *data,
    __UNUSED__ struct wl_pointer *wl_pointer,
    __UNUSED__ uint32_t time,
    wl_fixed_t surface_x,
    wl_fixed_t surface_y)
{
    wlmcl_client_t *client_ptr = data;
    client_ptr->pointer_x = wl_fixed_to_double(surface_x);
    client_ptr->pointer_y = wl_fixed_to_double(surface_y);
}

/* ------------------------------------------------------------------------- */
/** Called upon pointer button events. */
void wlmcl_client_pointer_handle_button(
    void *data,
    __UNUSED__ struct wl_pointer *wl_pointer,
    __UNUSED__ uint32_t serial,
    __UNUSED__ uint32_t time,
    uint32_t button,
    uint32_t state)
{
    wlmcl_client_t *client_ptr = data;
    if (NULL == client_ptr->pointer_wl_surface_ptr) return;

    struct wlmcl_client_pointer_button_event event = {
        .wl_surface_ptr = client_ptr->pointer_wl_surface_ptr,
        .x = client_ptr->pointer_x,
        .y = client_ptr->pointer_y,
        .button = button,
        .pressed = (WL_POINTER_BUTTON_STATE_PRESSED == state),
    };
    wl_signal_emit(&client_ptr->events.pointer_button, &event);
}

/* ------------------------------------------------------------------------- */
/** Called upon axis events. */
void wlmcl_client_pointer_handle_axis(
    __UNUSED__ void *data,
    __UNUSED__ struct wl_pointer *wl_pointer,
    __UNUSED__ uint32_t time,
    __UNUSED__ uint32_t axis,
    __UNUSED__ wl_fixed_t value)
{
    /* Currently nothing done. */
}

/* ------------------------------------------------------------------------- */
/** Called upon frame events. */
void wlmcl_client_pointer_handle_frame(
    __UNUSED__ void *data,
    __UNUSED__ struct wl_pointer *wl_pointer)
{
    /* Currently nothing done. */
}

/* ------------------------------------------------------------------------- */
/** Called upon axis source events. */
void wlmcl_client_pointer_handle_axis_source(
    __UNUSED__ void *data,
    __UNUSED__ struct wl_pointer *wl_pointer,
    __UNUSED__ uint32_t axis_source)
{
    /* Currently nothing done. */
}

/* ------------------------------------------------------------------------- */
/** Axis stop events. */
void wlmcl_client_pointer_handle_axis_stop(
    __UNUSED__ void *data,
    __UNUSED__ struct wl_pointer *wl_pointer,
    __UNUSED__ uint32_t time,
    __UNUSED__ uint32_t axis)
{
    /* Currently nothing done. */
}

/* ------------------------------------------------------------------------- */
/** Called upon axis click events. */
void wlmcl_client_pointer_handle_axis_discrete(
    __UNUSED__ void *data,
    __UNUSED__ struct wl_pointer *wl_pointer,
    __UNUSED__ uint32_t axis,
    __UNUSED__ int32_t discrete)
{
    /* Currently nothing done. */
}

/* ------------------------------------------------------------------------- */
/** Called when compositor provides a keymap to memory-map. */
void _wlmcl_client_keyboard_handle_keymap(
    void *data_ptr,
    struct wl_keyboard *wl_keyboard_ptr,
    uint32_t format,
    int32_t fd,
    uint32_t size)
{
    // Guard clause: We only understand XKB V1 maps.
    if (WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 != format) {
        bs_log(BS_ERROR, "Unsupported keymap: %"PRIu32". Ignoring.", format);
        return;
    }

    wlmcl_client_t *client_ptr = BS_ASSERT_NOTNULL(data_ptr);
    void *desc_ptr = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (MAP_FAILED == desc_ptr) {
        bs_log(BS_ERROR | BS_ERRNO,
               "Failed mmap(NULL, %"PRIu32", PROT_READ, MAP_PRIVATE, %d, 0)",
               size, fd);
        close(fd);
        return;
    }

    struct xkb_keymap *new_xkb_keymap_ptr = xkb_keymap_new_from_string(
        client_ptr->xkb_context_ptr,
        desc_ptr,
        XKB_KEYMAP_FORMAT_TEXT_V1,
        XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(desc_ptr, size);
    close(fd);
    if (NULL == new_xkb_keymap_ptr) {
        bs_log(BS_ERROR, "Failed xkb_keymap_new_from_string(%p, %p, "
               "XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS)",
               client_ptr->xkb_context_ptr, desc_ptr);
        return;
    }

    if (NULL != client_ptr->xkb_keymap_ptr) {
        xkb_keymap_unref(client_ptr->xkb_keymap_ptr);
    }
    client_ptr->xkb_keymap_ptr = new_xkb_keymap_ptr;

    if (NULL != client_ptr->xkb_state_ptr) {
        xkb_state_unref(client_ptr->xkb_state_ptr);
    }
    client_ptr->xkb_state_ptr = xkb_state_new(client_ptr->xkb_keymap_ptr);
    if (NULL == client_ptr->xkb_state_ptr) {
        bs_log(BS_ERROR, "Failed xkb_state_new(%p)",
               client_ptr->xkb_keymap_ptr);
        return;
    }

    bs_log(BS_DEBUG, "Keyboard %p with keymap \"%s\"",
           wl_keyboard_ptr,
           xkb_keymap_layout_get_name(client_ptr->xkb_keymap_ptr, 0));

    wl_signal_emit(&client_ptr->events.keymap, client_ptr->xkb_keymap_ptr);
}

/* ------------------------------------------------------------------------- */
/** Called when the given surface gained keyboard focus. */
void _wlmcl_client_keyboard_handle_enter(
    __UNUSED__ void *data_ptr,
    __UNUSED__ struct wl_keyboard *wl_keyboard_ptr,
    __UNUSED__ uint32_t serial,
    __UNUSED__ struct wl_surface *wl_surface_ptr,
    __UNUSED__ struct wl_array *keys)
{
    // Currently unused.
}

/* ------------------------------------------------------------------------- */
/** Called when the given surface lost keyboard focus. */
void _wlmcl_client_keyboard_handle_leave(
    __UNUSED__ void *data_ptr,
    __UNUSED__ struct wl_keyboard *wl_keyboard_ptr,
    __UNUSED__ uint32_t serial,
    __UNUSED__ struct wl_surface *wl_surface_ptr)
{
    // Currently unused.
}

/* ------------------------------------------------------------------------- */
/** Called when a key was pressed or released. */
void _wlmcl_client_keyboard_handle_key(
    void *data_ptr,
    __UNUSED__ struct wl_keyboard *wl_keyboard_ptr,
    __UNUSED__ uint32_t serial,
    __UNUSED__ uint32_t time,
    uint32_t key,
    uint32_t state)
{
    wlmcl_client_t *client_ptr = data_ptr;

    const xkb_keysym_t *key_syms;
    int key_syms_count = xkb_state_key_get_syms(
        client_ptr->xkb_state_ptr, key + 8, &key_syms);
    for (int i = 0; i < key_syms_count; ++i) {
        struct wlmcl_client_key_event event = {
            .keysym = key_syms[i],
            .pressed = state == WL_KEYBOARD_KEY_STATE_PRESSED
        };
        wl_signal_emit(&client_ptr->events.key, &event);
    }

    static const enum xkb_key_direction translate_state[2] = {
        [WL_KEYBOARD_KEY_STATE_RELEASED] = XKB_KEY_UP,
        [WL_KEYBOARD_KEY_STATE_PRESSED] = XKB_KEY_DOWN,
    };
    BS_ASSERT(state < sizeof(translate_state)/sizeof(enum xkb_key_direction));
    xkb_state_update_key(client_ptr->xkb_state_ptr, key + 8, state);
}

/* ------------------------------------------------------------------------- */
/** Called when the modifier or group state has changed. */
void _wlmcl_client_keyboard_handle_modifiers(
    void *data_ptr,
    __UNUSED__ struct wl_keyboard *wl_keyboard_ptr,
    __UNUSED__ uint32_t serial,
    uint32_t mods_depressed,
    uint32_t mods_latched,
    uint32_t mods_locked,
    uint32_t group)
{
    wlmcl_client_t *client_ptr = data_ptr;
    xkb_state_update_mask(
        client_ptr->xkb_state_ptr,
        mods_depressed,
        mods_latched,
        mods_locked,
        0,  // depressesd_layout.
        0,  // latched_layout.
        group);
}

/* ------------------------------------------------------------------------- */
/** Called to configure repeat and delay settings. Raises signal. */
void _wlmcl_client_keyboard_handle_repeat_info(
    void *data_ptr,
    __UNUSED__ struct wl_keyboard *wl_keyboard_ptr,
    int32_t rate,
    int32_t delay)
{
    wlmcl_client_t *client_ptr = BS_ASSERT_NOTNULL(data_ptr);

    client_ptr->keyboard_repeat_rate = rate;
    client_ptr->keyboard_repeat_delay = delay;
    client_ptr->keyboard_repeat_set = true;
    wl_signal_emit(&client_ptr->events.keyboard_repeat_info, NULL);
}

/* == End of wlclient.c ==================================================== */
