/* ========================================================================= */
/**
 * @file workspace.c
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

#include "workspace.h"

#include <libbase/libbase.h>
#include <linux/input-event-codes.h>
#include <stdlib.h>
#include <wayland-server-core.h>
#include <wayland-util.h>

#define WLR_USE_UNSTABLE
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/edges.h>
#undef WLR_USE_UNSTABLE

#include "container.h"
#include "fsm.h"
#include "input.h"
#include "test.h"  // IWYU pragma: keep
#include "tile.h"
#include "util.h"

/* == Declarations ========================================================= */

/** State of the workspace. */
struct _wlmtk_workspace_t {
    /** Container that holds the windows, ie. the window layer. */
    wlmtk_container_t         window_container;
    /** Original virtual method table. We're overwriting parts. */
    wlmtk_element_vmt_t       orig_window_super_element_vmt;
    /** Container that holds the fullscreen elements. Should have only one. */
    wlmtk_container_t         fullscreen_container;

    /** Link to the @ref wlmtk_desktop_t this workspace is attached to. */
    wlmtk_desktop_t           *desktop_ptr;
    /** An element of @ref wlmtk_desktop_t::workspaces. */
    bs_dllist_node_t          dlnode;

    /** Name of the workspace. */
    char                      *name_ptr;
    /** Index of this workspace. */
    int                       index;

    /** Current FSM state. */
    wlmtk_fsm_t               fsm;

    /** Whether this workspace is enabled, ie. can have activated windows. */
    bool                      enabled;

    /** List of toplevel windows. Via @ref wlmtk_window_t::dlnode. */
    bs_dllist_t               windows;

    /** The activated window. */
    wlmtk_window_t           *activated_window_ptr;
    /** The most recent activated window, if none is activated now. */
    wlmtk_window_t           *formerly_activated_window_ptr;

    /** The grabbed window. */
    wlmtk_window_t           *grabbed_window_ptr;
    /** Motion X */
    int                       motion_x;
    /** Motion Y */
    int                       motion_y;
    /** Element's X position when initiating a move or resize. */
    int                       initial_x;
    /** Element's Y position when initiating a move or resize. */
    int                       initial_y;
    /** Window's width when initiazing the resize. */
    int                       initial_width;
    /** Window's height  when initiazing the resize. */
    int                       initial_height;
    /** Edges currently active for resizing: `enum wlr_edges`. */
    uint32_t                  resize_edges;

    /** Top left X coordinate of workspace. */
    int                       x1;
    /** Top left Y coordinate of workspace. */
    int                       y1;
    /** Bottom right X coordinate of workspace. */
    int                       x2;
    /** Bottom right Y coordinate of workspace. */
    int                       y2;

    /** Window placement: Counter for stacking windows. OK to overflow. */
    uint32_t                  position_counter;

    /** Copy of the tile's style, for dimensions; */
    struct wlmtk_tile_style   tile_style;

    /** Listener for @ref wlmtk_element_events_t::pointer_leave. */
    struct wl_listener        element_pointer_leave_listener;
    /** Listener for @ref wlmtk_element_events_t::pointer_motion. */
    struct wl_listener        element_pointer_motion_listener;

    /** Output extents, holds @ref wlmtk_workspace_output_extents::avlnode. */
    bs_avltree_t              *output_tree_ptr;

    // Elements below not owned by wlmtk_workspace_t.
    /** Output layout. */
    struct wlr_output_layout *wlr_output_layout_ptr;
};

/** Stores output extents, for sizing fullscreen and maximized surfaces. */
struct wlmtk_workspace_output_extents {
    /** Tree node, see @ref wlmtk_workspace_t::output_tree_ptr. */
    bs_avltree_node_t         avlnode;
    /** The output the extents are stored for. */
    struct wlr_output         *wlr_output_ptr;
    /** The output's extents. Use for fullscreen windows. */
    struct wlr_box            extents;
    /**
     * Usable area, after computing exclusive layer panels. Use this for
     * maximized windows.
     */
    struct wlr_box            usable_area;
};

static void _wlmtk_workspace_window_element_destroy(wlmtk_element_t *element_ptr);
static void _wlmtk_workspace_window_element_get_dimensions(
    wlmtk_element_t *element_ptr,
    int *left_ptr,
    int *top_ptr,
    int *right_ptr,
    int *bottom_ptr);
static bool _wlmtk_workspace_window_element_pointer_accepts_motion(
    wlmtk_element_t *element_ptr,
    wlmtk_pointer_motion_event_t *motion_event_ptr);
static void _wlmtk_workspace_window_element_pointer_grab_cancel(
    wlmtk_element_t *element_ptr);
static bool _wlmtk_workspace_window_element_pointer_button(
    wlmtk_element_t *element_ptr,
    const wlmtk_button_event_t *button_event_ptr);

static void _wlmtk_workspace_handle_element_pointer_leave(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmtk_workspace_handle_element_pointer_motion(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmtk_window_reposition_window(
    bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr);
static bool _wlmtk_workspace_window_overlaps(
    bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr);
static void _wlmtk_workspace_place_window(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr);

static bool pfsm_move_begin(wlmtk_fsm_t *fsm_ptr, void *ud_ptr);
static bool pfsm_move_motion(wlmtk_fsm_t *fsm_ptr, void *ud_ptr);
static bool pfsm_resize_begin(wlmtk_fsm_t *fsm_ptr, void *ud_ptr);
static bool pfsm_resize_motion(wlmtk_fsm_t *fsm_ptr, void *ud_ptr);
static bool pfsm_reset(wlmtk_fsm_t *fsm_ptr, void *ud_ptr);

static void _wlmtk_workspace_destroy_window_from_dlnode(
    bs_dllist_node_t *node_ptr, void *ud_ptr);
struct wlmtk_workspace_output_extents *wlmtk_workspace_output_extents_create(
    struct wlr_output_layout *wlr_output_layout_ptr,
    struct wlr_output *wlr_output_ptr);
static int _wlmtk_workspace_output_extents_cmp(
    const bs_avltree_node_t *node_ptr,
    const void *key_ptr);
static void _wlmtk_workspace_output_extents_destroy(bs_avltree_node_t *node_ptr);

/* == Data ================================================================= */

/** States of the pointer FSM. */
typedef enum {
    PFSMS_PASSTHROUGH,
    PFSMS_MOVE,
    PFSMS_RESIZE
} pointer_state_t;

/** Events for the pointer FSM. */
typedef enum {
    PFSME_BEGIN_MOVE,
    PFSME_BEGIN_RESIZE,
    PFSME_RELEASED,
    PFSME_MOTION,
    PFSME_RESET,
} pointer_state_event_t;

/** Extensions to the workspace's super element's virtual methods. */
const wlmtk_element_vmt_t     workspace_window_element_vmt = {
    .destroy = _wlmtk_workspace_window_element_destroy,
    .get_dimensions = _wlmtk_workspace_window_element_get_dimensions,
    .pointer_accepts_motion = _wlmtk_workspace_window_element_pointer_accepts_motion,
    .pointer_grab_cancel = _wlmtk_workspace_window_element_pointer_grab_cancel,
    .pointer_button = _wlmtk_workspace_window_element_pointer_button,
};

/** Finite state machine definition for pointer events. */
static const wlmtk_fsm_transition_t pfsm_transitions[] = {
    { PFSMS_PASSTHROUGH, PFSME_BEGIN_MOVE, PFSMS_MOVE, pfsm_move_begin },
    { PFSMS_MOVE, PFSME_MOTION, PFSMS_MOVE, pfsm_move_motion },
    { PFSMS_MOVE, PFSME_RELEASED, PFSMS_PASSTHROUGH, pfsm_reset },
    { PFSMS_MOVE, PFSME_RESET, PFSMS_PASSTHROUGH, pfsm_reset },
    { PFSMS_PASSTHROUGH, PFSME_BEGIN_RESIZE, PFSMS_RESIZE, pfsm_resize_begin },
    { PFSMS_RESIZE, PFSME_MOTION, PFSMS_RESIZE, pfsm_resize_motion },
    { PFSMS_RESIZE, PFSME_RELEASED, PFSMS_PASSTHROUGH, pfsm_reset },
    { PFSMS_RESIZE, PFSME_RESET, PFSMS_PASSTHROUGH, pfsm_reset },
    WLMTK_FSM_TRANSITION_SENTINEL,
};

/** For window placement: Pixel distance between each stacked position. */
static const int _wlmtk_workspace_placement_step = 24;

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
wlmtk_workspace_t *wlmtk_workspace_create(
    struct wlr_output_layout *wlr_output_layout_ptr,
    const char *name_ptr,
    const struct wlmtk_tile_style *tile_style_ptr)
{
    wlmtk_workspace_t *workspace_ptr =
        logged_calloc(1, sizeof(wlmtk_workspace_t));
    if (NULL == workspace_ptr) return NULL;
    workspace_ptr->wlr_output_layout_ptr = wlr_output_layout_ptr;
    workspace_ptr->tile_style = *tile_style_ptr;
    workspace_ptr->name_ptr = logged_strdup(name_ptr);
    if (NULL == workspace_ptr->name_ptr) {
        wlmtk_workspace_destroy(workspace_ptr);
        return NULL;
    }

    if (!wlmtk_container_init(&workspace_ptr->window_container)) {
        wlmtk_workspace_destroy(workspace_ptr);
        return NULL;
    }
    workspace_ptr->orig_window_super_element_vmt = wlmtk_element_extend(
        &workspace_ptr->window_container.super_element,
        &workspace_window_element_vmt);
    wlmtk_util_connect_listener_signal(
        &workspace_ptr->window_container.super_element.events.pointer_leave,
        &workspace_ptr->element_pointer_leave_listener,
        _wlmtk_workspace_handle_element_pointer_leave);
    wlmtk_util_connect_listener_signal(
        &workspace_ptr->window_container.super_element.events.pointer_motion,
        &workspace_ptr->element_pointer_motion_listener,
        _wlmtk_workspace_handle_element_pointer_motion);

    if (!wlmtk_container_init(&workspace_ptr->fullscreen_container)) {
        wlmtk_workspace_destroy(workspace_ptr);
        return NULL;
    }

    workspace_ptr->output_tree_ptr = bs_avltree_create(
        _wlmtk_workspace_output_extents_cmp,
        _wlmtk_workspace_output_extents_destroy);
    if (NULL == workspace_ptr->output_tree_ptr) {
        wlmtk_workspace_destroy(workspace_ptr);
        return NULL;
    }

    wlmtk_fsm_init(&workspace_ptr->fsm, pfsm_transitions, PFSMS_PASSTHROUGH);

    wlmtk_workspace_refresh_output_layout(workspace_ptr);
    return workspace_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_destroy(wlmtk_workspace_t *ws_ptr)
{
    bs_dllist_for_each(
        &ws_ptr->windows,
        _wlmtk_workspace_destroy_window_from_dlnode,
        ws_ptr);
    wlmtk_util_disconnect_listener(&ws_ptr->element_pointer_leave_listener);
    wlmtk_util_disconnect_listener(&ws_ptr->element_pointer_motion_listener);

    if (NULL != ws_ptr->output_tree_ptr) {
        bs_avltree_destroy(ws_ptr->output_tree_ptr);
        ws_ptr->output_tree_ptr = NULL;
    }

    BS_ASSERT(NULL ==
              ws_ptr->fullscreen_container.super_element.parent_container_ptr);
    wlmtk_container_fini(&ws_ptr->fullscreen_container);
    BS_ASSERT(NULL ==
              ws_ptr->window_container.super_element.parent_container_ptr);
    wlmtk_container_fini(&ws_ptr->window_container);

    if (NULL != ws_ptr->name_ptr) {
        free(ws_ptr->name_ptr);
        ws_ptr->name_ptr = NULL;
    }
    free(ws_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_set_details(
    wlmtk_workspace_t *workspace_ptr,
    int index)
{
    workspace_ptr->index = index;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_get_details(
    wlmtk_workspace_t *workspace_ptr,
    const char **name_ptr_ptr,
    int *index_ptr)
{
    *index_ptr = workspace_ptr->index;
    *name_ptr_ptr = workspace_ptr->name_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_refresh_output_layout(wlmtk_workspace_t *workspace_ptr)
{
    struct wlr_box extents;
    wlr_output_layout_get_box(
        workspace_ptr->wlr_output_layout_ptr, NULL, &extents);
    workspace_ptr->x1 = extents.x;
    workspace_ptr->y1 = extents.y;
    workspace_ptr->x2 = extents.x + extents.width;
    workspace_ptr->y2 = extents.y + extents.height;

    // Reset the extents entry for each output.
    bs_avltree_flush(workspace_ptr->output_tree_ptr);
    struct wlr_output_layout_output *wlr_output_layout_output_ptr;
    wl_list_for_each(
        wlr_output_layout_output_ptr,
        &workspace_ptr->wlr_output_layout_ptr->outputs,
        link) {

        struct wlmtk_workspace_output_extents *extents_ptr =
            wlmtk_workspace_output_extents_create(
                workspace_ptr->wlr_output_layout_ptr,
                wlr_output_layout_output_ptr->output);
        if (NULL != extents_ptr) {
            bs_avltree_insert(
                workspace_ptr->output_tree_ptr,
                extents_ptr->wlr_output_ptr,
                &extents_ptr->avlnode,
                true);
        }
    }

    bs_dllist_for_each(
        &workspace_ptr->windows,
        _wlmtk_window_reposition_window,
        workspace_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_set_maximize_extents(
    wlmtk_workspace_t *workspace_ptr,
    struct wlr_output *wlr_output_ptr,
    const struct wlr_box *extents_ptr)
{
    struct wlmtk_workspace_output_extents *e = BS_CONTAINER_OF(
        bs_avltree_lookup(workspace_ptr->output_tree_ptr, wlr_output_ptr),
        struct wlmtk_workspace_output_extents,
        avlnode);
    if (NULL == e) {
        bs_log(BS_WARNING, "Workspace %p: wlr_output %p not found",
               workspace_ptr, wlr_output_ptr);
        return;
    }

    if (wlr_box_equal(&e->usable_area, extents_ptr)) return;

    e->usable_area = *extents_ptr;

    bs_dllist_for_each(
        &workspace_ptr->windows,
        _wlmtk_window_reposition_window,
        workspace_ptr);
}

/* ------------------------------------------------------------------------- */
struct wlr_box wlmtk_workspace_get_maximize_extents(
    wlmtk_workspace_t *workspace_ptr,
    struct wlr_output *wlr_output_ptr)
{
    struct wlmtk_workspace_output_extents *output_extents_ptr;
    if (NULL == wlr_output_ptr) {
        // Pick first output that was added to the layout.
        if (wl_list_empty(&workspace_ptr->wlr_output_layout_ptr->outputs)) {
            return (struct wlr_box){};
        }
        wlr_output_ptr = BS_CONTAINER_OF(
            workspace_ptr->wlr_output_layout_ptr->outputs.next,
            struct wlr_output_layout_output,
            link)->output;
    }

    output_extents_ptr = BS_CONTAINER_OF(
        bs_avltree_lookup(workspace_ptr->output_tree_ptr, wlr_output_ptr),
        struct wlmtk_workspace_output_extents,
        avlnode);
    if (NULL == output_extents_ptr) return (struct wlr_box){};

    return output_extents_ptr->usable_area;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_confine_within(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr)
{
    // Only act if the window belongs to this workspace.
    if (workspace_ptr != wlmtk_window_get_workspace(window_ptr)) return;

    struct wlr_box box = {
        .x = workspace_ptr->x1,
        .y = workspace_ptr->y1,
        .width = workspace_ptr->x2 - workspace_ptr->x1,
        .height = workspace_ptr->y2 - workspace_ptr->y1 };

    struct wlr_box elem_box = wlmtk_element_get_dimensions_box(
        wlmtk_window_element(window_ptr));
    int x, y;
    wlmtk_element_get_position(wlmtk_window_element(window_ptr), &x, &y);

    int max_x = x - elem_box.x + elem_box.width;
    if (max_x > box.width) x -= max_x - box.width;

    int max_y = y - elem_box.y + elem_box.height;
    if (max_y > box.height) y -= max_y - box.height;

    if (x < box.x) x = box.x;
    if (y < box.y) y = box.y;

    wlmtk_workspace_set_window_position(workspace_ptr, window_ptr, x, y);
}

/* ------------------------------------------------------------------------- */
struct wlr_output_layout *wlmtk_workspace_get_wlr_output_layout(
    wlmtk_workspace_t *workspace_ptr)
{
    return workspace_ptr->wlr_output_layout_ptr;
}

/* ------------------------------------------------------------------------- */
struct wlr_box wlmtk_workspace_get_fullscreen_extents(
    wlmtk_workspace_t *workspace_ptr,
    struct wlr_output *wlr_output_ptr)
{
    struct wlmtk_workspace_output_extents *output_extents_ptr;
    if (NULL == wlr_output_ptr) {
        // Pick first output that was added to the layout.
        if (wl_list_empty(&workspace_ptr->wlr_output_layout_ptr->outputs)) {
            return (struct wlr_box){};
        }
        wlr_output_ptr = BS_CONTAINER_OF(
            workspace_ptr->wlr_output_layout_ptr->outputs.next,
            struct wlr_output_layout_output,
            link)->output;
    }

    output_extents_ptr = BS_CONTAINER_OF(
        bs_avltree_lookup(workspace_ptr->output_tree_ptr, wlr_output_ptr),
        struct wlmtk_workspace_output_extents,
        avlnode);
    if (NULL == output_extents_ptr) return (struct wlr_box){};

    return output_extents_ptr->extents;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_enable(wlmtk_workspace_t *workspace_ptr, bool enabled)
{
    if (workspace_ptr->enabled == enabled) return;

    workspace_ptr->enabled = enabled;
    if (!enabled) {
        wlmtk_workspace_activate_window(workspace_ptr, NULL);
    } else {
        wlmtk_workspace_activate_window(
            workspace_ptr,
            workspace_ptr->formerly_activated_window_ptr);
    }
}

/* ------------------------------------------------------------------------- */
bool wlmtk_workspace_enabled(wlmtk_workspace_t *workspace_ptr)
{
    return workspace_ptr->enabled;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_map_window(wlmtk_workspace_t *workspace_ptr,
                                wlmtk_window_t *window_ptr)
{
    BS_ASSERT(NULL == wlmtk_window_get_workspace(window_ptr));

    _wlmtk_workspace_place_window(workspace_ptr, window_ptr);

    wlmtk_element_set_visible(wlmtk_window_element(window_ptr), true);
    wlmtk_container_add_element(
        &workspace_ptr->window_container,
        wlmtk_window_element(window_ptr));
    bs_dllist_push_front(&workspace_ptr->windows,
                         wlmtk_dlnode_from_window(window_ptr));
    wlmtk_window_set_workspace(window_ptr, workspace_ptr);
    wlmtk_workspace_activate_window(workspace_ptr, window_ptr);

    if (NULL != workspace_ptr->desktop_ptr) {
        wl_signal_emit(
            &wlmtk_desktop_events(workspace_ptr->desktop_ptr)->window_mapped,
            window_ptr);
    }
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_unmap_window(wlmtk_workspace_t *workspace_ptr,
                                   wlmtk_window_t *window_ptr)
{
    bool need_activation = false;

    BS_ASSERT(workspace_ptr == wlmtk_window_get_workspace(window_ptr));

    if (workspace_ptr->grabbed_window_ptr == window_ptr) {
        wlmtk_fsm_event(&workspace_ptr->fsm, PFSME_RESET, NULL);
        BS_ASSERT(NULL == workspace_ptr->grabbed_window_ptr);
    }

    if (workspace_ptr->activated_window_ptr == window_ptr) {
        wlmtk_workspace_activate_window(workspace_ptr, NULL);
        need_activation = true;
    }
    if (workspace_ptr->formerly_activated_window_ptr == window_ptr) {
        workspace_ptr->formerly_activated_window_ptr = NULL;
        need_activation = true;
    }

    wlmtk_element_set_visible(wlmtk_window_element(window_ptr), false);

    if (wlmtk_window_is_fullscreen(window_ptr)) {
        wlmtk_container_remove_element(
            &workspace_ptr->fullscreen_container,
            wlmtk_window_element(window_ptr));
    } else {
        wlmtk_container_remove_element(
            &workspace_ptr->window_container,
            wlmtk_window_element(window_ptr));
    }
    bs_dllist_remove(&workspace_ptr->windows,
                     wlmtk_dlnode_from_window(window_ptr));
    wlmtk_window_set_workspace(window_ptr, NULL);
    if (NULL != workspace_ptr->desktop_ptr) {
        wl_signal_emit(
            &wlmtk_desktop_events(workspace_ptr->desktop_ptr)->window_unmapped,
            window_ptr);
    }

    if (need_activation) {
        // FIXME: What about raising?
        bs_dllist_node_t *dlnode_ptr =
            workspace_ptr->window_container.elements.head_ptr;
        if (NULL != dlnode_ptr) {
            wlmtk_element_t *element_ptr = wlmtk_element_from_dlnode(dlnode_ptr);
            wlmtk_window_t *window_ptr = wlmtk_window_from_element(element_ptr);
            wlmtk_workspace_activate_window(workspace_ptr, window_ptr);
        }
    }
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_set_window_position(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr,
    int x,
    int y)
{
    if (workspace_ptr != wlmtk_window_get_workspace(window_ptr)) return;
    wlmtk_element_set_position(wlmtk_window_element(window_ptr), x, y);
    wlmtk_window_position_changed(window_ptr);
}

/* ------------------------------------------------------------------------- */
bs_dllist_t *wlmtk_workspace_get_windows_dllist(
    wlmtk_workspace_t *workspace_ptr)
{
    return &workspace_ptr->windows;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_window_to_fullscreen(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr,
    bool fullscreen)
{
    BS_ASSERT(workspace_ptr == wlmtk_window_get_workspace(window_ptr));
    BS_ASSERT(fullscreen == wlmtk_window_is_fullscreen(window_ptr));

    if (fullscreen) {
        BS_ASSERT(
            bs_dllist_contains(
                &workspace_ptr->window_container.elements,
                wlmtk_dlnode_from_element(wlmtk_window_element(window_ptr))));

        // TODO(kaeser@gubbe.ch): Add a method to just reparent an element. The
        // current implementation will destroy, then re-create each of the
        // scene nodes.
        wlmtk_container_remove_element(
            &workspace_ptr->window_container,
            wlmtk_window_element(window_ptr));
        wlmtk_container_add_element(
            &workspace_ptr->fullscreen_container,
            wlmtk_window_element(window_ptr));
        // TODO(kaeser@gubbe.ch): Removing the element appears to not reset
        // the keyboard focus, hence the unset/set combo. Debug & fix this.
        wlmtk_workspace_activate_window(workspace_ptr, NULL);
        wlmtk_workspace_activate_window(workspace_ptr, window_ptr);

    } else {
        BS_ASSERT(
            bs_dllist_contains(
                &workspace_ptr->fullscreen_container.elements,
                wlmtk_dlnode_from_element(wlmtk_window_element(window_ptr))));

        wlmtk_container_remove_element(
            &workspace_ptr->fullscreen_container,
            wlmtk_window_element(window_ptr));
        wlmtk_container_add_element(
            &workspace_ptr->window_container,
            wlmtk_window_element(window_ptr));
        wlmtk_workspace_activate_window(workspace_ptr, NULL);
        wlmtk_workspace_activate_window(workspace_ptr, window_ptr);

        // The un-fullscreened window will come on top of the container. Also
        // reflect that in @ref wlmtk_workspace_t::windows.
        bs_dllist_remove(&workspace_ptr->windows,
                         wlmtk_dlnode_from_window(window_ptr));
        bs_dllist_push_front(&workspace_ptr->windows,
                             wlmtk_dlnode_from_window(window_ptr));
    }
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_begin_window_move(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr)
{
    BS_ASSERT(NULL != workspace_ptr);
    BS_ASSERT(workspace_ptr == wlmtk_window_get_workspace(window_ptr));
    wlmtk_fsm_event(&workspace_ptr->fsm, PFSME_BEGIN_MOVE, window_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_begin_window_resize(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr,
    uint32_t edges)
{
    BS_ASSERT(NULL != workspace_ptr);
    BS_ASSERT(workspace_ptr == wlmtk_window_get_workspace(window_ptr));
    workspace_ptr->resize_edges = edges;
    wlmtk_fsm_event(&workspace_ptr->fsm, PFSME_BEGIN_RESIZE, window_ptr);
}

/* ------------------------------------------------------------------------- */
/** Acticates `window_ptr`. Will de-activate an earlier window. */
void wlmtk_workspace_activate_window(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr)
{
    // Nothing to do.
    if (workspace_ptr->activated_window_ptr == window_ptr) return;

    if (NULL != workspace_ptr->activated_window_ptr) {
        wlmtk_window_t *w_ptr = workspace_ptr->activated_window_ptr;
        workspace_ptr->formerly_activated_window_ptr =
            workspace_ptr->activated_window_ptr;
        workspace_ptr->activated_window_ptr = NULL;
        wlmtk_window_set_activated(w_ptr, false);
    }

    if (NULL != window_ptr) {
        if (workspace_ptr->enabled) {
            workspace_ptr->activated_window_ptr = window_ptr;
            wlmtk_window_set_activated(window_ptr, true);
        }
        workspace_ptr->formerly_activated_window_ptr = window_ptr;
    }
}

/* ------------------------------------------------------------------------- */
wlmtk_window_t *wlmtk_workspace_get_activated_window(
    wlmtk_workspace_t *workspace_ptr)
{
    return workspace_ptr->activated_window_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_activate_previous_window(
    wlmtk_workspace_t *workspace_ptr)
{
    bs_dllist_node_t *dlnode_ptr = NULL;
    if (NULL != workspace_ptr->activated_window_ptr) {
        dlnode_ptr = wlmtk_dlnode_from_window(
            workspace_ptr->activated_window_ptr);
        dlnode_ptr = dlnode_ptr->prev_ptr;
    }
    if (NULL == dlnode_ptr) {
        dlnode_ptr = workspace_ptr->windows.tail_ptr;
    }

    if (NULL == dlnode_ptr) return;

    wlmtk_workspace_activate_window(
        workspace_ptr, wlmtk_window_from_dlnode(dlnode_ptr));
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_activate_next_window(
    wlmtk_workspace_t *workspace_ptr)
{
    bs_dllist_node_t *dlnode_ptr = NULL;
    if (NULL != workspace_ptr->activated_window_ptr) {
        dlnode_ptr = wlmtk_dlnode_from_window(
            workspace_ptr->activated_window_ptr);
        dlnode_ptr = dlnode_ptr->next_ptr;
    }
    if (NULL == dlnode_ptr) {
        dlnode_ptr = workspace_ptr->windows.head_ptr;
    }

    if (NULL == dlnode_ptr) return;

    wlmtk_workspace_activate_window(
        workspace_ptr, wlmtk_window_from_dlnode(dlnode_ptr));
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_raise_window(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr)
{
    BS_ASSERT(workspace_ptr == wlmtk_window_get_workspace(window_ptr));

    // No raising if this window isn't int the window container, eg. when
    // being full-screen.
    if (wlmtk_window_element(window_ptr)->parent_container_ptr !=
        &workspace_ptr->window_container) return;

    bs_dllist_remove(&workspace_ptr->windows,
                     wlmtk_dlnode_from_window(window_ptr));
    bs_dllist_push_front(&workspace_ptr->windows,
                         wlmtk_dlnode_from_window(window_ptr));
    wlmtk_container_raise_element_to_top(&workspace_ptr->window_container,
                                         wlmtk_window_element(window_ptr));
}

/* ------------------------------------------------------------------------- */
wlmtk_element_t *wlmtk_workspace_window_element(wlmtk_workspace_t *workspace_ptr)
{
    return &workspace_ptr->window_container.super_element;
}

/* ------------------------------------------------------------------------- */
wlmtk_element_t *wlmtk_workspace_fullscreen_element(
    wlmtk_workspace_t *workspace_ptr)
{
    return &workspace_ptr->fullscreen_container.super_element;
}

/* ------------------------------------------------------------------------- */
wlmtk_desktop_t *wlmtk_workspace_get_desktop(wlmtk_workspace_t *workspace_ptr)
{
    return workspace_ptr->desktop_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_set_desktop(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_desktop_t *desktop_ptr)
{
    workspace_ptr->desktop_ptr = desktop_ptr;
}

/* ------------------------------------------------------------------------- */
bs_dllist_node_t *wlmtk_dlnode_from_workspace(
    wlmtk_workspace_t *workspace_ptr)
{
    return &workspace_ptr->dlnode;
}

/* ------------------------------------------------------------------------- */
wlmtk_workspace_t *wlmtk_workspace_from_dlnode(
    bs_dllist_node_t *dlnode_ptr)
{
    if (NULL == dlnode_ptr) return NULL;
    return BS_CONTAINER_OF(dlnode_ptr, wlmtk_workspace_t, dlnode);
}

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/** Virtual destructor, wraps to our dtor. */
void _wlmtk_workspace_window_element_destroy(wlmtk_element_t *element_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        element_ptr, wlmtk_workspace_t, window_container.super_element);
    wlmtk_workspace_destroy(workspace_ptr);
}

/* ------------------------------------------------------------------------- */
/** Returns the workspace area. */
void _wlmtk_workspace_window_element_get_dimensions(
    wlmtk_element_t *element_ptr,
    int *left_ptr,
    int *top_ptr,
    int *right_ptr,
    int *bottom_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        element_ptr, wlmtk_workspace_t, window_container.super_element);

    if (NULL != left_ptr) *left_ptr = workspace_ptr->x1;
    if (NULL != top_ptr) *top_ptr = workspace_ptr->y1;
    if (NULL != right_ptr) *right_ptr = workspace_ptr->x2;
    if (NULL != bottom_ptr) *bottom_ptr = workspace_ptr->y2;
}

/* ------------------------------------------------------------------------- */
/**
 * Whether pointer motion is accepted to the workspace.
 *
 * If there is an ongoing move or resize operation, the workspace will grab
 * the pointer, and respond `true` to all calls, until the move or resize
 * resets.
 *
 * @param element_ptr
 * @param motion_event_ptr
 *
 * @return Whether a pointer motion is accepted.
 */
bool _wlmtk_workspace_window_element_pointer_accepts_motion(
    wlmtk_element_t *element_ptr,
    wlmtk_pointer_motion_event_t *motion_event_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        element_ptr, wlmtk_workspace_t, window_container.super_element);

    if (NULL != workspace_ptr->grabbed_window_ptr) return true;
    return workspace_ptr->orig_window_super_element_vmt.pointer_accepts_motion(
        element_ptr, motion_event_ptr);
}

/* ------------------------------------------------------------------------- */
/**
 * Grab cancelled: Reset motion or resize operation.
 *
 * @param element_ptr
 */
void _wlmtk_workspace_window_element_pointer_grab_cancel(
    wlmtk_element_t *element_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        element_ptr, wlmtk_workspace_t, window_container.super_element);
    wlmtk_fsm_event(&workspace_ptr->fsm, PFSME_RESET, NULL);
    workspace_ptr->orig_window_super_element_vmt.pointer_grab_cancel(
        element_ptr);
}

/* ------------------------------------------------------------------------- */
/**
 * Extends wlmtk_container_t::pointer_button.
 *
 * @param element_ptr
 * @param button_event_ptr
 *
 * @return Whether the button event was consumed.
 */
bool _wlmtk_workspace_window_element_pointer_button(
    wlmtk_element_t *element_ptr,
    const wlmtk_button_event_t *button_event_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        element_ptr, wlmtk_workspace_t, window_container.super_element);

    // TODO(kaeser@gubbe.ch): We should retract as to which event had triggered
    // the move, and then figure out the exit condition (button up? key? ...)
    // from there.
    // See xdg_toplevel::move doc at https://wayland.app/protocols/xdg-shell.
    if (button_event_ptr->button == BTN_LEFT &&
        button_event_ptr->type == WLMTK_BUTTON_UP) {
        wlmtk_fsm_event(&workspace_ptr->fsm, PFSME_RELEASED, NULL);
    }

    return workspace_ptr->orig_window_super_element_vmt.pointer_button(
        element_ptr, button_event_ptr);
}

/* ------------------------------------------------------------------------- */
/** Handles @ref wlmtk_element_events_t::pointer_leave. Reset state machine. */
void _wlmtk_workspace_handle_element_pointer_leave(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmtk_workspace_t, element_pointer_leave_listener);
    wlmtk_fsm_event(&workspace_ptr->fsm, PFSME_RESET, NULL);
}

/* ------------------------------------------------------------------------- */
/** @ref wlmtk_element_events_t::pointer_motion. Feeds into state machine. */
void _wlmtk_workspace_handle_element_pointer_motion(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmtk_workspace_t, element_pointer_motion_listener);
    wlmtk_fsm_event(&workspace_ptr->fsm, PFSME_MOTION, NULL);
}

/* ------------------------------------------------------------------------- */
/** Repositions the window. To be called when output layout changes. */
void _wlmtk_window_reposition_window(
    bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr)
{
    wlmtk_window_t *window_ptr = wlmtk_window_from_dlnode(dlnode_ptr);
    wlmtk_workspace_t *workspace_ptr = ud_ptr;

    // No re-positioning if extents are zero.
    if (workspace_ptr->x1 >= workspace_ptr->x2 ||
        workspace_ptr->y1 >= workspace_ptr->y2) {
        return;
    }

    // Fullscreen window? Re-position it. We commit right away, to re-position
    // the element.
    if (wlmtk_window_is_fullscreen(window_ptr)) {
        wlmtk_window_request_fullscreen(window_ptr, true);
        struct wlr_box fsbox = wlmtk_workspace_get_fullscreen_extents(
            workspace_ptr,
            wlmtk_window_get_wlr_output(window_ptr));
        wlmtk_workspace_set_window_position(
            workspace_ptr, window_ptr, fsbox.x, fsbox.y);
        return;
    }

    // Maximized window? Re-request maximized, will polll the size.
    if (wlmtk_window_is_maximized(window_ptr)) {
        wlmtk_window_request_maximized(window_ptr, true);
        struct wlr_box box = wlmtk_workspace_get_maximize_extents(
            workspace_ptr,
            wlmtk_window_get_wlr_output(window_ptr));
        wlmtk_workspace_set_window_position(
            workspace_ptr, window_ptr, box.x, box.y);
        return;
    }

    // Otherwise: See if the window dimensions (still) intersect. If yes: OK.
    struct wlr_box wbox = wlmtk_window_get_bounding_box(window_ptr);
    if (wlr_output_layout_intersects(
            workspace_ptr->wlr_output_layout_ptr, NULL, &wbox)) return;

    // Otherwise: Re-position.
    double closest_x, closest_y;
    wlr_output_layout_closest_point(
        workspace_ptr->wlr_output_layout_ptr,
        NULL,  // reference.
        wbox.x + wbox.width / 2.0, wbox.y + wbox.height / 2.0,
        &closest_x, &closest_y);

    // May return NULL, but that's handled by wlr_output_layout_get_box().
    struct wlr_output *closest_wlr_output_ptr = wlr_output_layout_output_at(
        workspace_ptr->wlr_output_layout_ptr, closest_x, closest_y);
    struct wlr_box output_box;
    wlr_output_layout_get_box(
        workspace_ptr->wlr_output_layout_ptr,
        closest_wlr_output_ptr,
        &output_box);
    if (wlr_box_empty(&output_box)) {
        bs_log(BS_WARNING, "No nearby output found to re-position window %p",
               window_ptr);
        return;
    }

    wlmtk_workspace_set_window_position(
        workspace_ptr, window_ptr, output_box.x, output_box.y);
    wlmtk_window_request_size(window_ptr, &wbox);
}

/* ------------------------------------------------------------------------- */
/** Iterator for `bs_dllist_any`: Does window at `dlnode_ptr` overlap? */
bool _wlmtk_workspace_window_overlaps(
    bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr)
{
    struct wlr_box *window_box_ptr = ud_ptr;

    wlmtk_window_t *iter_window_ptr = wlmtk_window_from_dlnode(dlnode_ptr);
    struct wlr_box iter_box = wlmtk_window_get_bounding_box(iter_window_ptr);

    struct wlr_box intersection_box;
    return wlr_box_intersection(&intersection_box, window_box_ptr, &iter_box);
}

/* ------------------------------------------------------------------------- */
/**
 * Window placement: Finds a place for the window.
 *
 * Looks for a non-overlapping space at the current position of `window_ptr`,
 * and then for tiles right or below it. If none is found, build a stacking
 * order, at @ref _wlmtk_workspace_placement_step pixels apart.
 *
 * @param workspace_ptr
 * @param window_ptr
 */
void _wlmtk_workspace_place_window(wlmtk_workspace_t *workspace_ptr,
                                   wlmtk_window_t *window_ptr)
{
    wlmtk_workspace_confine_within(workspace_ptr, window_ptr);
    struct wlr_box wbox = wlmtk_window_get_bounding_box(window_ptr);
    if (0 >= wbox.width || 0 >= wbox.height) return;

    struct wlr_box extents = wlmtk_workspace_get_maximize_extents(
        workspace_ptr, wlmtk_window_get_wlr_output(window_ptr));

    int x = wbox.x;
    for (; wbox.y + 1 < extents.height; wbox.y += wbox.height) {
        for (wbox.x = x; wbox.x + 1 < extents.width; wbox.x += wbox.width) {
            if (!wlr_box_contains_box(&extents, &wbox)) continue;
            if (!bs_dllist_any(&workspace_ptr->windows,
                               _wlmtk_workspace_window_overlaps,
                               &wbox)) {
                wlmtk_element_set_position(
                    wlmtk_window_element(window_ptr), wbox.x, wbox.y);
                wlmtk_window_position_changed(window_ptr);
                return;
            }
        }
    }

    const unsigned n = _wlmtk_workspace_placement_step;
    unsigned max_steps = BS_MAX(
        1u, BS_MIN(extents.width / n - 2, extents.height / n - 2));
    unsigned steps = workspace_ptr->position_counter++ % max_steps + 1;
    wlmtk_element_set_position(
        wlmtk_window_element(window_ptr),
        steps * n, steps * n);
}

/* ------------------------------------------------------------------------- */
/** Initiates a move. */
bool pfsm_move_begin(wlmtk_fsm_t *fsm_ptr, void *ud_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        fsm_ptr, wlmtk_workspace_t, fsm);

    workspace_ptr->grabbed_window_ptr = ud_ptr;
    workspace_ptr->motion_x =
        workspace_ptr->window_container.super_element.last_pointer_motion_event.x;
    workspace_ptr->motion_y =
        workspace_ptr->window_container.super_element.last_pointer_motion_event.y;

    wlmtk_element_get_position(
        wlmtk_window_element(workspace_ptr->grabbed_window_ptr),
        &workspace_ptr->initial_x,
        &workspace_ptr->initial_y);

    // TODO(kaeser@gubbe.ch): When in move mode, set (and keep) a corresponding
    // cursor image.

    wlmtk_element_t *e = wlmtk_workspace_window_element(workspace_ptr);
    if (NULL != e->parent_container_ptr) {
        wlmtk_container_pointer_grab(e->parent_container_ptr, e);
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/** Handles motion during a move. */
bool pfsm_move_motion(wlmtk_fsm_t *fsm_ptr, __UNUSED__ void *ud_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        fsm_ptr, wlmtk_workspace_t, fsm);

    double rel_x =
        workspace_ptr->window_container.super_element.last_pointer_motion_event.x -
        workspace_ptr->motion_x;
    double rel_y =
        workspace_ptr->window_container.super_element.last_pointer_motion_event.y -
        workspace_ptr->motion_y;

    wlmtk_workspace_set_window_position(
        workspace_ptr,
        workspace_ptr->grabbed_window_ptr,
        workspace_ptr->initial_x + rel_x,
        workspace_ptr->initial_y + rel_y);

    return true;
}

/* ------------------------------------------------------------------------- */
/** Initiates a resize. */
bool pfsm_resize_begin(wlmtk_fsm_t *fsm_ptr, void *ud_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        fsm_ptr, wlmtk_workspace_t, fsm);

    workspace_ptr->grabbed_window_ptr = ud_ptr;
    workspace_ptr->motion_x =
        workspace_ptr->window_container.super_element.last_pointer_motion_event.x;
    workspace_ptr->motion_y =
        workspace_ptr->window_container.super_element.last_pointer_motion_event.y;

    wlmtk_element_get_position(
        wlmtk_window_element(workspace_ptr->grabbed_window_ptr),
        &workspace_ptr->initial_x,
        &workspace_ptr->initial_y);

    struct wlr_box box = wlmtk_window_get_size(
        workspace_ptr->grabbed_window_ptr);
    workspace_ptr->initial_width = box.width;
    workspace_ptr->initial_height = box.height;

    wlmtk_window_set_resize_edges(
        workspace_ptr->grabbed_window_ptr,
        workspace_ptr->resize_edges);

    wlmtk_element_t *e = wlmtk_workspace_window_element(workspace_ptr);
    if (NULL != e->parent_container_ptr) {
        wlmtk_container_pointer_grab(e->parent_container_ptr, e);
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/** Handles motion during a resize. */
bool pfsm_resize_motion(wlmtk_fsm_t *fsm_ptr, __UNUSED__ void *ud_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        fsm_ptr, wlmtk_workspace_t, fsm);

    double rel_x =
        workspace_ptr->window_container.super_element.last_pointer_motion_event.x -
        workspace_ptr->motion_x;
    double rel_y =
        workspace_ptr->window_container.super_element.last_pointer_motion_event.y -
        workspace_ptr->motion_y;

    // Update new boundaries by the relative movement.
    int top = workspace_ptr->initial_y;
    int bottom = workspace_ptr->initial_y + workspace_ptr->initial_height;
    if (workspace_ptr->resize_edges & WLR_EDGE_TOP) {
        top += rel_y;
        if (top >= bottom) top = bottom - 1;
    } else if (workspace_ptr->resize_edges & WLR_EDGE_BOTTOM) {
        bottom += rel_y;
        if (bottom <= top) bottom = top + 1;
    }

    int left = workspace_ptr->initial_x;
    int right = workspace_ptr->initial_x + workspace_ptr->initial_width;
    if (workspace_ptr->resize_edges & WLR_EDGE_LEFT) {
        left += rel_x;
        if (left >= right) left = right - 1 ;
    } else if (workspace_ptr->resize_edges & WLR_EDGE_RIGHT) {
        right += rel_x;
        if (right <= left) right = left + 1;
    }

    struct wlr_box box = {
        .width = right - left, .height = bottom - top
    };
    wlmtk_window_request_size(
        workspace_ptr->grabbed_window_ptr, &box);
    return true;
}

/* ------------------------------------------------------------------------- */
/** Resets the state machine. */
bool pfsm_reset(wlmtk_fsm_t *fsm_ptr, __UNUSED__ void *ud_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        fsm_ptr, wlmtk_workspace_t, fsm);

    wlmtk_window_set_resize_edges(workspace_ptr->grabbed_window_ptr, 0);

    workspace_ptr->grabbed_window_ptr = NULL;
    wlmtk_element_t *e = wlmtk_workspace_window_element(workspace_ptr);
    if (NULL != e->parent_container_ptr) {
        wlmtk_container_pointer_grab_release(e->parent_container_ptr, e);
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/** Iterator for `bs_dllist_for_each`: Destroys window at `node_ptr`. */
void _wlmtk_workspace_destroy_window_from_dlnode(
    bs_dllist_node_t *node_ptr, void *ud_ptr)
{
    wlmtk_window_t *window_ptr = wlmtk_window_from_dlnode(node_ptr);
    wlmtk_workspace_t *workspace_ptr = ud_ptr;
    wlmtk_workspace_unmap_window(workspace_ptr, window_ptr);
}

/* ------------------------------------------------------------------------- */
/** Creates output extents information. */
struct wlmtk_workspace_output_extents *wlmtk_workspace_output_extents_create(
    struct wlr_output_layout *wlr_output_layout_ptr,
    struct wlr_output *wlr_output_ptr)
{
    struct wlmtk_workspace_output_extents *e = logged_calloc(1, sizeof(*e));
    if (NULL == e) return NULL;
    e->wlr_output_ptr = wlr_output_ptr;

    // Get extents for fullscreen. Also store this as usable; this will be
    // overridden by @ref wlmtk_workspace_set_maximize_extents.
    wlr_output_layout_get_box(
        wlr_output_layout_ptr,
        wlr_output_ptr,
        &e->extents);
    e->usable_area = e->extents;
    return e;
}

/* ------------------------------------------------------------------------- */
/** Comparator, using @ref wlmtk_workspace_output_extents::wlr_output_ptr. */
int _wlmtk_workspace_output_extents_cmp(
    const bs_avltree_node_t *node_ptr,
    const void *key_ptr)
{
    struct wlmtk_workspace_output_extents *e = BS_CONTAINER_OF(
        node_ptr, struct wlmtk_workspace_output_extents, avlnode);
    return bs_avltree_cmp_ptr(e->wlr_output_ptr, key_ptr);
}

/* ------------------------------------------------------------------------- */
/** Destroys the output extents structure. */
void _wlmtk_workspace_output_extents_destroy(bs_avltree_node_t *node_ptr)
{
    struct wlmtk_workspace_output_extents *e = BS_CONTAINER_OF(
        node_ptr, struct wlmtk_workspace_output_extents, avlnode);
    e->wlr_output_ptr = NULL;
    e->extents = (struct wlr_box){};
    e->usable_area = (struct wlr_box){};
    free(e);
}

/* == Unit tests =========================================================== */

static void test_create_destroy(bs_test_t *test_ptr);
static void test_map_unmap(bs_test_t *test_ptr);
static void test_move(bs_test_t *test_ptr);
static void test_unmap_during_move(bs_test_t *test_ptr);
static void test_resize(bs_test_t *test_ptr);
static void test_enable(bs_test_t *test_ptr);
static void test_activate(bs_test_t *test_ptr);
static void test_activate_cycling(bs_test_t *test_ptr);
static void test_multi_output_extents(bs_test_t *test_ptr);
static void test_multi_output_reposition(bs_test_t *test_ptr);
static void test_window_position(bs_test_t *test_ptr);
static void test_reposition(bs_test_t *test_ptr);

static void *_wlmtk_workspace_test_setup(void);
static void _wlmtk_workspace_test_teardown(void *setup_context_ptr);
static void _wlmtk_workspace_test_unmap_and_destroy_window(
    bs_dllist_node_t *dlnode_ptr, void *ud_ptr);

/** Test cases */
static const bs_test_case_t _wlmtk_workspace_test_cases[] = {
    { 1, "create_destroy", test_create_destroy },
    { 1, "map_unmap", test_map_unmap },
    { 1, "move", test_move },
    { 1, "unmap_during_move", test_unmap_during_move },
    { 1, "resize", test_resize },
    { 1, "enable", test_enable } ,
    { 1, "activate", test_activate },
    { 1, "activate_cycling", test_activate_cycling },
    { 1, "multi_output_extents", test_multi_output_extents },
    { 1, "multi_output_reposition", test_multi_output_reposition },
    { 1, "window_position", test_window_position },
    { 1, "reposition", test_reposition },
    BS_TEST_CASE_SENTINEL()
};

/** Tile style used in tests. */
static const struct wlmtk_tile_style _wlmtk_workspace_test_tile_style = {
    .size = 64
};

/** Context for workspace tests. */
struct _wlmtk_workspace_test_context {
    /** Display. */
    struct wl_display         *wl_display_ptr;
    /** The output layout. */
    struct wlr_output_layout  *wlr_output_layout_ptr;
    /** Workspace for the output layout. */
    wlmtk_workspace_t         *workspace_ptr;
};

const bs_test_set_t wlmtk_workspace_test_set = BS_TEST_SET_CONTEXT(
    true, "workspace", _wlmtk_workspace_test_cases,
    _wlmtk_workspace_test_setup, _wlmtk_workspace_test_teardown);

/* ------------------------------------------------------------------------- */
/** Context setup for workspace tests. */
void *_wlmtk_workspace_test_setup(void)
{
    struct _wlmtk_workspace_test_context *c_ptr = calloc(1, sizeof(*c_ptr));
    if (NULL == c_ptr) return NULL;

    c_ptr->wl_display_ptr = wl_display_create();
    if (NULL == c_ptr->wl_display_ptr) goto error;

    c_ptr->wlr_output_layout_ptr = wlr_output_layout_create(
        c_ptr->wl_display_ptr);
    if (NULL == c_ptr->wlr_output_layout_ptr) goto error;

    c_ptr->workspace_ptr = wlmtk_workspace_create(
        c_ptr->wlr_output_layout_ptr,
        "t",
        &_wlmtk_workspace_test_tile_style);
    if (NULL == c_ptr->workspace_ptr) goto error;

    return c_ptr;

error:
    _wlmtk_workspace_test_teardown(c_ptr);
    return NULL;
}

/* ------------------------------------------------------------------------- */
/** Context teardown for workspace tests. */
void _wlmtk_workspace_test_teardown(void *setup_context_ptr)
{
    struct _wlmtk_workspace_test_context *c_ptr = setup_context_ptr;

    if (NULL != c_ptr->workspace_ptr) {
        bs_dllist_for_each(
            &c_ptr->workspace_ptr->windows,
            _wlmtk_workspace_test_unmap_and_destroy_window,
            c_ptr->workspace_ptr);
        wlmtk_workspace_destroy(c_ptr->workspace_ptr);
    }

    if (NULL != c_ptr->wlr_output_layout_ptr) {
        wlr_output_layout_destroy(c_ptr->wlr_output_layout_ptr);
    }
    if (NULL != c_ptr->wl_display_ptr) {
        wl_display_destroy(c_ptr->wl_display_ptr);
    }
    free(c_ptr);
}

/* ------------------------------------------------------------------------- */
/** Iterator for `bs_dllist_for_each`: Unmaps and destroys any window. */
void _wlmtk_workspace_test_unmap_and_destroy_window(
    bs_dllist_node_t *dlnode_ptr, void *ud_ptr)
{
    wlmtk_window_t *window_ptr = wlmtk_window_from_dlnode(dlnode_ptr);
    wlmtk_workspace_t *workspace_ptr = ud_ptr;

    wlmtk_workspace_unmap_window(workspace_ptr, window_ptr);
    wlmtk_window_destroy(window_ptr);
}

/* ------------------------------------------------------------------------- */
/** Exercises workspace create & destroy methods. */
void test_create_destroy(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 100, .height = 200, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, -10, -20);

    wlmtk_workspace_t *workspace_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, workspace_ptr);
    struct wlr_box box = { .x = -10, .y = -20, .width = 36, .height = 136 };
    wlmtk_workspace_set_maximize_extents(workspace_ptr, &output, &box);

    BS_TEST_VERIFY_EQ(
        test_ptr,
        wlr_output_layout_ptr,
        wlmtk_workspace_get_wlr_output_layout(workspace_ptr));

    box = (struct wlr_box){ .x = -10, .y = -20, .width = 100, .height = 200 };
    workspace_ptr->x1 = -10;
    workspace_ptr->y1 = -20;
    workspace_ptr->x2 = 90;
    workspace_ptr->y2 = 180;

    box = wlmtk_workspace_get_maximize_extents(workspace_ptr, NULL);
    BS_TEST_VERIFY_EQ(test_ptr, -10, box.x);
    BS_TEST_VERIFY_EQ(test_ptr, -20, box.y);
    BS_TEST_VERIFY_EQ(test_ptr, 36, box.width);
    BS_TEST_VERIFY_EQ(test_ptr, 136, box.height);

    box = wlmtk_workspace_get_fullscreen_extents(workspace_ptr, NULL);
    BS_TEST_VERIFY_EQ(test_ptr, -10, box.x);
    BS_TEST_VERIFY_EQ(test_ptr, -20, box.y);
    BS_TEST_VERIFY_EQ(test_ptr, 100, box.width);
    BS_TEST_VERIFY_EQ(test_ptr, 200, box.height);

    const char *name_ptr;
    int index;
    wlmtk_workspace_set_details(workspace_ptr, 42);
    wlmtk_workspace_get_details(workspace_ptr, &name_ptr, &index);
    BS_TEST_VERIFY_STREQ(test_ptr, "t", name_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, 42, index);

    wlmtk_workspace_destroy(workspace_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Verifies that mapping and unmapping windows works. */
void test_map_unmap(bs_test_t *test_ptr)
{
    struct wlr_scene *wlr_scene_ptr = wlr_scene_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_scene_ptr);
    struct wl_display *wl_display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wl_display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(wl_display_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 20, 10);
    struct wlmtk_desktop_style ds = {};
    wlmtk_desktop_t *desktop_ptr = wlmtk_desktop_create(
        wlr_scene_ptr, &ds, wlr_output_layout_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, desktop_ptr);
    wlmtk_workspace_t *workspace_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "test", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, workspace_ptr);
    wlmtk_desktop_add_workspace(desktop_ptr, workspace_ptr);

    wlmtk_util_test_listener_t mapped, unmapped;
    wlmtk_util_connect_test_listener(
        &wlmtk_desktop_events(desktop_ptr)->window_mapped, &mapped);
    wlmtk_util_connect_test_listener(
        &wlmtk_desktop_events(desktop_ptr)->window_unmapped, &unmapped);

    bs_dllist_t *wdl_ptr = wlmtk_workspace_get_windows_dllist(workspace_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, 0, bs_dllist_size(wdl_ptr));

    wlmtk_window_t *w = wlmtk_test_window_create(NULL);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w);

    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_element(w)->visible);
    wlmtk_workspace_map_window(workspace_ptr, w);
    BS_TEST_VERIFY_NEQ(
        test_ptr, NULL, wlmtk_window_element(w)->wlr_scene_node_ptr);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_element(w)->visible);
    BS_TEST_VERIFY_EQ(test_ptr, 1, bs_dllist_size(wdl_ptr));
    BS_TEST_VERIFY_EQ(test_ptr, 1, mapped.calls);
    BS_TEST_VERIFY_EQ(test_ptr, w, mapped.last_data_ptr);

    int x, y;
    wlmtk_element_get_position(wlmtk_window_element(w), &x, &y);
    BS_TEST_VERIFY_EQ(test_ptr, 0, x);
    BS_TEST_VERIFY_EQ(test_ptr, 0, y);

    wlmtk_workspace_unmap_window(workspace_ptr, w);
    BS_TEST_VERIFY_EQ(
        test_ptr, NULL, wlmtk_window_element(w)->wlr_scene_node_ptr);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_element(w)->visible);
    BS_TEST_VERIFY_EQ(test_ptr, 0, bs_dllist_size(wdl_ptr));
    BS_TEST_VERIFY_EQ(test_ptr, 1, unmapped.calls);
    BS_TEST_VERIFY_EQ(test_ptr, w, mapped.last_data_ptr);

    wlmtk_util_disconnect_test_listener(&mapped);
    wlmtk_util_disconnect_test_listener(&unmapped);
    wlmtk_window_destroy(w);
    wlmtk_desktop_remove_workspace(desktop_ptr, workspace_ptr);
    wlmtk_workspace_destroy(workspace_ptr);
    wlmtk_desktop_destroy(desktop_ptr);
    wl_display_destroy(wl_display_ptr);
    wlr_scene_node_destroy(&wlr_scene_ptr->tree.node);
}

/* ------------------------------------------------------------------------- */
/** Tests moving a window. */
void test_move(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 0, 0);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_element_set_visible(wlmtk_workspace_window_element(ws_ptr), true);

    wlmtk_fake_element_t *fe_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe_ptr);
    wlmtk_fake_element_set_dimensions(fe_ptr, 10, 2);
    wlmtk_window_t *w = wlmtk_test_window_create(&fe_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w);
    wlmtk_workspace_map_window(ws_ptr, w);
    BS_TEST_VERIFY_EQ(test_ptr, 0, wlmtk_window_element(w)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 0, wlmtk_window_element(w)->y);

    wlmtk_pointer_motion_event_t mev = { .x = 0, .y = 0 };
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_motion(wlmtk_workspace_window_element(ws_ptr), &mev));

    // Starts a move for the window. Will move it...
    wlmtk_workspace_begin_window_move(ws_ptr, w);
    mev = (wlmtk_pointer_motion_event_t){ .x = 1, .y = 2 };
    wlmtk_element_pointer_motion(wlmtk_workspace_window_element(ws_ptr), &mev);
    BS_TEST_VERIFY_EQ(test_ptr, 1, wlmtk_window_element(w)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 2, wlmtk_window_element(w)->y);

    // Releases the button. Should end the move.
    wlmtk_button_event_t button_event = {
        .button = BTN_LEFT,
        .type = WLMTK_BUTTON_UP,
        .time_msec = 44,
    };
    wlmtk_element_pointer_button(
        wlmtk_workspace_window_element(ws_ptr),
        &button_event);
    BS_TEST_VERIFY_EQ(test_ptr, NULL, ws_ptr->grabbed_window_ptr);

    // More motion, no longer updates the position.
    mev = (wlmtk_pointer_motion_event_t){ .x = 3, .y = 4 };
    wlmtk_element_pointer_motion(wlmtk_workspace_window_element(ws_ptr), &mev);
    BS_TEST_VERIFY_EQ(test_ptr, 1, wlmtk_window_element(w)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 2, wlmtk_window_element(w)->y);

    wlmtk_workspace_destroy(ws_ptr);
    wl_display_destroy(display_ptr);

    wlmtk_window_destroy(w);
    wlmtk_element_destroy(&fe_ptr->element);
}

/* ------------------------------------------------------------------------- */
/** Tests moving a window that unmaps during the move. */
void test_unmap_during_move(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 0, 0);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_element_set_visible(wlmtk_workspace_window_element(ws_ptr), true);

    wlmtk_fake_element_t *fe_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe_ptr);
    wlmtk_fake_element_set_dimensions(fe_ptr, 40, 20);
    wlmtk_window_t *w = wlmtk_test_window_create(&fe_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w);
    wlmtk_workspace_map_window(ws_ptr, w);
    BS_TEST_VERIFY_EQ(test_ptr, 0, wlmtk_window_element(w)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 0, wlmtk_window_element(w)->y);

    wlmtk_pointer_motion_event_t mev = { .x = 0, .y = 0 };
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_motion(
            wlmtk_workspace_window_element(ws_ptr), &mev));

    // Starts a move for the window. Will move it...
    wlmtk_workspace_begin_window_move(ws_ptr, w);
    mev = (wlmtk_pointer_motion_event_t){ .x = 1, .y = 2 };
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_motion(
            wlmtk_workspace_window_element(ws_ptr), &mev));
    BS_TEST_VERIFY_EQ(test_ptr, 1, wlmtk_window_element(w)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 2, wlmtk_window_element(w)->y);

    wlmtk_workspace_unmap_window(ws_ptr, w);
    BS_TEST_VERIFY_EQ(test_ptr, NULL, ws_ptr->grabbed_window_ptr);

    // More motion, no longer updates the position.
    mev = (wlmtk_pointer_motion_event_t){ .x = 3, .y = 4 };
    BS_TEST_VERIFY_FALSE(
        test_ptr,
        wlmtk_element_pointer_motion(
            wlmtk_workspace_window_element(ws_ptr), &mev));
    BS_TEST_VERIFY_EQ(test_ptr, 1, wlmtk_window_element(w)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 2, wlmtk_window_element(w)->y);

    // More motion, no longer updates the position.
    BS_TEST_VERIFY_FALSE(
        test_ptr,
        wlmtk_element_pointer_motion(
            wlmtk_workspace_window_element(ws_ptr), &mev));
    BS_TEST_VERIFY_EQ(test_ptr, 1, wlmtk_window_element(w)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 2, wlmtk_window_element(w)->y);

    wlmtk_window_destroy(w);
    wlmtk_element_destroy(&fe_ptr->element);
    wlmtk_workspace_destroy(ws_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests resizing a window. */
void test_resize(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 0, 0);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_element_set_visible(wlmtk_workspace_window_element(ws_ptr), true);

    wlmtk_fake_element_t *fe_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe_ptr);
    wlmtk_fake_element_set_dimensions(fe_ptr, 40, 20);
    wlmtk_window_t *w = wlmtk_test_window_create(&fe_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w);
    wlmtk_workspace_map_window(ws_ptr, w);
    BS_TEST_VERIFY_EQ(test_ptr, 0, wlmtk_window_element(w)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 0, wlmtk_window_element(w)->y);
    wlmtk_util_test_listener_t l;
    wlmtk_util_connect_test_listener(
        &wlmtk_window_events(w)->request_size, &l);

    wlmtk_pointer_motion_event_t mev = { .x = 0, .y = 0 };
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_motion(
            wlmtk_workspace_window_element(ws_ptr),  &mev));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 0, 0, 40, 20,
        wlmtk_element_get_dimensions_box(wlmtk_window_element(w)));

    // Starts a resize for the window. Must call the listener.
    wlmtk_workspace_begin_window_resize(ws_ptr, w, WLR_EDGE_TOP|WLR_EDGE_LEFT);
    mev = (wlmtk_pointer_motion_event_t){ .x = 1, .y = 2 };
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_motion(
            wlmtk_workspace_window_element(ws_ptr), &mev));
    BS_TEST_VERIFY_EQ(test_ptr, 1, l.calls);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 0, 0, 40, 20,
        wlmtk_element_get_dimensions_box(wlmtk_window_element(w)));

    // Now, apply the dimension.
    wlmtk_fake_element_set_dimensions(fe_ptr, 39, 18);
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        ws_ptr->window_container.layout_invalidated);
    wlmtk_element_layout(wlmtk_workspace_window_element(ws_ptr));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 0, 0, 39, 18,
        wlmtk_element_get_dimensions_box(wlmtk_window_element(w)));
    int x, y;
    wlmtk_element_get_position(wlmtk_window_element(w), &x, &y);
    BS_TEST_VERIFY_EQ(test_ptr, 1, x);
    BS_TEST_VERIFY_EQ(test_ptr, 2, y);

    // Releases the button. Should end the move.
    wlmtk_button_event_t button_event = {
        .button = BTN_LEFT,
        .type = WLMTK_BUTTON_UP,
        .time_msec = 44,
    };
    wlmtk_element_pointer_button(
        wlmtk_workspace_window_element(ws_ptr),
        &button_event);
    BS_TEST_VERIFY_EQ(test_ptr, NULL, ws_ptr->grabbed_window_ptr);

    wlmtk_workspace_unmap_window(ws_ptr, w);
    wlmtk_window_destroy(w);
    wlmtk_element_destroy(&fe_ptr->element);
    wlmtk_workspace_destroy(ws_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests enabling or disabling the workspace. */
void test_enable(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 0, 0);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_workspace_enable(ws_ptr, false);

    // Map while disabled: Not activated.
    wlmtk_window_t *w1 = wlmtk_test_window_create(NULL);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w1);
    wlmtk_workspace_map_window(ws_ptr, w1);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w1));

    // Enable: Activates the earlier-mapped window.
    wlmtk_workspace_enable(ws_ptr, true);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w1));

    // Disable: De-activate the window
    wlmtk_workspace_enable(ws_ptr, false);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w1));

    // Maps another window, while de-activated: Also don't activate.
    wlmtk_window_t *w2 = wlmtk_test_window_create(NULL);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w2);
    wlmtk_workspace_map_window(ws_ptr, w2);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w2));

    // Enable: Activates the window just mapped before.
    wlmtk_workspace_enable(ws_ptr, true);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w2));

    // Unmaps while de-activated. Enabling after should still activate fw1.
    wlmtk_workspace_enable(ws_ptr, false);
    wlmtk_workspace_unmap_window(ws_ptr, w2);
    wlmtk_window_destroy(w2);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w1));
    wlmtk_workspace_enable(ws_ptr, true);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w1));

    wlmtk_workspace_unmap_window(ws_ptr, w1);
    wlmtk_window_destroy(w1);
    wlmtk_workspace_destroy(ws_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests window activation. */
void test_activate(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 0, 0);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_element_set_visible(wlmtk_workspace_window_element(ws_ptr), true);
    wlmtk_workspace_enable(ws_ptr, true);

    // Window 1: from (0, 0) to (100, 100)
    wlmtk_fake_element_t *fe1_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe1_ptr);
    wlmtk_fake_element_set_dimensions(fe1_ptr, 100, 100);
    wlmtk_window_t *w1 = wlmtk_test_window_create(&fe1_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w1);
    wlmtk_workspace_set_window_position(ws_ptr, w1, 0, 0);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w1));

    // Window 1 is mapped => it's activated.
    wlmtk_workspace_map_window(ws_ptr, w1);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w1));

    // Window 2: from (200, 0) to (300, 100).
    // Window 2 is mapped: Will get activated, and 1st one de-activated.
    wlmtk_fake_element_t *fe2_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe2_ptr);
    wlmtk_fake_element_set_dimensions(fe2_ptr, 100, 100);
    wlmtk_window_t *w2 = wlmtk_test_window_create(&fe2_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w2);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w2));
    wlmtk_workspace_map_window(ws_ptr, w2);
    wlmtk_workspace_set_window_position(ws_ptr, w2, 200, 0);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w1));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w2));

    // Pointer move, over window 1. Nothing happens: We have click-to-focus.
    wlmtk_pointer_motion_event_t mev = { .x = 50, .y = 50 };
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_motion(wlmtk_workspace_window_element(ws_ptr), &mev));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w1));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w2));

    // Click on window 1: Gets activated.
    wlmtk_button_event_t bev = {
        .button = BTN_RIGHT,
        .type = WLMTK_BUTTON_DOWN,
    };

    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_button(wlmtk_workspace_window_element(ws_ptr), &bev));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w1));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w2));

    // Unmap window 1. Now window 2 gets activated.
    wlmtk_workspace_unmap_window(ws_ptr, w1);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w1));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w2));

    // Unmap the remaining window 2. Nothing is activated.
    wlmtk_workspace_unmap_window(ws_ptr, w2);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w2));

    wlmtk_window_destroy(w2);
    wlmtk_element_destroy(&fe2_ptr->element);
    wlmtk_window_destroy(w1);
    wlmtk_element_destroy(&fe1_ptr->element);
    wlmtk_workspace_destroy(ws_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests cycling through windows. */
void test_activate_cycling(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 0, 0);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_workspace_enable(ws_ptr, true);
    bs_dllist_t *windows_ptr = wlmtk_workspace_get_windows_dllist(
        ws_ptr);

    // Window 1 gets mapped: Activated and on top.
    wlmtk_window_t *w1 = wlmtk_test_window_create(NULL);
    wlmtk_workspace_map_window(ws_ptr, w1);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w1));
    BS_TEST_VERIFY_EQ(
        test_ptr, wlmtk_dlnode_from_window(w1), windows_ptr->head_ptr);

    // Window 2 gets mapped: Activated and on top.
    wlmtk_window_t *w2 = wlmtk_test_window_create(NULL);
    wlmtk_workspace_map_window(ws_ptr, w2);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w2));
    BS_TEST_VERIFY_EQ(
        test_ptr, wlmtk_dlnode_from_window(w2), windows_ptr->head_ptr);

    // Window 3 gets mapped: Activated and on top.
    wlmtk_window_t *w3 = wlmtk_test_window_create(NULL);
    wlmtk_workspace_map_window(ws_ptr, w3);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w3));
    BS_TEST_VERIFY_EQ(
        test_ptr, wlmtk_dlnode_from_window(w3), windows_ptr->head_ptr);

    // From mapping sequence: We have 3 -> 2 -> 1. Cycling brings us to
    // window 2, but must not change the top window.
    wlmtk_workspace_activate_next_window(ws_ptr);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w2));
    BS_TEST_VERIFY_EQ(
        test_ptr,
        wlmtk_dlnode_from_window(w3),
        windows_ptr->head_ptr);

    // One more cycle: 1.
    wlmtk_workspace_activate_next_window(ws_ptr);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w1));
    BS_TEST_VERIFY_EQ(
        test_ptr, wlmtk_dlnode_from_window(w3), windows_ptr->head_ptr);

    // One more cycle: Back at 3.
    wlmtk_workspace_activate_next_window(ws_ptr);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w3));
    BS_TEST_VERIFY_EQ(
        test_ptr, wlmtk_dlnode_from_window(w3), windows_ptr->head_ptr);

    // Cycle backward: Gets us to 1.
    wlmtk_workspace_activate_previous_window(ws_ptr);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w1));
    BS_TEST_VERIFY_EQ(
        test_ptr, wlmtk_dlnode_from_window(w3), windows_ptr->head_ptr);

    // Raise: Must come to top.
    wlmtk_workspace_raise_window(ws_ptr, w1);
    BS_TEST_VERIFY_EQ(
        test_ptr, wlmtk_dlnode_from_window(w1), windows_ptr->head_ptr);

    wlmtk_workspace_unmap_window(ws_ptr, w3);
    wlmtk_workspace_unmap_window(ws_ptr, w2);
    wlmtk_workspace_unmap_window(ws_ptr, w1);
    wlmtk_window_destroy(w3);
    wlmtk_window_destroy(w2);
    wlmtk_window_destroy(w1);
    wlmtk_workspace_destroy(ws_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests extents with multiple outputs. */
void test_multi_output_extents(bs_test_t *test_ptr)
{
    struct wlr_box result;
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);

    struct wlr_output o1 = { .width = 100, .height = 200, .scale = 1 };
    wlmtk_test_wlr_output_init(&o1);
    struct wlr_output o2 = { .width = 300, .height = 250, .scale = 1 };
    wlmtk_test_wlr_output_init(&o2);

    // (1): Get extents without any output. Must be empty.
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, NULL);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 0, 0, result);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, &o1);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 0, 0, result);

    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, NULL);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 0, 0, result);
    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, &o1);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 0, 0, result);

    // (2): Add one output. Return extents on NULL or for &o1.
    wlr_output_layout_add(wlr_output_layout_ptr, &o1, -10, -20);
    wlmtk_workspace_refresh_output_layout(ws_ptr);
    struct wlr_box o1e = { .x = -10, .y = -20, .width = 36, .height = 136 };
    wlmtk_workspace_set_maximize_extents(ws_ptr, &o1, &o1e);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, NULL);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 36, 136, result);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, &o1);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 36, 136, result);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, &o2);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 0, 0, result);

    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, NULL);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 100, 200, result);
    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, &o1);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 100, 200, result);

    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, &o2);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 0, 0, result);

    // (3): Add second output. Must return extents on all.
    wlr_output_layout_add(wlr_output_layout_ptr, &o2, 400, 0);
    wlmtk_workspace_refresh_output_layout(ws_ptr);
    wlmtk_workspace_set_maximize_extents(ws_ptr, &o1, &o1e);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, NULL);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 36, 136, result);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, &o1);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 36, 136, result);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, &o2);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 400, 0, 300, 250, result);

    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, NULL);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 100, 200, result);
    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, &o1);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 100, 200, result);
    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, &o2);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 400, 0, 300, 250, result);

    // (4): Remove first output. Must now default to 2nd output.
    wlr_output_layout_remove(wlr_output_layout_ptr, &o1);
    wlmtk_workspace_refresh_output_layout(ws_ptr);
    wlmtk_workspace_set_maximize_extents(ws_ptr, &o1, &o1e);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, NULL);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 400, 0, 300, 250, result);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, &o1);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 0, 0, result);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, &o2);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 400, 0, 300, 250, result);

    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, NULL);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 400, 0, 300, 250, result);
    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, &o1);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 0, 0, result);
    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, &o2);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 400, 0, 300, 250, result);

    wlmtk_workspace_destroy(ws_ptr);
    wlr_output_layout_destroy(wlr_output_layout_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Verifies that windows are re-positioned when output is removed. */
void test_multi_output_reposition(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);

    struct wlr_output o1 = { .width = 100, .height = 200, .scale = 1 };
    wlmtk_test_wlr_output_init(&o1);
    wlr_output_layout_add(wlr_output_layout_ptr, &o1, -10, -20);
    struct wlr_output o2 = { .width = 300, .height = 250, .scale = 1 };
    wlmtk_test_wlr_output_init(&o2);
    wlr_output_layout_add(wlr_output_layout_ptr, &o2, 400, 0);
    wlmtk_workspace_refresh_output_layout(ws_ptr);
    struct wlr_box box1 = { .x = -10, .y = -20, .width = 100, .height = 190 };
    struct wlr_box box2 = { .x = 400, .y = 0, .width = 236, .height = 186 };
    wlmtk_workspace_set_maximize_extents(ws_ptr, &o1, &box1);
    wlmtk_workspace_set_maximize_extents(ws_ptr, &o2, &box2);

    // A fullscreen window w1, on o1.
    wlmtk_fake_element_t *fe1_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe1_ptr);
    wlmtk_window_t *w1 = wlmtk_test_window_create(&fe1_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w1);
    wlmtk_util_test_wlr_box_listener_t l1 = {};
    wlmtk_util_connect_test_wlr_box_listener(
        &wlmtk_window_events(w1)->request_size, &l1);
    wlmtk_workspace_map_window(ws_ptr, w1);
    BS_TEST_VERIFY_EQ(
        test_ptr,
        &ws_ptr->window_container,
        wlmtk_window_element(w1)->parent_container_ptr);
    wlmtk_window_commit_fullscreen(w1, true);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 100, 200, l1.box);
    wlmtk_fake_element_set_dimensions(fe1_ptr, l1.box.width, l1.box.height);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, -10, -20, 100, 200,
        wlmtk_window_get_bounding_box(w1));
    BS_TEST_VERIFY_EQ(
        test_ptr,
        &ws_ptr->fullscreen_container,
        wlmtk_window_element(w1)->parent_container_ptr);
    wlmtk_util_clear_test_wlr_box_listener(&l1);

    // A normal window w2, on o1.
    wlmtk_fake_element_t *fe2_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe2_ptr);
    wlmtk_fake_element_set_dimensions(fe2_ptr, 30, 40);
    wlmtk_window_t *w2 = wlmtk_test_window_create(&fe2_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w2);
    wlmtk_workspace_map_window(ws_ptr, w2);
    wlmtk_workspace_set_window_position(ws_ptr, w2, 10, 20);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 10, 20, 30, 40,
        wlmtk_window_get_bounding_box(w2));

    // A maximized window w3, on o1.
    wlmtk_fake_element_t *fe3_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe3_ptr);
    wlmtk_window_t *w3 = wlmtk_test_window_create(&fe3_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w3);
    wlmtk_util_test_wlr_box_listener_t l3 = {};
    wlmtk_util_connect_test_wlr_box_listener(
        &wlmtk_window_events(w3)->request_size, &l3);
    wlmtk_workspace_map_window(ws_ptr, w3);
    wlmtk_window_commit_maximized(w3, true);
    BS_TEST_VERIFY_EQ(test_ptr, 1, l3.calls);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 100, 190, l3.box);
    wlmtk_fake_element_set_dimensions(fe3_ptr, l3.box.width, l3.box.height);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, -10, -20, 100, 190,
        wlmtk_window_get_bounding_box(w3));
    wlmtk_util_clear_test_wlr_box_listener(&l3);

    // Remove o1.
    wlr_output_layout_remove(wlr_output_layout_ptr, &o1);
    wlmtk_workspace_refresh_output_layout(ws_ptr);
    wlmtk_workspace_set_maximize_extents(ws_ptr, &o2, &box2);

    // The fullscreen window must have received a `request_size` call. Verify,
    // then let element take that dimension
    BS_TEST_VERIFY_TRUE(test_ptr, 0 < l1.calls);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 400, 0, 300, 250, l1.box);
    wlmtk_fake_element_set_dimensions(fe1_ptr, l1.box.width, l1.box.height);

    // Also, the maximimzed window must have received a request_size call; now
    // suitable for o2. And be placed there.
    BS_TEST_VERIFY_TRUE(test_ptr, 0 < l3.calls);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 400, 0, 236, 186, l3.box);
    wlmtk_fake_element_set_dimensions(fe3_ptr, l3.box.width, l3.box.height);

    // Now both windows must be on o2. w1 must have a new size.
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 400, 0, 300, 250,
        wlmtk_window_get_bounding_box(w1));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 400, 0, 30, 40,
        wlmtk_window_get_bounding_box(w2));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 400, 0, 236, 186,
        wlmtk_window_get_bounding_box(w3));

    // Remove the other layout. Extents now 0x0 -- no re-sizing expected.
    wlmtk_util_clear_test_wlr_box_listener(&l1);
    wlmtk_util_clear_test_wlr_box_listener(&l3);
    wlr_output_layout_remove(wlr_output_layout_ptr, &o2);
    BS_TEST_VERIFY_EQ(test_ptr, 0, l1.calls);
    BS_TEST_VERIFY_EQ(test_ptr, 0, l3.calls);

    wlmtk_workspace_unmap_window(ws_ptr, w3);
    wlmtk_window_destroy(w3);
    wlmtk_element_destroy(&fe3_ptr->element);
    wlmtk_workspace_unmap_window(ws_ptr, w2);
    wlmtk_window_destroy(w2);
    wlmtk_element_destroy(&fe2_ptr->element);
    wlmtk_workspace_unmap_window(ws_ptr, w1);
    wlmtk_window_destroy(w1);
    wlmtk_element_destroy(&fe1_ptr->element);
    wlmtk_workspace_destroy(ws_ptr);
    wlr_output_layout_destroy(wlr_output_layout_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests window placement. */
void test_window_position(bs_test_t *test_ptr)
{
    struct _wlmtk_workspace_test_context *c_ptr = bs_test_context(test_ptr);

    struct wlr_output o1 = { .width = 800, .height = 600, .scale = 1 };
    wlmtk_test_wlr_output_init(&o1);
    BS_TEST_VERIFY_NEQ_OR_RETURN(
        test_ptr,
        NULL,
        wlr_output_layout_add(c_ptr->wlr_output_layout_ptr, &o1, 0, 0));
    wlmtk_workspace_refresh_output_layout(c_ptr->workspace_ptr);

    wlmtk_fake_element_t *fe[5] = {};
    wlmtk_window_t *w[5] = {};
    for (int i = 0; i < 5; ++i) {
        fe[i] = wlmtk_fake_element_create();
        BS_TEST_VERIFY_NEQ(test_ptr, NULL, fe[i]);
        if (bs_test_failed(test_ptr)) break;
        wlmtk_fake_element_set_dimensions(fe[i], 360, 240);

        w[i] = wlmtk_test_window_create(&fe[i]->element);
        BS_TEST_VERIFY_NEQ(test_ptr, NULL, w[i]);
        if (bs_test_failed(test_ptr)) break;
        wlmtk_workspace_map_window(c_ptr->workspace_ptr, w[i]);
    }

    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 0, 0, 360, 240, wlmtk_window_get_bounding_box(w[0]));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 360, 0, 360, 240, wlmtk_window_get_bounding_box(w[1]));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 0, 240, 360, 240, wlmtk_window_get_bounding_box(w[2]));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 360, 240, 360, 240, wlmtk_window_get_bounding_box(w[3]));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 24, 24, 360, 240, wlmtk_window_get_bounding_box(w[4]));

    for (int i = 0; i < 5; ++i) {
        if (NULL != w[i]) {
            wlmtk_workspace_unmap_window(c_ptr->workspace_ptr, w[i]);
            wlmtk_window_destroy(w[i]);
        }
        if (NULL != fe[i]) wlmtk_element_destroy(&fe[i]->element);
    }

    wlr_output_layout_remove(c_ptr->wlr_output_layout_ptr, &o1);
}

/* ------------------------------------------------------------------------- */
/** Tests size adjustment when maximized area changes. */
void test_reposition(bs_test_t *test_ptr)
{
    struct _wlmtk_workspace_test_context *c_ptr = bs_test_context(test_ptr);
    struct wlr_output o = { .width = 800, .height = 600, .scale = 1 };
    wlmtk_test_wlr_output_init(&o);
    wlr_output_layout_add_auto(c_ptr->wlr_output_layout_ptr, &o);
    wlmtk_workspace_refresh_output_layout(c_ptr->workspace_ptr);

    // Initial setup: Window at the given maximization size.
    wlmtk_fake_element_t *fe_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe_ptr);
    wlmtk_fake_element_set_dimensions(fe_ptr, 10, 2);
    wlmtk_window_t *w = wlmtk_test_window_create(&fe_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w);
    wlmtk_util_test_wlr_box_listener_t l = {};
    wlmtk_util_connect_test_wlr_box_listener(
        &wlmtk_window_events(w)->request_size, &l);
    wlmtk_workspace_map_window(c_ptr->workspace_ptr, w);
    wlmtk_window_commit_maximized(w, true);
    BS_TEST_VERIFY_EQ(test_ptr, 1, l.calls);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 800, 600, l.box);
    wlmtk_util_clear_test_wlr_box_listener(&l);

    // Update maximize extents. The maximized size must adjust.
    struct wlr_box box = { .x = 10, .y = 20, .width = 700, .height = 500 };
    wlmtk_workspace_set_maximize_extents(c_ptr->workspace_ptr, &o, &box);
    BS_TEST_VERIFY_EQ(test_ptr, 1, l.calls);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 10, 20, 700, 500, l.box);
    wlmtk_util_clear_test_wlr_box_listener(&l);

    // Update once more, size unchanged. Must not trigger a resize.
    wlmtk_workspace_set_maximize_extents(c_ptr->workspace_ptr, &o, &box);
    BS_TEST_VERIFY_EQ(test_ptr, 0, l.calls);

    wlmtk_workspace_unmap_window(c_ptr->workspace_ptr, w);
    wlmtk_window_destroy(w);
    wlmtk_element_destroy(&fe_ptr->element);
    wlr_output_layout_remove(c_ptr->wlr_output_layout_ptr, &o);
}

/* == End of workspace.c =================================================== */
