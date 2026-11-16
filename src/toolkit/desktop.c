/* ========================================================================= */
/**
 * @file desktop.c
 *
 * @copyright
 * Copyright (c) 2026 Philipp Kaeser (kaeser@gubbe.ch)
 * Copyright 2024 Google LLC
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

#include "desktop.h"

#include <libbase/libbase.h>
#include <stdlib.h>
#include <xkbcommon/xkbcommon.h>
#define WLR_USE_UNSTABLE
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/edges.h>
#undef WLR_USE_UNSTABLE

#include "container.h"
#include "input.h"
#include "panel.h"
#include "rectangle.h"
#include "test.h"  // IWYU pragma: keep
#include "tile.h"
#include "util.h"
#include "window.h"
#include "workspace.h"

struct wl_list;
struct wlr_keyboard_key_event;

/* == Declarations ========================================================= */

/** State of the desktop element. */
struct _wlmtk_desktop_t {
    /** The desktop's container: Holds workspaces, layers and the curtain. */
    wlmtk_container_t         container;
    /** Overwritten virtual method table before extending ig. */
    wlmtk_element_vmt_t       orig_super_element_vmt;
    /** Extents to be used by desktop. */
    struct wlr_box            extents;

    /** Holds workspaces and layers. Visible iff not locked. */
    wlmtk_container_t         unlock_container;
    /** Holds the curtain and lock elements. Visible iff locked. */
    wlmtk_container_t         lock_container;

    /** Events availabe of the desktop. */
    wlmtk_desktop_events_t    events;
    /** Desktop's style. */
    struct wlmtk_desktop_style style;

    /** Whether the desktop is currently locked. */
    bool                      locked;
    /**
     * The lock's element. Shown on top of
     * @ref wlmtk_desktop_t::curtain_rectangle_ptr.
     */
    wlmtk_element_t           *lock_element_ptr;

    /** Curtain element: Permit dimming or hiding everything. */
    wlmtk_rectangle_t         *curtain_rectangle_ptr;
    /** Background element: Behind @ref WLMTK_DESKTOP_LAYER_BACKGROUND. */
    wlmtk_rectangle_t         *background_rectangle_ptr;

    /** List of workspaces attached to desktop. @see wlmtk_workspace_t::dlnode. */
    bs_dllist_t               workspaces;
    /** Currently-active workspace. */
    wlmtk_workspace_t         *current_workspace_ptr;
    /** The window containers of all workspaces. */
    wlmtk_container_t         workspace_window_container;
    /** Holds the fullscreen elements of each workspace. */
    wlmtk_container_t         workspace_fullscreen_container;

    /** Listener for wlr_output_layout::events.destroy. */
    struct wl_listener        output_layout_destroy_listener;
    /** Listener for wlr_output_layout::events.change. */
    struct wl_listener        output_layout_change_listener;

    /** The wlr layers available in this desktop. */
    wlmtk_layer_t            *layer_ptrs[WLMTK_DESKTOP_LAYER_OVERLAY + 1];

    // Elements below not owned by wlmtk_desktop_t.
    /** wlroots output layout. */
    struct wlr_output_layout  *wlr_output_layout_ptr;
};

static void _wlmtk_desktop_element_layout(wlmtk_element_t *element_ptr);
static bool _wlmtk_desktop_layout_output(
    struct wl_list *link_ptr,
    void *ud_ptr);

static void _wlmtk_desktop_switch_to_workspace(
    wlmtk_desktop_t *desktop_ptr,
    wlmtk_workspace_t *workspace_ptr);
static void _wlmtk_desktop_enumerate_workspaces(
    bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr);
static void _wlmtk_desktop_destroy_workspace(
    bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr);

static bool _wlmtk_desktop_element_keyboard_event(
    wlmtk_element_t *element_ptr,
    struct wlr_keyboard_key_event *wlr_keyboard_key_event_ptr);
static bool _wlmtk_desktop_element_keyboard_sym(
    wlmtk_element_t *element_ptr,
    xkb_keysym_t keysym,
    enum xkb_key_direction direction,
    uint32_t modifiers);

static void _wlmtk_desktop_handle_output_layout_destroy(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmtk_desktop_handle_output_layout_change(
    struct wl_listener *listener_ptr,
    void *data_ptr);

static bool _wlmtk_desktop_window_set_style(
    bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr);
static bool _wlmtk_desktop_workspace_set_style(
    bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr);

/** Virtual method table for the container's super class: Element. */
static const wlmtk_element_vmt_t _wlmtk_desktop_element_vmt = {
    .layout = _wlmtk_desktop_element_layout,
    .keyboard_event = _wlmtk_desktop_element_keyboard_event,
    .keyboard_sym = _wlmtk_desktop_element_keyboard_sym,
};

/** Arg for iterators that are setting the style. */
struct _wlmtk_desktop_set_style_arg {
    /** Reference to the window's style. */
    wlmtk_window_style_ref_t  *window_style_ref_ptr;
    /** Reference to the menu's style. */
    wlmtk_menu_style_ref_t    *menu_style_ref_ptr;
};

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
wlmtk_desktop_t *wlmtk_desktop_create(
    struct wlr_scene *wlr_scene_ptr,
    const struct wlmtk_desktop_style *style_ptr,
    struct wlr_output_layout *wlr_output_layout_ptr)
{
    wlmtk_desktop_t *desktop_ptr = logged_calloc(1, sizeof(wlmtk_desktop_t));
    if (NULL == desktop_ptr) return NULL;
    desktop_ptr->style = *style_ptr;
    desktop_ptr->wlr_output_layout_ptr = wlr_output_layout_ptr;

    if (NULL != wlr_scene_ptr) {
        if (!wlmtk_container_init_attached(
                &desktop_ptr->container,
                &wlr_scene_ptr->tree)) {
            wlmtk_desktop_destroy(desktop_ptr);
            return NULL;
        }
    } else {
        if (!wlmtk_container_init(&desktop_ptr->container)) {
            wlmtk_desktop_destroy(desktop_ptr);
            return NULL;
        }
    }
    wlmtk_element_set_visible(&desktop_ptr->container.super_element, true);
    desktop_ptr->orig_super_element_vmt = wlmtk_element_extend(
        &desktop_ptr->container.super_element,
        &_wlmtk_desktop_element_vmt);

    if (!wlmtk_container_init(&desktop_ptr->unlock_container) ||
        !wlmtk_container_init(&desktop_ptr->lock_container)) {
        wlmtk_desktop_destroy(desktop_ptr);
        return NULL;
    }
    wlmtk_element_set_visible(
        &desktop_ptr->unlock_container.super_element, true);
    wlmtk_container_add_element(
        &desktop_ptr->container,
        &desktop_ptr->unlock_container.super_element);
    wlmtk_container_add_element(
        &desktop_ptr->container,
        &desktop_ptr->lock_container.super_element);
    wlmtk_element_set_visible(
        &desktop_ptr->lock_container.super_element, false);

    for (int i = 0; i <= WLMTK_DESKTOP_LAYER_OVERLAY; ++i) {
        wlmtk_layer_t *layer_ptr = wlmtk_layer_create(wlr_output_layout_ptr);
        if (NULL == layer_ptr) {
            wlmtk_desktop_destroy(desktop_ptr);
            return NULL;
        }
        wlmtk_element_set_visible(wlmtk_layer_element(layer_ptr), true);
        wlmtk_container_add_element(
            &desktop_ptr->unlock_container,
            wlmtk_layer_element(layer_ptr));
        desktop_ptr->layer_ptrs[i] = layer_ptr;
    }

    if (!wlmtk_container_init(&desktop_ptr->workspace_window_container)) {
        wlmtk_desktop_destroy(desktop_ptr);
        return NULL;
    }
    wlmtk_element_set_visible(
        &desktop_ptr->workspace_window_container.super_element,
        true);
    wlmtk_layer_t *bottom_layer_ptr = wlmtk_desktop_get_layer(
        desktop_ptr, WLMTK_DESKTOP_LAYER_BOTTOM);
    wlmtk_container_add_element_atop(
        &desktop_ptr->unlock_container,
        wlmtk_layer_element(bottom_layer_ptr),
        &desktop_ptr->workspace_window_container.super_element);

    if (!wlmtk_container_init(&desktop_ptr->workspace_fullscreen_container)) {
        wlmtk_desktop_destroy(desktop_ptr);
        return NULL;
    }
    wlmtk_element_set_visible(
        &desktop_ptr->workspace_fullscreen_container.super_element,
        true);
    wlmtk_layer_t *top_layer_ptr = wlmtk_desktop_get_layer(
        desktop_ptr, WLMTK_DESKTOP_LAYER_TOP);
    wlmtk_container_add_element_atop(
        &desktop_ptr->unlock_container,
        wlmtk_layer_element(top_layer_ptr),
        &desktop_ptr->workspace_fullscreen_container.super_element);

    desktop_ptr->background_rectangle_ptr = wlmtk_rectangle_create(
        desktop_ptr->extents.width,
        desktop_ptr->extents.height,
        desktop_ptr->style.background_color);
    if (NULL == desktop_ptr->background_rectangle_ptr) {
        wlmtk_desktop_destroy(desktop_ptr);
        return NULL;
    }
    wlmtk_element_set_visible(
        wlmtk_rectangle_element(desktop_ptr->background_rectangle_ptr),
        true);
    wlmtk_container_add_element_atop(
        &desktop_ptr->unlock_container,
        NULL,
        wlmtk_rectangle_element(desktop_ptr->background_rectangle_ptr));

    desktop_ptr->curtain_rectangle_ptr = wlmtk_rectangle_create(
        desktop_ptr->extents.width, desktop_ptr->extents.height, 0xff000020);
    if (NULL == desktop_ptr->curtain_rectangle_ptr) {
        wlmtk_desktop_destroy(desktop_ptr);
        return NULL;
    }
    wlmtk_container_add_element(
        &desktop_ptr->lock_container,
        wlmtk_rectangle_element(desktop_ptr->curtain_rectangle_ptr));

    wlmtk_util_connect_listener_signal(
        &wlr_output_layout_ptr->events.destroy,
        &desktop_ptr->output_layout_destroy_listener,
        _wlmtk_desktop_handle_output_layout_destroy);
    wlmtk_util_connect_listener_signal(
        &wlr_output_layout_ptr->events.change,
        &desktop_ptr->output_layout_change_listener,
        _wlmtk_desktop_handle_output_layout_change);
    _wlmtk_desktop_handle_output_layout_change(
        &desktop_ptr->output_layout_change_listener,
        wlr_output_layout_ptr);

    wl_signal_init(&desktop_ptr->events.workspace_changed);
    wl_signal_init(&desktop_ptr->events.unlock_event);
    wl_signal_init(&desktop_ptr->events.window_mapped);
    wl_signal_init(&desktop_ptr->events.window_unmapped);
    return desktop_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmtk_desktop_destroy(wlmtk_desktop_t *desktop_ptr)
{
    if (NULL != desktop_ptr->lock_element_ptr) {
        wlmtk_desktop_lock_unreference(
            desktop_ptr, desktop_ptr->lock_element_ptr);
    }

    _wlmtk_desktop_handle_output_layout_destroy(
        &desktop_ptr->output_layout_destroy_listener, NULL);

    bs_dllist_for_each(
        &desktop_ptr->workspaces,
        _wlmtk_desktop_destroy_workspace,
        desktop_ptr);
    if (desktop_ptr->workspace_window_container.super_element.parent_container_ptr) {
        wlmtk_container_remove_element(
            &desktop_ptr->unlock_container,
            &desktop_ptr->workspace_window_container.super_element);
    }
    wlmtk_container_fini(&desktop_ptr->workspace_window_container);
    if (desktop_ptr->workspace_fullscreen_container.super_element.parent_container_ptr) {
        wlmtk_container_remove_element(
            &desktop_ptr->unlock_container,
            &desktop_ptr->workspace_fullscreen_container.super_element);
    }
    wlmtk_container_fini(&desktop_ptr->workspace_fullscreen_container);

    for (int i = 0; i <= WLMTK_DESKTOP_LAYER_OVERLAY; ++i) {
        if (NULL == desktop_ptr->layer_ptrs[i]) continue;
        wlmtk_container_remove_element(
            &desktop_ptr->unlock_container,
            wlmtk_layer_element(desktop_ptr->layer_ptrs[i]));
        wlmtk_layer_destroy(desktop_ptr->layer_ptrs[i]);
        desktop_ptr->layer_ptrs[i] = NULL;
    }

    if (NULL != desktop_ptr->background_rectangle_ptr) {
        wlmtk_container_remove_element(
            &desktop_ptr->unlock_container,
            wlmtk_rectangle_element(desktop_ptr->background_rectangle_ptr));

        wlmtk_rectangle_destroy(desktop_ptr->background_rectangle_ptr);
        desktop_ptr->background_rectangle_ptr = NULL;
    }

    if (NULL != desktop_ptr->curtain_rectangle_ptr) {
        wlmtk_container_remove_element(
            &desktop_ptr->lock_container,
            wlmtk_rectangle_element(desktop_ptr->curtain_rectangle_ptr));

        wlmtk_rectangle_destroy(desktop_ptr->curtain_rectangle_ptr);
        desktop_ptr->curtain_rectangle_ptr = NULL;
    }

    if (desktop_ptr->lock_container.super_element.parent_container_ptr) {
        wlmtk_container_remove_element(
            &desktop_ptr->container,
            &desktop_ptr->lock_container.super_element);
    }
    wlmtk_container_fini(&desktop_ptr->lock_container);
    if (desktop_ptr->unlock_container.super_element.parent_container_ptr) {
        wlmtk_container_remove_element(
            &desktop_ptr->container,
            &desktop_ptr->unlock_container.super_element);
    }
    wlmtk_container_fini(&desktop_ptr->unlock_container);

    wlmtk_container_fini(&desktop_ptr->container);

    free(desktop_ptr);
}

/* ------------------------------------------------------------------------- */
wlmtk_desktop_events_t *wlmtk_desktop_events(wlmtk_desktop_t *desktop_ptr)
{
    return &desktop_ptr->events;
}

/* ------------------------------------------------------------------------- */
void wlmtk_desktop_add_workspace(
    wlmtk_desktop_t *desktop_ptr,
    wlmtk_workspace_t *workspace_ptr)
{
    BS_ASSERT(NULL == wlmtk_workspace_get_desktop(workspace_ptr));

    bs_dllist_push_back(
        &desktop_ptr->workspaces,
        wlmtk_dlnode_from_workspace(workspace_ptr));
    wlmtk_container_add_element(
        &desktop_ptr->workspace_window_container,
        wlmtk_workspace_window_element(workspace_ptr));
    wlmtk_container_add_element(
        &desktop_ptr->workspace_fullscreen_container,
        wlmtk_workspace_fullscreen_element(workspace_ptr));

    wlmtk_element_set_visible(
        wlmtk_workspace_window_element(workspace_ptr), false);
    wlmtk_element_set_visible(
        wlmtk_workspace_fullscreen_element(workspace_ptr), false);

    wlmtk_workspace_set_details(
        workspace_ptr, bs_dllist_size(&desktop_ptr->workspaces));
    wlmtk_workspace_set_desktop(workspace_ptr, desktop_ptr);

    if (NULL == desktop_ptr->current_workspace_ptr) {
        _wlmtk_desktop_switch_to_workspace(desktop_ptr, workspace_ptr);
    } else {
        wl_signal_emit(&desktop_ptr->events.workspace_changed, workspace_ptr);
    }
}

/* ------------------------------------------------------------------------- */
void wlmtk_desktop_remove_workspace(
    wlmtk_desktop_t *desktop_ptr,
    wlmtk_workspace_t *workspace_ptr)
{
    BS_ASSERT(desktop_ptr == wlmtk_workspace_get_desktop(workspace_ptr));
    wlmtk_workspace_set_desktop(workspace_ptr, NULL);
    bs_dllist_remove(
        &desktop_ptr->workspaces,
        wlmtk_dlnode_from_workspace(workspace_ptr));
    wlmtk_container_remove_element(
        &desktop_ptr->workspace_fullscreen_container,
        wlmtk_workspace_fullscreen_element(workspace_ptr));
    wlmtk_container_remove_element(
        &desktop_ptr->workspace_window_container,
        wlmtk_workspace_window_element(workspace_ptr));
    wlmtk_element_set_visible(
        wlmtk_workspace_window_element(workspace_ptr), false);
    wlmtk_element_set_visible(
        wlmtk_workspace_fullscreen_element(workspace_ptr), false);

    int index = 1;
    bs_dllist_for_each(
        &desktop_ptr->workspaces,
        _wlmtk_desktop_enumerate_workspaces,
        &index);

    if (desktop_ptr->current_workspace_ptr == workspace_ptr) {
        _wlmtk_desktop_switch_to_workspace(
            desktop_ptr,
            wlmtk_workspace_from_dlnode(desktop_ptr->workspaces.head_ptr));
    } else {
        wl_signal_emit(&desktop_ptr->events.workspace_changed, NULL);
    }
}

/* ------------------------------------------------------------------------- */
wlmtk_workspace_t *wlmtk_desktop_get_current_workspace(wlmtk_desktop_t *desktop_ptr)
{
    return desktop_ptr->current_workspace_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmtk_desktop_destroy_last_workspace(wlmtk_desktop_t *desktop_ptr)
{
    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_from_dlnode(
        desktop_ptr->workspaces.tail_ptr);

    // Guard clause: Must have further workspaces, not be current workspace,
    // and not have windows on that workspace.
    if (1 >= bs_dllist_size(&desktop_ptr->workspaces) ||
        ws_ptr == desktop_ptr->current_workspace_ptr ||
        !bs_dllist_empty(wlmtk_workspace_get_windows_dllist(ws_ptr))) return;

    wlmtk_desktop_remove_workspace(desktop_ptr, ws_ptr);
    wlmtk_workspace_destroy(ws_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmtk_desktop_switch_to_next_workspace(wlmtk_desktop_t *desktop_ptr)
{
    if (NULL == desktop_ptr->current_workspace_ptr) return;

    bs_dllist_node_t *dlnode_ptr = wlmtk_dlnode_from_workspace(
        desktop_ptr->current_workspace_ptr);
    if (NULL == dlnode_ptr->next_ptr) {
        dlnode_ptr = desktop_ptr->workspaces.head_ptr;
    } else {
        dlnode_ptr = dlnode_ptr->next_ptr;
    }
    wlmtk_workspace_t *workspace_ptr = wlmtk_workspace_from_dlnode(dlnode_ptr);

    _wlmtk_desktop_switch_to_workspace(desktop_ptr, workspace_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmtk_desktop_switch_to_previous_workspace(wlmtk_desktop_t *desktop_ptr)
{
    if (NULL == desktop_ptr->current_workspace_ptr) return;
    bs_dllist_node_t *dlnode_ptr = wlmtk_dlnode_from_workspace(
        desktop_ptr->current_workspace_ptr);
    if (NULL == dlnode_ptr->prev_ptr) {
        dlnode_ptr = desktop_ptr->workspaces.tail_ptr;
    } else {
        dlnode_ptr = dlnode_ptr->prev_ptr;
    }
    wlmtk_workspace_t *workspace_ptr = wlmtk_workspace_from_dlnode(dlnode_ptr);

    _wlmtk_desktop_switch_to_workspace(desktop_ptr, workspace_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmtk_desktop_for_each_workspace(
    wlmtk_desktop_t *desktop_ptr,
    void (*func)(bs_dllist_node_t *dlnode_ptr, void *ud_ptr),
    void *ud_ptr)
{
    bs_dllist_for_each(&desktop_ptr->workspaces, func, ud_ptr);
}

/* ------------------------------------------------------------------------- */
bool wlmtk_desktop_lock(
    wlmtk_desktop_t *desktop_ptr,
    wlmtk_element_t *element_ptr)
{
    if (desktop_ptr->locked) {
        bs_log(BS_WARNING, "Desktop already locked by element %p",
               desktop_ptr->lock_element_ptr);
        return false;
    }
    desktop_ptr->lock_element_ptr = element_ptr;

    wlmtk_element_pointer_grab_cancel(wlmtk_desktop_element(desktop_ptr));
    if (NULL != desktop_ptr->current_workspace_ptr) {
        wlmtk_workspace_enable(desktop_ptr->current_workspace_ptr, false);
    }

    wlmtk_rectangle_set_size(
        desktop_ptr->curtain_rectangle_ptr,
        desktop_ptr->extents.width, desktop_ptr->extents.height);
    wlmtk_element_set_visible(
        wlmtk_rectangle_element(desktop_ptr->curtain_rectangle_ptr),
        true);

    wlmtk_container_add_element(
        &desktop_ptr->lock_container,
        desktop_ptr->lock_element_ptr);

    if (NULL != desktop_ptr->container.pointer_focus_element_ptr) {
        wlmtk_element_pointer_blur(
            desktop_ptr->container.pointer_focus_element_ptr);
    }

    wlmtk_element_set_visible(
        &desktop_ptr->unlock_container.super_element, false);
    wlmtk_element_set_visible(
        &desktop_ptr->lock_container.super_element, true);
    desktop_ptr->locked = true;

    wlmtk_element_pointer_motion(
        wlmtk_desktop_element(desktop_ptr),
        &wlmtk_desktop_element(desktop_ptr)->last_pointer_motion_event);
    return true;
}

/* ------------------------------------------------------------------------- */
bool wlmtk_desktop_unlock(
    wlmtk_desktop_t *desktop_ptr,
    wlmtk_element_t *element_ptr)
{
    // Guard clause: Not locked => nothing to do.
    if (!desktop_ptr->locked) return false;
    if (element_ptr != desktop_ptr->lock_element_ptr) {
        bs_log(BS_ERROR, "Lock held by element %p, attempted to unlock by %p",
               desktop_ptr->lock_element_ptr, element_ptr);
        return false;
    }

    wlmtk_desktop_lock_unreference(desktop_ptr, element_ptr);

    wlmtk_element_set_visible(
        &desktop_ptr->unlock_container.super_element, true);
    wlmtk_element_set_visible(
        &desktop_ptr->lock_container.super_element, false);
    desktop_ptr->locked = false;

    wlmtk_element_set_visible(
        wlmtk_rectangle_element(desktop_ptr->curtain_rectangle_ptr),
        false);

    if (NULL != desktop_ptr->current_workspace_ptr) {
        wlmtk_workspace_enable(desktop_ptr->current_workspace_ptr, true);
    }

    wlmtk_element_pointer_motion(
        wlmtk_desktop_element(desktop_ptr),
        &wlmtk_desktop_element(desktop_ptr)->last_pointer_motion_event);

    wl_signal_emit(&desktop_ptr->events.unlock_event, NULL);
    return true;
}

/* ------------------------------------------------------------------------- */
bool wlmtk_desktop_locked(wlmtk_desktop_t *desktop_ptr)
{
    return desktop_ptr->locked;
}

/* ------------------------------------------------------------------------- */
void wlmtk_desktop_lock_unreference(
    wlmtk_desktop_t *desktop_ptr,
    wlmtk_element_t *element_ptr)
{
    if (element_ptr != desktop_ptr->lock_element_ptr) return;

    wlmtk_container_remove_element(
        &desktop_ptr->lock_container,
        desktop_ptr->lock_element_ptr);
    desktop_ptr->lock_element_ptr = NULL;
}

/* ------------------------------------------------------------------------- */
wlmtk_element_t *wlmtk_desktop_element(wlmtk_desktop_t *desktop_ptr)
{
    return &desktop_ptr->container.super_element;
}

/* ------------------------------------------------------------------------- */
bool wlmtk_desktop_set_style(
    wlmtk_desktop_t *desktop_ptr,
    const struct wlmtk_desktop_style *style_ptr,
    wlmtk_window_style_ref_t *window_style_ref_ptr,
    wlmtk_menu_style_ref_t *menu_style_ref_ptr)
{
    desktop_ptr->style = *style_ptr;
    wlmtk_rectangle_set_color(
        desktop_ptr->background_rectangle_ptr,
        desktop_ptr->style.background_color);

    struct _wlmtk_desktop_set_style_arg arg = {
        .window_style_ref_ptr = window_style_ref_ptr,
        .menu_style_ref_ptr = menu_style_ref_ptr
    };

    return bs_dllist_all(
        &desktop_ptr->workspaces,
        _wlmtk_desktop_workspace_set_style,
        &arg);
}

/* ------------------------------------------------------------------------- */
wlmtk_layer_t *wlmtk_desktop_get_layer(
    wlmtk_desktop_t *desktop_ptr,
    wlmtk_desktop_layer_t layer)
{
    BS_ASSERT(0 <= layer && layer <= WLMTK_DESKTOP_LAYER_OVERLAY);
    return desktop_ptr->layer_ptrs[layer];
}

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/**
 * Lays out the desktop elements: (re)configures layers, and update extents.
 *
 * @param element_ptr
 */
void _wlmtk_desktop_element_layout(wlmtk_element_t *element_ptr)
{
    wlmtk_desktop_t *desktop_ptr = BS_CONTAINER_OF(
        element_ptr, wlmtk_desktop_t, container.super_element);

    if (NULL != desktop_ptr->wlr_output_layout_ptr) {
        wlmtk_util_wl_list_for_each(
            &desktop_ptr->wlr_output_layout_ptr->outputs,
            _wlmtk_desktop_layout_output,
            desktop_ptr);
    }
    desktop_ptr->orig_super_element_vmt.layout(element_ptr);
}

/* ------------------------------------------------------------------------- */
/** Lays out the desktop elements for all layers on the particular output. */
bool _wlmtk_desktop_layout_output(struct wl_list *link_ptr, void *ud_ptr)
{
    struct wlr_output_layout_output *wlr_output_layout_output_ptr =
        BS_CONTAINER_OF(link_ptr, struct wlr_output_layout_output, link);
    wlmtk_desktop_t *desktop_ptr = ud_ptr;

    // Process each layer: An updated panel may affect positioning within other
    // layers, and the workspace maximization area.
    struct wlr_box usable_area;
    wlr_output_layout_get_box(
        desktop_ptr->wlr_output_layout_ptr,
        wlr_output_layout_output_ptr->output, &usable_area);
    for (int i = 0; i < WLMTK_DESKTOP_LAYER_OVERLAY + 1; ++i) {
        wlmtk_layer_reconfigure_output(
            desktop_ptr->layer_ptrs[i],
            wlr_output_layout_output_ptr->output,
            &usable_area);
    }

    for (bs_dllist_node_t *node_ptr = desktop_ptr->workspaces.head_ptr;
         node_ptr != NULL;
         node_ptr = bs_dllist_node_iterator_forward(node_ptr)) {
        wlmtk_workspace_t *ws_ptr = wlmtk_workspace_from_dlnode(node_ptr);
        wlmtk_workspace_set_maximize_extents(
            ws_ptr,
            wlr_output_layout_output_ptr->output,
            &usable_area);
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/**
 * Switches to `workspace_ptr` as the current workspace.
 *
 * @param desktop_ptr
 * @param workspace_ptr
 */
void _wlmtk_desktop_switch_to_workspace(
    wlmtk_desktop_t *desktop_ptr,
    wlmtk_workspace_t *workspace_ptr)
{
    if (desktop_ptr->current_workspace_ptr == workspace_ptr) return;

    if (NULL == workspace_ptr) {
        desktop_ptr->current_workspace_ptr = NULL;
    } else {
        BS_ASSERT(desktop_ptr == wlmtk_workspace_get_desktop(workspace_ptr));

        wlmtk_element_set_visible(
            wlmtk_workspace_window_element(workspace_ptr), true);
        wlmtk_element_set_visible(
            wlmtk_workspace_fullscreen_element(workspace_ptr), true);
        if (NULL != desktop_ptr->current_workspace_ptr) {
            wlmtk_element_set_visible(
                wlmtk_workspace_window_element(desktop_ptr->current_workspace_ptr),
                false);
            wlmtk_element_set_visible(
                wlmtk_workspace_fullscreen_element(
                    desktop_ptr->current_workspace_ptr), false);
            wlmtk_workspace_enable(desktop_ptr->current_workspace_ptr, false);
        }
        desktop_ptr->current_workspace_ptr = workspace_ptr;

        if (!desktop_ptr->locked) {
            wlmtk_workspace_enable(desktop_ptr->current_workspace_ptr, true);
        }
    }

    wl_signal_emit(
        &desktop_ptr->events.workspace_changed,
        desktop_ptr->current_workspace_ptr);
}

/* ------------------------------------------------------------------------- */
/** Callback for bs_dllist_for_each: Destroys the workspace. */
void _wlmtk_desktop_destroy_workspace(bs_dllist_node_t *dlnode_ptr, void *ud_ptr)
{
    wlmtk_workspace_t *workspace_ptr = wlmtk_workspace_from_dlnode(dlnode_ptr);
    wlmtk_desktop_remove_workspace(ud_ptr, workspace_ptr);
    wlmtk_workspace_destroy(workspace_ptr);
}

/* ------------------------------------------------------------------------- */
/** Callback for bs_dllist_for_each: Enumerates the workspace. */
void _wlmtk_desktop_enumerate_workspaces(
    bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr)
{
    int *index_ptr = ud_ptr;
    wlmtk_workspace_set_details(
        wlmtk_workspace_from_dlnode(dlnode_ptr),
        *index_ptr);
    *index_ptr += 1;
}

/* ------------------------------------------------------------------------- */
/**
 * Implements @ref wlmtk_element_vmt_t::keyboard_event. Handle keyboard events.
 *
 * When locked, the desktop container will forward the events strictly only to
 * the lock container.
 *
 * @param element_ptr
 * @param wlr_keyboard_key_event_ptr
 *
 * @return true if the axis event was handled.
 */
bool _wlmtk_desktop_element_keyboard_event(
    wlmtk_element_t *element_ptr,
    struct wlr_keyboard_key_event *wlr_keyboard_key_event_ptr)
{
    wlmtk_desktop_t *desktop_ptr = BS_CONTAINER_OF(
        element_ptr, wlmtk_desktop_t, container.super_element);

    if (!desktop_ptr->locked) {
        // TODO(kaeser@gubbe.ch): We'll want to pass this on to the non-curtain
        // elements only.
        return desktop_ptr->orig_super_element_vmt.keyboard_event(
            element_ptr,
            wlr_keyboard_key_event_ptr);
    } else if (NULL != desktop_ptr->lock_element_ptr) {
        return wlmtk_element_keyboard_event(
            desktop_ptr->lock_element_ptr,
            wlr_keyboard_key_event_ptr);
    }

    // Fall-through: Too bad -- the screen is locked, but the lock element
    // disappeared (crashed?). No more handling of keys here...
    return false;
}

/* ------------------------------------------------------------------------- */
/** Forwards translated keys to the locked element, if locked. */
bool _wlmtk_desktop_element_keyboard_sym(
        wlmtk_element_t *element_ptr,
        xkb_keysym_t keysym,
        enum xkb_key_direction direction,
        uint32_t modifiers)
{
    wlmtk_desktop_t *desktop_ptr = BS_CONTAINER_OF(
        element_ptr, wlmtk_desktop_t, container.super_element);

    if (!desktop_ptr->locked) {
        return desktop_ptr->orig_super_element_vmt.keyboard_sym(
            element_ptr, keysym, direction, modifiers);
    } else if (NULL != desktop_ptr->lock_element_ptr) {
        return wlmtk_element_keyboard_sym(
            desktop_ptr->lock_element_ptr, keysym, direction, modifiers);
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/** Handles wlr_output_layout::events::destroy. */
void _wlmtk_desktop_handle_output_layout_destroy(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    wlmtk_desktop_t *desktop_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmtk_desktop_t, output_layout_destroy_listener);
    if (NULL == desktop_ptr->wlr_output_layout_ptr) return;

    wlmtk_util_disconnect_listener(
        &desktop_ptr->output_layout_destroy_listener);
    wlmtk_util_disconnect_listener(
        &desktop_ptr->output_layout_change_listener);
    desktop_ptr->wlr_output_layout_ptr = NULL;
}

/* ------------------------------------------------------------------------- */
/**
 * Handles wlr_output_layout::events::change. Triggers when the output layout
 * changes, and we use this for updating the curtain and the layout in each
 * workspace.
 *
 * @param listener_ptr
 * @param data_ptr
 */
void _wlmtk_desktop_handle_output_layout_change(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    wlmtk_desktop_t *desktop_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmtk_desktop_t, output_layout_change_listener);

    wlr_output_layout_get_box(
        desktop_ptr->wlr_output_layout_ptr,
        NULL,
        &desktop_ptr->extents);

    wlmtk_rectangle_t *rs[] = {
        desktop_ptr->curtain_rectangle_ptr,
        desktop_ptr->background_rectangle_ptr };
    for (size_t i = 0; i < sizeof(rs) / sizeof(wlmtk_rectangle_t*); ++i) {
        wlmtk_rectangle_set_size(
            rs[i], desktop_ptr->extents.width, desktop_ptr->extents.height);
        wlmtk_element_set_position(
            wlmtk_rectangle_element(rs[i]),
            desktop_ptr->extents.x,
            desktop_ptr->extents.y);
    }

    for (bs_dllist_node_t *dlnode_ptr = desktop_ptr->workspaces.head_ptr;
         dlnode_ptr != NULL;
         dlnode_ptr = bs_dllist_node_iterator_forward(dlnode_ptr)) {
        wlmtk_workspace_t *ws_ptr = wlmtk_workspace_from_dlnode(dlnode_ptr);
        wlmtk_workspace_refresh_output_layout(ws_ptr);
    }
}

/* ------------------------------------------------------------------------- */
/** Calls @ref wlmtk_window_set_style for the window at `dlnode_ptr`. */
bool _wlmtk_desktop_window_set_style(
    bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr)
{
    wlmtk_window_t *window_ptr = wlmtk_window_from_dlnode(dlnode_ptr);
    struct _wlmtk_desktop_set_style_arg *arg_ptr = ud_ptr;

    return wlmtk_window_set_style(
        window_ptr,
        arg_ptr->window_style_ref_ptr,
        arg_ptr->menu_style_ref_ptr);
}

/* ------------------------------------------------------------------------- */
/** Sets the style for each window of the workspace. */
bool _wlmtk_desktop_workspace_set_style(
    bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr)
{
    wlmtk_workspace_t *workspace_ptr = wlmtk_workspace_from_dlnode(dlnode_ptr);
    struct _wlmtk_desktop_set_style_arg *arg_ptr = ud_ptr;

    return bs_dllist_all(
        wlmtk_workspace_get_windows_dllist(workspace_ptr),
        _wlmtk_desktop_window_set_style,
        arg_ptr);
}

/* == Unit tests =========================================================== */

static void test_create_destroy(bs_test_t *test_ptr);
static void test_workspaces(bs_test_t *test_ptr);
static void test_layout(bs_test_t *test_ptr);
static void test_workspaces_when_locked(bs_test_t *test_ptr);
static void test_pointer_when_locked(bs_test_t *test_ptr);
static void test_grabbed_pointer_when_locked(bs_test_t *test_ptr);
static void test_keyboard_when_locked(bs_test_t *test_ptr);

/** Test cases */
static const bs_test_case_t _wlmtk_desktop_test_cases[] = {
    { 1, "create_destroy", test_create_destroy },
    { 1, "workspaces", test_workspaces },
    { 1, "layout", test_layout },
    { 1, "workspaces_when_locked", test_workspaces_when_locked },
    { 1, "pointer_when_locked", test_pointer_when_locked },
    { 1, "grabbed_pointer_when_locked", test_grabbed_pointer_when_locked },
    { 1, "keyboard_when_locked", test_keyboard_when_locked },
    BS_TEST_CASE_SENTINEL()
};

/** Context for desktop unit tests. */
struct _wlmtk_desktop_test_context {
    /** The wlr scene. */
    struct wlr_scene *wlr_scene_ptr;
    /** The display. */
    struct wl_display *wl_display_ptr;
    /** The output layout. */
    struct wlr_output_layout *wlr_output_layout_ptr;
    /** Desktop style. */
    struct wlmtk_desktop_style style;
};

static void *_wlmtk_desktop_test_setup(void);
static void _wlmtk_desktop_test_teardown(void *context_ptr);

const bs_test_set_t wlmtk_desktop_test_set = BS_TEST_SET_CONTEXT(
    true, "desktop", _wlmtk_desktop_test_cases,
    _wlmtk_desktop_test_setup, _wlmtk_desktop_test_teardown);

/* ------------------------------------------------------------------------- */
/** Sets up test context for the unit tests. */
void *_wlmtk_desktop_test_setup(void)
{
    struct _wlmtk_desktop_test_context *c = calloc(1, sizeof(*c));
    c->wlr_scene_ptr = wlr_scene_create();
    c->wl_display_ptr = wl_display_create();
    if (NULL == c->wlr_scene_ptr || NULL == c->wl_display_ptr) goto error;
    c->wlr_output_layout_ptr = wlr_output_layout_create(c->wl_display_ptr);
    if (NULL == c->wlr_output_layout_ptr) goto error;
    return c;

error:
    _wlmtk_desktop_test_teardown(c);
    return NULL;
}

/* ------------------------------------------------------------------------- */
/** Tears down the test context. */
void _wlmtk_desktop_test_teardown(void *context_ptr)
{
    struct _wlmtk_desktop_test_context *c = context_ptr;
    if (NULL != c->wlr_output_layout_ptr) {
        wlr_output_layout_destroy(c->wlr_output_layout_ptr);
    }
    if (NULL != c->wl_display_ptr) wl_display_destroy(c->wl_display_ptr);
    if (NULL != c->wlr_scene_ptr) {
        wlr_scene_node_destroy(&c->wlr_scene_ptr->tree.node);
    }
    free(c);
}

/* ------------------------------------------------------------------------- */
/** Exercises ctor and dtor. */
void test_create_destroy(bs_test_t *test_ptr)
{
    struct _wlmtk_desktop_test_context *c = bs_test_context(test_ptr);
    wlmtk_desktop_t *d = wlmtk_desktop_create(
        c->wlr_scene_ptr, &c->style, c->wlr_output_layout_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, d);

    BS_TEST_VERIFY_EQ(test_ptr, &d->events, wlmtk_desktop_events(d));
    wlmtk_desktop_destroy(d);
}

/* ------------------------------------------------------------------------- */
/** Exercises workspace adding and removal. */
void test_workspaces(bs_test_t *test_ptr)
{
    wlmtk_util_test_listener_t l;
    struct _wlmtk_desktop_test_context *c = bs_test_context(test_ptr);
    wlmtk_desktop_t *desktop_ptr = wlmtk_desktop_create(
        c->wlr_scene_ptr, &c->style, c->wlr_output_layout_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, desktop_ptr);

    BS_TEST_VERIFY_EQ(
        test_ptr, NULL, wlmtk_desktop_get_current_workspace(desktop_ptr));

    wlmtk_util_connect_test_listener(
        &wlmtk_desktop_events(desktop_ptr)->workspace_changed, &l);
    // Empty? A no-op.
    wlmtk_desktop_destroy_last_workspace(desktop_ptr);

    static const struct wlmtk_tile_style tstyle = {};
    wlmtk_workspace_t *ws1_ptr = wlmtk_workspace_create(
        c->wlr_output_layout_ptr, "1", &tstyle);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws1_ptr);
    wlmtk_desktop_add_workspace(desktop_ptr, ws1_ptr);
    BS_TEST_VERIFY_EQ(
        test_ptr, ws1_ptr, wlmtk_desktop_get_current_workspace(desktop_ptr));
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_workspace_window_element(ws1_ptr)->visible);
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_workspace_fullscreen_element(ws1_ptr)->visible);
    BS_TEST_VERIFY_EQ(test_ptr, ws1_ptr, l.last_data_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, 1, l.calls);
    wlmtk_util_clear_test_listener(&l);
    // Will not destroy the last workspace.
    wlmtk_desktop_destroy_last_workspace(desktop_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, 1, bs_dllist_size(&desktop_ptr->workspaces));
    BS_TEST_VERIFY_EQ(test_ptr, 0, l.calls);

    wlmtk_workspace_t *ws2_ptr = wlmtk_workspace_create(
        c->wlr_output_layout_ptr, "2", &tstyle);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws2_ptr);
    wlmtk_desktop_add_workspace(desktop_ptr, ws2_ptr);
    BS_TEST_VERIFY_EQ(
        test_ptr, ws1_ptr, wlmtk_desktop_get_current_workspace(desktop_ptr));
    BS_TEST_VERIFY_FALSE(
        test_ptr,
        wlmtk_workspace_window_element(ws2_ptr)->visible);
    BS_TEST_VERIFY_FALSE(
        test_ptr,
        wlmtk_workspace_fullscreen_element(ws2_ptr)->visible);
    BS_TEST_VERIFY_EQ(test_ptr, 1, l.calls);
    BS_TEST_VERIFY_EQ(test_ptr, ws2_ptr, l.last_data_ptr);
    wlmtk_util_clear_test_listener(&l);

    wlmtk_desktop_remove_workspace(desktop_ptr, ws1_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, 1, l.calls);
    wlmtk_util_clear_test_listener(&l);
    BS_TEST_VERIFY_FALSE(
        test_ptr,
        wlmtk_workspace_window_element(ws1_ptr)->visible);
    BS_TEST_VERIFY_FALSE(
        test_ptr,
        wlmtk_workspace_fullscreen_element(ws1_ptr)->visible);
    BS_TEST_VERIFY_EQ(
        test_ptr, ws2_ptr, wlmtk_desktop_get_current_workspace(desktop_ptr));
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_workspace_window_element(ws2_ptr)->visible);
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_workspace_fullscreen_element(ws2_ptr)->visible);
    // Again: not destroying the workspace.
    wlmtk_desktop_destroy_last_workspace(desktop_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, 1, bs_dllist_size(&desktop_ptr->workspaces));
    BS_TEST_VERIFY_EQ(test_ptr, 0, l.calls);

    // Now add ws1 again. Deleting last workspace
    wlmtk_desktop_add_workspace(desktop_ptr, ws1_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, 1, l.calls);
    wlmtk_util_clear_test_listener(&l);
    BS_TEST_VERIFY_EQ(test_ptr, 2, bs_dllist_size(&desktop_ptr->workspaces));
    wlmtk_desktop_destroy_last_workspace(desktop_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, 1, bs_dllist_size(&desktop_ptr->workspaces));
    BS_TEST_VERIFY_EQ(test_ptr, 1, l.calls);
    wlmtk_util_clear_test_listener(&l);

    wlmtk_desktop_remove_workspace(desktop_ptr, ws2_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, 1, l.calls);
    wlmtk_util_clear_test_listener(&l);
    wlmtk_workspace_destroy(ws2_ptr);
    BS_TEST_VERIFY_EQ(
        test_ptr, NULL, wlmtk_desktop_get_current_workspace(desktop_ptr));
    BS_TEST_VERIFY_EQ(test_ptr, NULL, l.last_data_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, 0, l.calls);

    wlmtk_util_disconnect_test_listener(&l);
    wlmtk_desktop_destroy(desktop_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests that panel positions in different layers define workspace extents. */
void test_layout(bs_test_t *test_ptr)
{
    wlmtk_layer_t *l;
    struct _wlmtk_desktop_test_context *c = bs_test_context(test_ptr);
    wlmtk_desktop_t *desktop_ptr = wlmtk_desktop_create(
        c->wlr_scene_ptr, &c->style, c->wlr_output_layout_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, desktop_ptr);

    // Test setup: Two outputs.
    struct wlr_output o1 = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&o1);
    wlr_output_layout_add_auto(c->wlr_output_layout_ptr, &o1);
    struct wlr_output o2 = { .width = 640, .height = 480, .scale = 1 };
    wlmtk_test_wlr_output_init(&o2);
    wlr_output_layout_add_auto(c->wlr_output_layout_ptr, &o2);

    struct wlmtk_tile_style ts = {};
    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        c->wlr_output_layout_ptr, "name", &ts);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_desktop_add_workspace(desktop_ptr, ws_ptr);

    // Adds a panel to the bottom layer, output 2.
    wlmtk_panel_positioning_t p1 = {
        .anchor = WLR_EDGE_LEFT,
        .exclusive_zone = 64
    };
    wlmtk_fake_panel_t *fp1_ptr = wlmtk_fake_panel_create(&p1);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fp1_ptr);
    wlmtk_element_set_visible(wlmtk_panel_element(&fp1_ptr->panel), true);
    l  = wlmtk_desktop_get_layer(desktop_ptr, WLMTK_DESKTOP_LAYER_BOTTOM);
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_layer_add_panel(l, &fp1_ptr->panel, &o2));

    // Adds a panel to the top layer, output 2.
    wlmtk_panel_positioning_t p2 = {
        .anchor = WLR_EDGE_LEFT,
        .exclusive_zone = 80
    };
    wlmtk_fake_panel_t *fp2_ptr = wlmtk_fake_panel_create(&p2);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fp2_ptr);
    wlmtk_element_set_visible(wlmtk_panel_element(&fp2_ptr->panel), true);
    l = wlmtk_desktop_get_layer(desktop_ptr, WLMTK_DESKTOP_LAYER_TOP);
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_layer_add_panel(l, &fp2_ptr->panel, &o2));

    // When computing the full layout, p1's position shifts p2.
    wlmtk_element_layout(wlmtk_desktop_element(desktop_ptr));
    BS_TEST_VERIFY_EQ(test_ptr, 1024, wlmtk_panel_element(&fp1_ptr->panel)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 1088, wlmtk_panel_element(&fp2_ptr->panel)->x);
    // Maximize extents on o2 are without p1 and p2.
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 0, 0, 1024, 768,
        wlmtk_workspace_get_maximize_extents(ws_ptr, &o1));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 1168, 0, 496, 480,
        wlmtk_workspace_get_maximize_extents(ws_ptr, &o2));

    wlr_output_layout_remove(c->wlr_output_layout_ptr, &o2);
    wlr_output_layout_remove(c->wlr_output_layout_ptr, &o1);
    wlmtk_desktop_destroy(desktop_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests adding/removing workspaces when locked. */
void test_workspaces_when_locked(bs_test_t *test_ptr)
{
    struct _wlmtk_desktop_test_context *c = bs_test_context(test_ptr);
    wlmtk_desktop_t *d = wlmtk_desktop_create(
        c->wlr_scene_ptr, &c->style, c->wlr_output_layout_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, d);

    static const struct wlmtk_tile_style tstyle = {};
    wlmtk_workspace_t *ws1 = wlmtk_workspace_create(
        c->wlr_output_layout_ptr, "1", &tstyle);
    wlmtk_desktop_add_workspace(d, ws1);
    wlmtk_workspace_t *ws2 = wlmtk_workspace_create(
        c->wlr_output_layout_ptr, "2", &tstyle);
    wlmtk_desktop_add_workspace(d, ws2);

    // Switch back and forth, with cycling: Works when unlocked.
    BS_TEST_VERIFY_EQ(test_ptr, ws1, wlmtk_desktop_get_current_workspace(d));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_workspace_enabled(ws1));
    wlmtk_desktop_switch_to_next_workspace(d);
    BS_TEST_VERIFY_EQ(test_ptr, ws2, wlmtk_desktop_get_current_workspace(d));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_workspace_enabled(ws2));
    wlmtk_desktop_switch_to_next_workspace(d);
    BS_TEST_VERIFY_EQ(test_ptr, ws1, wlmtk_desktop_get_current_workspace(d));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_workspace_enabled(ws1));

    wlmtk_desktop_switch_to_previous_workspace(d);
    BS_TEST_VERIFY_EQ(test_ptr, ws2, wlmtk_desktop_get_current_workspace(d));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_workspace_enabled(ws2));
    wlmtk_desktop_switch_to_previous_workspace(d);
    BS_TEST_VERIFY_EQ(test_ptr, ws1, wlmtk_desktop_get_current_workspace(d));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_workspace_enabled(ws1));

    wlmtk_fake_element_t *fe = wlmtk_fake_element_create();
    wlmtk_element_set_visible(&fe->element, true);
    wlmtk_desktop_lock(d, &fe->element);
    BS_TEST_VERIFY_TRUE(test_ptr, d->locked);

    // Lock. Switching workspaces is OK, but must not enable workspaces.
    wlmtk_desktop_switch_to_next_workspace(d);
    BS_TEST_VERIFY_EQ(test_ptr, ws2, wlmtk_desktop_get_current_workspace(d));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_workspace_enabled(ws1));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_workspace_enabled(ws2));

    wlmtk_desktop_switch_to_previous_workspace(d);
    BS_TEST_VERIFY_EQ(test_ptr, ws1, wlmtk_desktop_get_current_workspace(d));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_workspace_enabled(ws1));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_workspace_enabled(ws2));

    // When unlocking, the current workspace must become enabled.
    wlmtk_desktop_unlock(d, &fe->element);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_workspace_enabled(ws1));
    BS_TEST_VERIFY_FALSE(test_ptr, d->locked);

    // Lock again. Now, remove the current workspace (ws1). This must switch
    // to ws2, but leave it disabled.
    wlmtk_desktop_lock(d, &fe->element);
    wlmtk_desktop_remove_workspace(d, ws1);
    BS_TEST_VERIFY_EQ(test_ptr, ws2, wlmtk_desktop_get_current_workspace(d));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_workspace_enabled(ws2));
    wlmtk_desktop_remove_workspace(d, ws2);
    BS_TEST_VERIFY_EQ(test_ptr, NULL, wlmtk_desktop_get_current_workspace(d));
    wlmtk_desktop_unlock(d, &fe->element);

    wlmtk_workspace_destroy(ws2);
    wlmtk_workspace_destroy(ws1);

    wlmtk_element_destroy(&fe->element);
    wlmtk_desktop_destroy(d);
}

/* ------------------------------------------------------------------------- */
/** Tests routing of pointer events when locked. */
void test_pointer_when_locked(bs_test_t *test_ptr)
{
    struct _wlmtk_desktop_test_context *c = bs_test_context(test_ptr);
    wlmtk_desktop_t *d = wlmtk_desktop_create(
        c->wlr_scene_ptr, &c->style, c->wlr_output_layout_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, d);

    static const struct wlmtk_tile_style tstyle = {};
    wlmtk_workspace_t *ws1 = wlmtk_workspace_create(
        c->wlr_output_layout_ptr, "1", &tstyle);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws1);
    wlmtk_desktop_add_workspace(d, ws1);

    // Fake element for the window.
    wlmtk_fake_element_t *wfe = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wfe);
    wlmtk_fake_element_set_dimensions(wfe, 200, 100);
    wlmtk_window_t *w = wlmtk_test_window_create(&wfe->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w);
    wlmtk_workspace_map_window(ws1, w);

    wlmtk_util_test_listener_t wfe_pl;
    wlmtk_util_connect_test_listener(
        &wfe->element.events.pointer_leave, &wfe_pl);

    // Fake element for the lock.
    wlmtk_fake_element_t *lfe = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, lfe);
    wlmtk_fake_element_set_dimensions(lfe, 200, 100);
    wlmtk_element_set_visible(&lfe->element, true);

    // Unlocked: Motion event goes to the mapped window.
    wlmtk_pointer_motion_event_t mev = { .x = 50, .y = 25 };
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_motion(wlmtk_desktop_element(d), &mev));
    BS_TEST_VERIFY_TRUE(test_ptr, wfe->pointer_accepts_motion_called);
    wfe->pointer_accepts_motion_called = false;
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, d->container.pointer_focus_element_ptr);
    BS_TEST_VERIFY_TRUE(test_ptr, wfe->element.pointer_inside);

    // Button event goes to the mapped window.
    wlmtk_button_event_t bev = {};
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_button(wlmtk_desktop_element(d), &bev));
    BS_TEST_VERIFY_TRUE(test_ptr, wfe->pointer_button_called);
    wfe->pointer_button_called = false;

    // Axis event goes to the mapped window.
    struct wlr_pointer_axis_event aev = {};
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_axis(wlmtk_desktop_element(d), &aev));
    BS_TEST_VERIFY_TRUE(test_ptr, wfe->pointer_axis_called);
    wfe->pointer_axis_called = false;

    // Lock the desktop
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_desktop_lock(d, &lfe->element));

    // Pointer focus must now be on the lock element.
    BS_TEST_VERIFY_EQ(test_ptr, 1, wfe_pl.calls);
    wlmtk_util_clear_test_listener(&wfe_pl);
    BS_TEST_VERIFY_FALSE(test_ptr, wfe->element.pointer_inside);
    BS_TEST_VERIFY_TRUE(test_ptr, lfe->element.pointer_inside);

    // Motion events are now directed to the lock element.
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_motion(wlmtk_desktop_element(d), &mev));
    BS_TEST_VERIFY_FALSE(test_ptr, wfe->pointer_accepts_motion_called);
    BS_TEST_VERIFY_TRUE(test_ptr, lfe->pointer_accepts_motion_called);

    // Button events go to the lock element.
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_button(wlmtk_desktop_element(d), &bev));
    BS_TEST_VERIFY_FALSE(test_ptr, wfe->pointer_button_called);
    BS_TEST_VERIFY_TRUE(test_ptr, lfe->pointer_button_called);
    lfe->pointer_button_called = false;

    // Axis event goes to the lock element.
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_axis(wlmtk_desktop_element(d), &aev));
    BS_TEST_VERIFY_FALSE(test_ptr, wfe->pointer_axis_called);
    BS_TEST_VERIFY_TRUE(test_ptr, lfe->pointer_axis_called);
    lfe->pointer_axis_called = false;

    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_desktop_unlock(d, &lfe->element));

    // Post unlock: Pointer focus most again be with the window.
    BS_TEST_VERIFY_TRUE(test_ptr, wfe->element.pointer_inside);
    BS_TEST_VERIFY_FALSE(test_ptr, lfe->element.pointer_inside);

    wlmtk_util_disconnect_listener(&wfe_pl.listener);

    wlmtk_workspace_unmap_window(ws1, w);
    wlmtk_window_destroy(w);
    wlmtk_element_destroy(&wfe->element);
    wlmtk_element_destroy(&lfe->element);

    wlmtk_desktop_destroy(d);
}

/* ------------------------------------------------------------------------- */
/** Verifies that pointer grab is broken when desktop locks. */
void test_grabbed_pointer_when_locked(bs_test_t *test_ptr)
{
    struct _wlmtk_desktop_test_context *c = bs_test_context(test_ptr);
    wlmtk_desktop_t *d = wlmtk_desktop_create(
        c->wlr_scene_ptr, &c->style, c->wlr_output_layout_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, d);

    static const struct wlmtk_tile_style tstyle = {};
    wlmtk_workspace_t *ws1 = wlmtk_workspace_create(
        c->wlr_output_layout_ptr, "1", &tstyle);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws1);
    wlmtk_desktop_add_workspace(d, ws1);

    // Fake element for the window.
    wlmtk_fake_element_t *wfe = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wfe);
    wlmtk_fake_element_set_dimensions(wfe, 200, 100);
    wlmtk_window_t *w = wlmtk_test_window_create(&wfe->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w);
    wlmtk_workspace_map_window(ws1, w);

    // Fake element for the lock.
    wlmtk_fake_element_t *lfe = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, lfe);
    wlmtk_fake_element_set_dimensions(lfe, 200, 100);
    wlmtk_element_set_visible(&lfe->element, true);

    BS_TEST_VERIFY_EQ(
        test_ptr, NULL, d->container.pointer_grab_element_ptr);
    wlmtk_container_pointer_grab(
        wfe->element.parent_container_ptr,
        &wfe->element);
    BS_TEST_VERIFY_NEQ(
        test_ptr, NULL, d->container.pointer_grab_element_ptr);

    // Lock the desktop. Must break the pointer grab.
    wfe->pointer_grab_cancel_called = false;
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_desktop_lock(d, &lfe->element));
    BS_TEST_VERIFY_EQ(
        test_ptr, NULL, d->container.pointer_grab_element_ptr);
    BS_TEST_VERIFY_EQ(
        test_ptr, NULL, d->unlock_container.pointer_grab_element_ptr);
    BS_TEST_VERIFY_TRUE(test_ptr, wfe->pointer_grab_cancel_called);

    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_desktop_unlock(d, &lfe->element));
    wlmtk_element_destroy(&lfe->element);

    wlmtk_workspace_unmap_window(ws1, w);
    wlmtk_window_destroy(w);
    wlmtk_element_destroy(&wfe->element);

    wlmtk_desktop_destroy(d);
}

/* ------------------------------------------------------------------------- */
/** Verifies keyboard events do not reach unlocked elements after locking. */
void test_keyboard_when_locked(bs_test_t *test_ptr)
{
    struct _wlmtk_desktop_test_context *c = bs_test_context(test_ptr);
    wlmtk_desktop_t *d = wlmtk_desktop_create(
        c->wlr_scene_ptr, &c->style, c->wlr_output_layout_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, d);
    struct wlr_keyboard_key_event kev = {};

    static const struct wlmtk_tile_style tstyle = {};
    wlmtk_workspace_t *ws1 = wlmtk_workspace_create(
        c->wlr_output_layout_ptr, "1", &tstyle);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws1);
    wlmtk_desktop_add_workspace(d, ws1);

    wlmtk_fake_element_t *wfe = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wfe);
    wlmtk_fake_element_set_dimensions(wfe, 200, 100);
    wlmtk_window_t *w = wlmtk_test_window_create(&wfe->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w);
    wlmtk_workspace_map_window(ws1, w);

    // Fake element for the lock.
    wlmtk_fake_element_t *lfe = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, lfe);
    wlmtk_fake_element_set_dimensions(lfe, 200, 100);
    wlmtk_element_set_visible(&lfe->element, true);

    // Verify keyboard is passed to the fake element (after grab).
    wlmtk_fake_element_grab_keyboard(wfe);
    BS_TEST_VERIFY_TRUE(test_ptr, wfe->has_keyboard_focus);
    BS_TEST_VERIFY_NEQ(
        test_ptr,
        NULL,
        d->unlock_container.keyboard_focus_element_ptr);
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_keyboard_event(wlmtk_desktop_element(d), &kev));
    BS_TEST_VERIFY_TRUE(test_ptr, wfe->keyboard_event_called);
    wfe->keyboard_event_called = false;
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_keyboard_sym(wlmtk_desktop_element(d), 0, 0, 0));
    BS_TEST_VERIFY_TRUE(test_ptr, wfe->keyboard_sym_called);
    wfe->keyboard_sym_called = false;

    // Lock the desktop
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_desktop_lock(d, &lfe->element));
    BS_TEST_VERIFY_EQ(
        test_ptr,
        NULL,
        d->unlock_container.keyboard_focus_element_ptr);
    BS_TEST_VERIFY_FALSE(test_ptr, wfe->has_keyboard_focus);

    // Verify the keyboard events now go to the lock element.
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_keyboard_event(wlmtk_desktop_element(d), &kev));
    BS_TEST_VERIFY_TRUE(test_ptr, lfe->keyboard_event_called);
    BS_TEST_VERIFY_FALSE(test_ptr, wfe->keyboard_event_called);
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_keyboard_sym(wlmtk_desktop_element(d), 0, 0, 0));
    BS_TEST_VERIFY_TRUE(test_ptr, lfe->keyboard_sym_called);
    BS_TEST_VERIFY_FALSE(test_ptr, wfe->keyboard_sym_called);

    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_desktop_unlock(d, &lfe->element));
    wlmtk_element_destroy(&lfe->element);

    wlmtk_workspace_unmap_window(ws1, w);
    wlmtk_window_destroy(w);
    wlmtk_element_destroy(&wfe->element);

    wlmtk_desktop_destroy(d);
}

/* == End of desktop.c ====================================================== */
