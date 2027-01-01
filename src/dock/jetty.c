/* ========================================================================= */
/**
 * @file jetty.c
 *
 * @copyright
 * Copyright (c) 2026 Philipp Kaeser <kaeser@gubbe.ch>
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

#include "jetty.h"

#include <libbase/libbase.h>
#include <stdbool.h>
#include <stdlib.h>
#include <toolkit/toolkit.h>
#include <wlr/util/edges.h>

#include "input/cursor.h"
#include "subcompositor.h"

/* == Declarations ========================================================= */

/** State of the jetty. */
struct wlmdock_jetty {
    /** Box holding the tiles. */
    wlmtk_box_t               tile_box;
    /** Whether to add tiles in 'reverse'. */
    bool                      reverse;
    /** List of tiles, via @ref wlmtk_dlnode_from_tile. */
    bs_dllist_t               tiles;

    /** The subcompositor running this jetty. */
    wlmdock_subcompositor_t   *subcompositor_ptr;
};

/* == Data ================================================================= */

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
struct wlmdock_jetty *wlmdock_jetty_create(
    struct wl_display *wl_display_ptr,
    struct wlr_backend *wlr_backend_ptr,
    struct wlr_allocator *wlr_allocator_ptr,
    struct wlr_renderer *wlr_renderer_ptr,
    wlmcl_client_t *client_ptr,
    struct zwlr_layer_shell_v1 *zwlr_layer_shell_ptr,
    const struct wlmtk_dock_style *dock_style_ptr,
    struct wlmim_cursor_style *cursor_style_ptr,
    const wlmtk_dock_positioning_t *positioning_ptr)
{
    struct wlmdock_jetty *jetty_ptr = logged_calloc(1, sizeof(*jetty_ptr));
    if (NULL == jetty_ptr) return NULL;

    wlmtk_box_orientation_t orientation = WLMTK_BOX_VERTICAL;
    if (positioning_ptr->edge == WLR_EDGE_TOP ||
        positioning_ptr->edge == WLR_EDGE_BOTTOM) {
        orientation = WLMTK_BOX_HORIZONTAL;
    }
    if (!wlmtk_box_init(
            &jetty_ptr->tile_box,
            orientation,
            &dock_style_ptr->margin)) {
        wlmdock_jetty_destroy(jetty_ptr);
        return NULL;
    }
    wlmtk_element_set_visible(wlmtk_box_element(&jetty_ptr->tile_box), true);
    jetty_ptr->reverse = (positioning_ptr->anchor == WLR_EDGE_BOTTOM ||
                          positioning_ptr->anchor == WLR_EDGE_RIGHT);

    if (NULL != wl_display_ptr &&
        NULL != wlr_backend_ptr &&
        NULL != client_ptr &&
        NULL != zwlr_layer_shell_ptr &&
        NULL != cursor_style_ptr) {
        jetty_ptr->subcompositor_ptr = wlmdock_subcompositor_create(
            wl_display_ptr,
            wlr_backend_ptr,
            client_ptr,
            zwlr_layer_shell_ptr,
            cursor_style_ptr,
            &jetty_ptr->tile_box.super_container,
            positioning_ptr);
        if (NULL == jetty_ptr->subcompositor_ptr) {
            wlmdock_jetty_destroy(jetty_ptr);
            return NULL;
        }
        wlmdock_subcompositor_prepare(
            jetty_ptr->subcompositor_ptr,
            wlr_backend_ptr,
            wlr_allocator_ptr,
            wlr_renderer_ptr);
    }

    return jetty_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmdock_jetty_destroy(struct wlmdock_jetty *jetty_ptr)
{
    if (NULL != jetty_ptr->subcompositor_ptr) {
        wlmdock_subcompositor_destroy(jetty_ptr->subcompositor_ptr);
        jetty_ptr->subcompositor_ptr = NULL;
    }

    wlmtk_box_fini(&jetty_ptr->tile_box);
    free(jetty_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmdock_jetty_add_tile(
    struct wlmdock_jetty *jetty_ptr,
    wlmtk_tile_t *tile_ptr)
{
    BS_ASSERT(NULL == wlmtk_tile_element(tile_ptr)->parent_container_ptr);
    if (jetty_ptr->reverse) {
        wlmtk_box_add_element_front(
            &jetty_ptr->tile_box,
            wlmtk_tile_element(tile_ptr));
        bs_dllist_push_front(
            &jetty_ptr->tiles,
            wlmtk_dlnode_from_tile(tile_ptr));
    } else {
        wlmtk_box_add_element_back(
            &jetty_ptr->tile_box,
            wlmtk_tile_element(tile_ptr));
        bs_dllist_push_back(
            &jetty_ptr->tiles,
            wlmtk_dlnode_from_tile(tile_ptr));
    }
}

/* ------------------------------------------------------------------------- */
void wlmdock_jetty_remove_tile(
    struct wlmdock_jetty *jetty_ptr,
    wlmtk_tile_t *tile_ptr)
{
    BS_ASSERT(
        &jetty_ptr->tile_box.super_container ==
        wlmtk_tile_element(tile_ptr)->parent_container_ptr);
    wlmtk_box_remove_element(
        &jetty_ptr->tile_box,
        wlmtk_tile_element(tile_ptr));
    bs_dllist_remove(
        &jetty_ptr->tiles,
        wlmtk_dlnode_from_tile(tile_ptr));
}

/* == Local (static) methods =============================================== */

/* == Unit Tests =========================================================== */

static void _wlmdock_jetty_test_alignment(bs_test_t *test_ptr);

/** Unit test cases. */
static const bs_test_case_t _wlmdock_jetty_test_cases[] = {
    { true, "alignment", _wlmdock_jetty_test_alignment },
    BS_TEST_CASE_SENTINEL()
};

const bs_test_set_t wlmdock_jetty_test_set = BS_TEST_SET(
    true, "jetty", _wlmdock_jetty_test_cases);

/* ------------------------------------------------------------------------- */
/** Verifies the alignmend variables. */
void _wlmdock_jetty_test_alignment(bs_test_t *test_ptr)
{
    struct wlmtk_dock_style dock_style = {};
    struct wlmim_cursor_style cursor_style = {};
    wlmtk_dock_positioning_t positioning = {
        .edge = WLR_EDGE_RIGHT, .anchor = WLR_EDGE_TOP
    };

    struct wlmdock_jetty *jetty_ptr = wlmdock_jetty_create(
        NULL, NULL, NULL, NULL, NULL, NULL,
        &dock_style, &cursor_style, &positioning);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, jetty_ptr);
    BS_TEST_VERIFY_EQ(
        test_ptr,
        WLMTK_BOX_VERTICAL,
        jetty_ptr->tile_box.orientation);
    BS_TEST_VERIFY_FALSE(test_ptr, jetty_ptr->reverse);
    wlmdock_jetty_destroy(jetty_ptr);

    positioning = (wlmtk_dock_positioning_t){
        .edge = WLR_EDGE_BOTTOM, .anchor = WLR_EDGE_RIGHT
    };
    jetty_ptr = wlmdock_jetty_create(
        NULL, NULL, NULL, NULL, NULL, NULL,
        &dock_style, &cursor_style, &positioning);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, jetty_ptr);
    BS_TEST_VERIFY_EQ(
        test_ptr,
        WLMTK_BOX_HORIZONTAL,
        jetty_ptr->tile_box.orientation);
    BS_TEST_VERIFY_TRUE(test_ptr, jetty_ptr->reverse);
    wlmdock_jetty_destroy(jetty_ptr);
}

/* == End of jetty.c ======================================================= */
