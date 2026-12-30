/* ========================================================================= */
/**
 * @file wlmcube.c
 *
 * CPU load dock-app, in the spirit of wmcube: A rotating, flat-shaded 3D
 * object, spinning faster as the CPU load increases. The current CPU load is
 * shown as a percentage.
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

/** A 3D vector. */
typedef struct {
    /** X coordinate. */
    double                    x;
    /** Y coordinate. */
    double                    y;
    /** Z coordinate. */
    double                    z;
} vec3_t;

/** Maximum number of vertices per face. */
#define MAX_FACE_VERTICES 4

/** A face: Vertex indices, in counter-clockwise order seen from outside. */
typedef struct {
    /** Number of vertices. */
    unsigned                  num;
    /** Indices into the object's vertex array. */
    unsigned                  idx[MAX_FACE_VERTICES];
} face_t;

/** A 3D object. */
typedef struct {
    /** Vertices. */
    const vec3_t              *vertices_ptr;
    /** Number of vertices. */
    unsigned                  num_vertices;
    /** Faces. */
    const face_t              *faces_ptr;
    /** Number of faces. */
    unsigned                  num_faces;
} object_t;

/** Object types. */
typedef enum {
    OBJECT_CUBE,
    OBJECT_OCTAHEDRON,
    OBJECT_TETRAHEDRON,
} object_type_t;

/** Cube vertices. */
static const vec3_t _cube_vertices[] = {
    { -1, -1, -1 }, {  1, -1, -1 }, {  1,  1, -1 }, { -1,  1, -1 },
    { -1, -1,  1 }, {  1, -1,  1 }, {  1,  1,  1 }, { -1,  1,  1 },
};
/** Cube faces. */
static const face_t _cube_faces[] = {
    { 4, { 0, 3, 2, 1 } }, { 4, { 4, 5, 6, 7 } },
    { 4, { 0, 1, 5, 4 } }, { 4, { 2, 3, 7, 6 } },
    { 4, { 1, 2, 6, 5 } }, { 4, { 0, 4, 7, 3 } },
};
/** Octahedron vertices. */
static const vec3_t _octahedron_vertices[] = {
    {  1.5, 0, 0 }, { -1.5, 0, 0 }, { 0,  1.5, 0 },
    { 0, -1.5, 0 }, { 0, 0,  1.5 }, { 0, 0, -1.5 },
};
/** Octahedron faces. */
static const face_t _octahedron_faces[] = {
    { 3, { 0, 2, 4 } }, { 3, { 2, 1, 4 } }, { 3, { 1, 3, 4 } },
    { 3, { 3, 0, 4 } }, { 3, { 2, 0, 5 } }, { 3, { 1, 2, 5 } },
    { 3, { 3, 1, 5 } }, { 3, { 0, 3, 5 } },
};
/** Tetrahedron vertices. */
static const vec3_t _tetrahedron_vertices[] = {
    {  1.1,  1.1,  1.1 }, { -1.1, -1.1,  1.1 },
    { -1.1,  1.1, -1.1 }, {  1.1, -1.1, -1.1 },
};
/** Tetrahedron faces. */
static const face_t _tetrahedron_faces[] = {
    { 3, { 0, 1, 3 } }, { 3, { 0, 2, 1 } },
    { 3, { 0, 3, 2 } }, { 3, { 1, 2, 3 } },
};

/** The objects, indexed by @ref object_type_t. */
static const object_t _objects[] = {
    [OBJECT_CUBE] = {
        _cube_vertices, 8, _cube_faces, 6 },
    [OBJECT_OCTAHEDRON] = {
        _octahedron_vertices, 6, _octahedron_faces, 8 },
    [OBJECT_TETRAHEDRON] = {
        _tetrahedron_vertices, 4, _tetrahedron_faces, 4 },
};

/** Lookup table for the `--object` argument. */
static const bs_arg_enum_table_t _object_names[] = {
    { "cube", OBJECT_CUBE },
    { "octahedron", OBJECT_OCTAHEDRON },
    { "tetrahedron", OBJECT_TETRAHEDRON },
    { NULL, 0 },
};

/** State of the cube app. */
typedef struct {
    /** Which object to show. An @ref object_type_t. */
    int                       object_type;
    /** Whether to draw a wireframe, instead of shaded faces. */
    bool                      wireframe;
    /** Whether to show the CPU load as text. */
    bool                      show_load;
    /** Rotation angles. */
    double                    angle_x, angle_y, angle_z;
    /** Most recent CPU sample. */
    wlm_cpu_times_t           prev;
    /** Time of the most recent CPU sample, in usec. */
    uint64_t                  prev_usec;
    /** Current CPU load, in [0, 1]. */
    double                    load;
    /** Smoothed load, used for rotation speed. */
    double                    smooth_load;
} cube_state_t;

/** Frame interval, in microseconds. */
static const uint64_t _frame_usec = 40000;
/** Interval for sampling CPU load, in microseconds. */
static const uint64_t _sample_usec = 1000000;
/** Color of the shaded faces, at full brightness. */
static const double _face_rgb[3] = { 0.15, 0.85, 0.80 };

/** Application state. */
static cube_state_t _state;

/** Commandline arguments. */
static const bs_arg_t _args[] = {
    BS_ARG_ENUM("object", "Object to show: cube, octahedron or tetrahedron.",
                "cube", _object_names, &_state.object_type),
    BS_ARG_BOOL("wireframe", "Draw a wireframe instead of shaded faces.",
                false, &_state.wireframe),
    BS_ARG_BOOL("load", "Show the CPU load percentage.",
                true, &_state.show_load),
    BS_ARG_SENTINEL(),
};

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/** Rotates `v` by the state's angles. */
static vec3_t _rotate(const cube_state_t *s, vec3_t v)
{
    double c, sn, t;
    c = cos(s->angle_x); sn = sin(s->angle_x);
    t = v.y * c - v.z * sn; v.z = v.y * sn + v.z * c; v.y = t;
    c = cos(s->angle_y); sn = sin(s->angle_y);
    t = v.x * c + v.z * sn; v.z = -v.x * sn + v.z * c; v.x = t;
    c = cos(s->angle_z); sn = sin(s->angle_z);
    t = v.x * c - v.y * sn; v.y = v.x * sn + v.y * c; v.x = t;
    return v;
}

/* ------------------------------------------------------------------------- */
/** Initializes: Takes an initial CPU sample. */
static bool _init(void *state_ptr)
{
    cube_state_t *s = state_ptr;
    wlm_sysstat_read_cpu(&s->prev);
    s->prev_usec = bs_usec();
    s->angle_x = 0.5;
    s->angle_y = 0.3;
    return true;
}

/* ------------------------------------------------------------------------- */
/** Advances the animation, and samples CPU load once per second. */
static bool _update(void *state_ptr)
{
    cube_state_t *s = state_ptr;

    uint64_t now = bs_usec();
    if (now - s->prev_usec >= _sample_usec) {
        wlm_cpu_times_t curr;
        if (wlm_sysstat_read_cpu(&curr)) {
            s->load = wlm_sysstat_cpu_load(&s->prev, &curr);
            s->prev = curr;
        }
        s->prev_usec = now;
    }
    s->smooth_load += 0.1 * (s->load - s->smooth_load);

    // A slow idle spin, accelerating up to ~1.5 turns per second at full load.
    double speed = 0.01 + 0.35 * s->smooth_load;
    s->angle_x += speed * 0.7;
    s->angle_y += speed;
    s->angle_z += speed * 0.3;
    s->angle_x = fmod(s->angle_x, 2 * M_PI);
    s->angle_y = fmod(s->angle_y, 2 * M_PI);
    s->angle_z = fmod(s->angle_z, 2 * M_PI);
    return true;
}

/** A face prepared for drawing. */
typedef struct {
    /** Index of the face. */
    unsigned                  idx;
    /** Mean depth, for sorting. */
    double                    depth;
} sorted_face_t;

/* ------------------------------------------------------------------------- */
/** Comparator: Sorts faces back-to-front. */
static int _compare_depth(const void *a_ptr, const void *b_ptr)
{
    const sorted_face_t *a = a_ptr, *b = b_ptr;
    return (a->depth > b->depth) - (a->depth < b->depth);
}

/* ------------------------------------------------------------------------- */
/** Draws the object and load. */
static void _draw(void *state_ptr, cairo_t *cairo_ptr,
                  unsigned width, unsigned height)
{
    cube_state_t *s = state_ptr;
    const object_t *obj_ptr = &_objects[s->object_type];
    wlm_dockapp_scale(cairo_ptr, width, height);

    wlm_dockapp_draw_panel(cairo_ptr, 2, 2, 60, 60, WLM_DOCKAPP_COLOR_PANEL);
    cairo_rectangle(cairo_ptr, 3, 3, 58, 58);
    cairo_clip(cairo_ptr);

    // Transform & project. The viewer looks along +z, from z = -dist.
    vec3_t v[8];
    double px[8], py[8];
    const double dist = 6.0, scale = 52.0;
    for (unsigned i = 0; i < obj_ptr->num_vertices; ++i) {
        v[i] = _rotate(s, obj_ptr->vertices_ptr[i]);
        double f = scale / (v[i].z + dist);
        px[i] = 32.0 + v[i].x * f;
        py[i] = 31.0 + v[i].y * f;
    }

    sorted_face_t faces[8];
    for (unsigned i = 0; i < obj_ptr->num_faces; ++i) {
        const face_t *f = &obj_ptr->faces_ptr[i];
        faces[i].idx = i;
        faces[i].depth = 0;
        for (unsigned j = 0; j < f->num; ++j) faces[i].depth += v[f->idx[j]].z;
        faces[i].depth /= f->num;
    }
    qsort(faces, obj_ptr->num_faces, sizeof(sorted_face_t), _compare_depth);

    cairo_set_line_join(cairo_ptr, CAIRO_LINE_JOIN_ROUND);
    for (int k = obj_ptr->num_faces - 1; k >= 0; --k) {
        const face_t *f = &obj_ptr->faces_ptr[faces[k].idx];
        // Face normal, via cross product of two edges.
        vec3_t a = v[f->idx[0]], b = v[f->idx[1]], c = v[f->idx[2]];
        vec3_t e1 = { b.x - a.x, b.y - a.y, b.z - a.z };
        vec3_t e2 = { c.x - a.x, c.y - a.y, c.z - a.z };
        vec3_t n = { e1.y * e2.z - e1.z * e2.y,
                     e1.z * e2.x - e1.x * e2.z,
                     e1.x * e2.y - e1.y * e2.x };
        double len = sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
        if (0 >= len) continue;
        // Back-face culling, against the view vector from the eye.
        vec3_t eye = { a.x, a.y, a.z + dist };
        bool front = (n.x * eye.x + n.y * eye.y + n.z * eye.z) < 0;
        if (!front && !s->wireframe) continue;

        cairo_move_to(cairo_ptr, px[f->idx[0]], py[f->idx[0]]);
        for (unsigned j = 1; j < f->num; ++j) {
            cairo_line_to(cairo_ptr, px[f->idx[j]], py[f->idx[j]]);
        }
        cairo_close_path(cairo_ptr);

        if (s->wireframe) {
            cairo_set_source_rgba(cairo_ptr, _face_rgb[0], _face_rgb[1],
                                  _face_rgb[2], front ? 1.0 : 0.3);
            cairo_set_line_width(cairo_ptr, front ? 1.0 : 0.6);
            cairo_stroke(cairo_ptr);
        } else {
            // Lambertian shading. `light` points towards the light source, at the
            // upper-left front.
            const vec3_t light = { -0.4, -0.5, -0.77 };
            double i = (n.x * light.x + n.y * light.y + n.z * light.z) / len;
            i = 0.25 + 0.75 * (i < 0 ? 0 : i);
            cairo_set_source_rgb(cairo_ptr, _face_rgb[0] * i,
                                 _face_rgb[1] * i, _face_rgb[2] * i);
            cairo_fill_preserve(cairo_ptr);
            cairo_set_source_rgba(cairo_ptr, 0, 0, 0, 0.5);
            cairo_set_line_width(cairo_ptr, 0.5);
            cairo_stroke(cairo_ptr);
        }
    }

    if (s->show_load) {
        char buf[8];
        snprintf(buf, sizeof(buf), "%d%%", (int)(s->load * 100.0 + 0.5));
        wlm_dockapp_draw_text(cairo_ptr, 5, 59, 9,
                              0xffe0e0e0, buf);
    }
}

/* == Main program ========================================================= */
/** Main program. */
int main(int argc, const char **argv)
{
    const wlm_dockapp_config_t config = {
        .app_id_ptr = "wlmaker.wlmcube",
        .args_ptr = _args,
        .interval_usec = _frame_usec,
        .init_fn = _init,
        .update_fn = _update,
        .draw_fn = _draw,
        .state_ptr = &_state,
    };
    return wlm_dockapp_run(argc, argv, &config);
}

/* == End of wlmcube.c ===================================================== */
