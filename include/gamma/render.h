#ifndef RENDER_H
#define RENDER_H

#include "coord.h"
#include <assert.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    gm_vec2 a;
    gm_vec2 b;
    gm_vec2 c;
} gm_tri2;

static inline gm_vec2 gm_tri2_center(gm_tri2 tri) {
    return (gm_vec2){
        (tri.a.x + tri.b.x + tri.c.x) / 3.0f,
        (tri.a.y + tri.b.y + tri.c.y) / 3.0f
    };
}
static inline gm_tri2 gm_tri2_rotate(gm_tri2 tri, float angle) {
    gm_vec2 center = gm_tri2_center(tri);

    tri.a = gm_vec2_rotate_around(tri.a, center, angle);
    tri.b = gm_vec2_rotate_around(tri.b, center, angle);
    tri.c = gm_vec2_rotate_around(tri.c, center, angle);

    return tri;
}

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} gm_color;
typedef uint32_t gm_pcolor; // pixel color

typedef struct {
    gm_vec3 a, b, c;
    gm_color ac, bc, cc;
    uint32_t shaderdata;
} gm_tri3;

#define GM_BLACK ((gm_color){0, 0, 0, 255})
#define GM_RED   ((gm_color){255, 0, 0, 255})
#define GM_GREEN ((gm_color){0, 255, 0, 255})
#define GM_BLUE  ((gm_color){0, 0, 255, 255})

#define GM_DARKBLUE  ((gm_color){75, 75, 100, 255})
#define GM_DARKRED   ((gm_color){100, 75, 75, 255})

#define GM_LIGHTRED   ((gm_color){255, 125, 125, 255})
#define GM_LIGHTGREEN ((gm_color){125, 255, 125, 255})
#define GM_LIGHTBLUE  ((gm_color){125, 125, 255, 255})
#define GM_LIGHTORANGE  ((gm_color){255, 200, 140, 255})


static inline gm_pcolor gm_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return ((uint32_t)a << 24)
        | ((uint32_t)b << 16)
        | ((uint32_t)g << 8)
        | r;
}
static inline gm_pcolor gm_to_pcolor(gm_color color) {
    return gm_rgba(color.r, color.g, color.b, color.a);
}
static inline gm_color gm_to_rgba(gm_pcolor pcolor) {
    return (gm_color) {
        (uint8_t)pcolor,
        (uint8_t)(pcolor >> 8),
        (uint8_t)(pcolor >> 16),
        (uint8_t)(pcolor >> 24)
    };
}
static inline gm_color gm_color_mul(gm_color a, gm_color b) {
    return (gm_color) {
        (uint8_t)((a.r * b.r + 255) >> 8),
        (uint8_t)((a.g * b.g + 255) >> 8),
        (uint8_t)((a.b * b.b + 255) >> 8),
        (uint8_t)((a.a * b.a + 255) >> 8),
    };
}

typedef struct {
    gm_pcolor *pixels;
    gm_vec2u size;
    size_t rawsize;
} gm_framebuffer;

gm_framebuffer gm_framebuffer_alloc(gm_vec2u size, gm_color fill);
static inline void gm_framebuffer_free(gm_framebuffer *fb) {
    free(fb->pixels);
    fb->pixels = NULL;
    fb->size = GM_VEC2U_NULL;
}

static inline void gm_framebuffer_clear(gm_framebuffer *fb, gm_color fill) {
    gm_pcolor pixel = gm_to_pcolor(fill);
    for (size_t i = 0; i < fb->rawsize; ++i)
        fb->pixels[i] = pixel;
}

typedef enum {
    GM_CAMERA_PERSPECTIVE,
} gm_camtype;

enum {
    GM_PASS_OPAQUE = 1u << 0,
    GM_PASS_TRANSPARENT = 1u << 1,
    GM_PASS_WIREFRAME = 1u << 2,
};
typedef uint8_t gm_renderpass;
typedef struct {
    gm_camtype type;
    gm_transform transform;
    gm_vec2u view;

    union {
        struct {
            float focal;
            float near, far;
        } perspective;
    };

    gm_framebuffer fb;
    float *db;
    gm_renderpass passes;

    // WBOIT
    gm_vec4 *accum;
    float *revealance;
} gm_camera;

gm_camera gm_camera_perspective(gm_vec2u view, gm_color fill, float fov, float near, float far);

#define GM_TRANSFORM_MAX_DEPTH 16

static inline gm_vec3 gm_transform_tvec(gm_vec3 point, gm_transform *transform) {
    // unroll so we dont have to recurse
    gm_transform *chain[GM_TRANSFORM_MAX_DEPTH];
    uint32_t n = 0;
    for (; transform; transform = transform->parent) {
        assert(n < GM_TRANSFORM_MAX_DEPTH);
        chain[n++] = transform;
    }

    while (n--) {
        transform = chain[n];
        gm_transform_update(transform);
        gm_vec3 *m = transform->rot_m;

        point.x -= transform->position.x;
        point.y -= transform->position.y;
        point.z -= transform->position.z;

        point = (gm_vec3){
            gm_vec3_dot(m[0], point),
            gm_vec3_dot(m[1], point),
            gm_vec3_dot(m[2], point),
        };
    }

    return point;
}
static inline gm_vec3 gm_camera_pvec(gm_vec3 cpoint, gm_camera *cam) {
    return (gm_vec3) {
        (float)cam->view.x * 0.5f
           + cpoint.x * cam->perspective.focal / cpoint.z,
        (float)cam->view.y * 0.5f
           - cpoint.y * cam->perspective.focal / cpoint.z,
        cpoint.z,
    };
}

typedef struct {
    gm_vec3 m[3];
    gm_vec3 t;
} gm_affine;

static inline gm_vec3 gm_affine_apply(gm_affine *a, gm_vec3 p) {
    return (gm_vec3){
        a->m[0].x * p.x + a->m[1].x * p.y + a->m[2].x * p.z + a->t.x,
        a->m[0].y * p.x + a->m[1].y * p.y + a->m[2].y * p.z + a->t.y,
        a->m[0].z * p.x + a->m[1].z * p.y + a->m[2].z * p.z + a->t.z,
    };
}

static inline gm_affine gm_affine_obj2cam(gm_transform *obj, gm_transform *cam) {
    gm_affine a;
    a.t = gm_transform_tvec(gm_transform_point(GM_VEC3_NULL, obj), cam);
    a.m[0] = gm_vec3_sub(gm_transform_tvec(gm_transform_point((gm_vec3){1.0f, 0.0f, 0.0f}, obj), cam), a.t);
    a.m[1] = gm_vec3_sub(gm_transform_tvec(gm_transform_point((gm_vec3){0.0f, 1.0f, 0.0f}, obj), cam), a.t);
    a.m[2] = gm_vec3_sub(gm_transform_tvec(gm_transform_point((gm_vec3){0.0f, 0.0f, 1.0f}, obj), cam), a.t);
    return a;
}
static inline gm_affine gm_affine_obj2world(gm_transform *obj) {
    gm_affine a;
    a.t = gm_transform_point(GM_VEC3_NULL, obj);
    a.m[0] = gm_vec3_sub(gm_transform_point((gm_vec3){1.0f, 0.0f, 0.0f}, obj), a.t);
    a.m[1] = gm_vec3_sub(gm_transform_point((gm_vec3){0.0f, 1.0f, 0.0f}, obj), a.t);
    a.m[2] = gm_vec3_sub(gm_transform_point((gm_vec3){0.0f, 0.0f, 1.0f}, obj), a.t);
    return a;
}

static inline gm_tri3 gm_camera_ctri(gm_tri3 tri, gm_camera *cam) {
    tri.a = gm_transform_tvec(tri.a, &cam->transform);
    tri.b = gm_transform_tvec(tri.b, &cam->transform);
    tri.c = gm_transform_tvec(tri.c, &cam->transform);

    return tri;
}
static inline gm_tri3 gm_camera_ptri(gm_tri3 ctri, gm_camera *cam) {
    ctri.a = gm_camera_pvec(ctri.a, cam);
    ctri.b = gm_camera_pvec(ctri.b, cam);
    ctri.c = gm_camera_pvec(ctri.c, cam);

    return ctri;
}

static inline void gm_camera_clear_depth(gm_camera *cam) {
    memset(cam->db, 0.0f, cam->view.x * cam->view.y * sizeof(float));
    memset(cam->accum, 0, sizeof(gm_vec4) * cam->fb.rawsize);
    for (size_t i = 0; i < cam->fb.rawsize; ++i)
        cam->revealance[i] = 1.0f;
}
static inline void gm_camera_clear(gm_camera *cam, gm_color fill) {
    gm_framebuffer_clear(&cam->fb, fill);
    gm_camera_clear_depth(cam);
}

typedef gm_color (*gm_shaderfunc)(gm_color f_color, gm_vec3 f_pos, gm_vec2 uv, uint32_t shaderdata, void *arg);
typedef struct {
    gm_shaderfunc fp;
    void *arg;
} gm_shadercall;

void gm_draw_cam(gm_framebuffer *dest, gm_camera *cam, gm_vec2u position);

typedef struct {
    const gm_pcolor *pixels;
    gm_vec2u size;
} gm_texture;

// texture must be power of two in size
static inline gm_texture gm_texture_new(gm_vec2u size, const gm_pcolor *pixels) {
    assert(size.x && !(size.x & (size.x - 1)));
    assert(size.y && !(size.y & (size.y - 1)));
    return (gm_texture) {
        pixels,
        size,
    };
}
static inline gm_color gm_texture_sample(const gm_texture *tex, gm_vec2 uv) {
    uint32_t x = (uint32_t)(int32_t)floorf(uv.x * (float)tex->size.x) & (tex->size.x - 1);
    uint32_t y = (uint32_t)(int32_t)floorf(uv.y * (float)tex->size.y) & (tex->size.y - 1);
    gm_pcolor p = tex->pixels[(size_t)y * tex->size.x + x];
    return (gm_color) {
        (uint8_t)(p & 0xff),
        (uint8_t)((p >> 8) & 0xff),
        (uint8_t)((p >> 16) & 0xff),
        (uint8_t)(p >> 24),
    };
}

typedef struct {
    gm_tri3 *tris;
    size_t tri_c;

    gm_vec2 *uvs;
    gm_texture *tex;
} gm_mesh;

static inline gm_mesh gm_mesh_new(size_t tri_c, gm_tri3 tris[tri_c]) {
    gm_tri3 *owned = malloc(sizeof(gm_tri3) * tri_c);
    memcpy(owned, tris, sizeof(gm_tri3) * tri_c);
    return (gm_mesh) {
        owned,
        tri_c,
        NULL,
        NULL
    };
}

// uvs MUST be tri_c * 3
// they are separate so untextured triangles dont pay for uvs
void gm_mesh_texture(gm_mesh *mesh, gm_texture *tex, gm_vec2 *uvs);
static inline void gm_mesh_uvs(gm_mesh *mesh, const gm_vec2 *uvs) {
    free(mesh->uvs);
    mesh->uvs = malloc(sizeof(gm_vec2) * mesh->tri_c * 3);
    memcpy(mesh->uvs, uvs, sizeof(gm_vec2) * mesh->tri_c * 3);
}

typedef struct {
    size_t tris_accum;
    size_t verts_accum;
    size_t transparent_accum;
} gm_renderinfo;
static inline void gm_renderinfo_clear(gm_renderinfo *info) {
    info->tris_accum = 0;
    info->verts_accum = 0;
    info->transparent_accum = 0;
}

void gm_render_mesh(
    gm_camera *cam,
    gm_mesh *mesh,
    gm_transform *transform,
    gm_renderpass pass
);
void gm_render_shader(
    gm_camera *cam,
    gm_mesh *mesh,
    gm_transform *transform,
    gm_renderpass pass,

    gm_shadercall *calls,
    uint32_t call_c
);
void gm_render_debug(
    gm_camera *cam,
    gm_mesh *mesh,
    gm_transform *transform,
    gm_renderpass pass,
    gm_renderinfo *info,

    gm_shadercall *calls,
    uint32_t call_c
);
void gm_render_wireframe(
    gm_camera *cam,
    gm_mesh *mesh,
    gm_transform *transform,
    gm_color color
);

void gm_render_composite(gm_camera *cam);

#endif // RENDER_H
