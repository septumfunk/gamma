#include "gamma/render.h"
#include "gamma/coord.h"
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>

gm_framebuffer gm_framebuffer_alloc(gm_vec2u size, gm_color fill) {
    size_t rawsize = size.x * size.y;
    gm_framebuffer fb = { malloc(sizeof(gm_pcolor) * rawsize), size,  rawsize};

    if (fill.r == fill.g && fill.g == fill.b && fill.b == fill.a)
        memset(fb.pixels, fill.r, sizeof(gm_pcolor) * rawsize);
    else {
        gm_pcolor pixel = gm_to_pcolor(fill);
        for (size_t i = 0; i < fb.rawsize; ++i)
            fb.pixels[i] = pixel;
    }

    return fb;
}

static inline float gm_fov_to_focal(uint32_t screen_width, float fov_deg) {
    // f =    W / 2
    //     tan(fov / 2)
    float half = fov_deg * (float)M_PI / 360.0f;
    return ((float)screen_width / 2.0f) / tanf(half);
}

gm_camera gm_camera_perspective(gm_vec2u view, gm_color fill, float fov, float near, float far) {
    assert(fov > 0.0f && fov < 180.0f);
    assert(near > 0.0f && far > near);

    return (gm_camera) {
        GM_CAMERA_PERSPECTIVE,
        GM_TRANSFORM_NULL,
        view,
        .perspective = {
            gm_fov_to_focal(view.x, fov),
            near, far,
        },
        .fb = gm_framebuffer_alloc(view, fill),
        .db = calloc(view.x * view.y, sizeof(float)),

        .passes = GM_PASS_OPAQUE | GM_PASS_TRANSPARENT,
        .accum = calloc(view.x * view.y, sizeof(gm_vec4)),
        .revealance = calloc(view.x * view.y, sizeof(float)),
    };
}

enum {
    GM_CLIP_NEAR = 1u << 0,
    GM_CLIP_FAR = 1u << 1,
    GM_CLIP_LEFT = 1u << 2,
    GM_CLIP_RIGHT = 1u << 3,
    GM_CLIP_BOTTOM = 1u << 4,
    GM_CLIP_TOP = 1u << 5,
};
typedef uint32_t gm_ocode;
#define GM_CLIP_MAX 9

typedef struct {
    float near, far;
    float kx, ky; // half width/height
} gm_frustum;

static inline gm_frustum gm_camera_frustum(gm_camera *cam) {
    return (gm_frustum) {
        cam->perspective.near,
        cam->perspective.far,
        (float)cam->view.x * 0.5f / cam->perspective.focal, // kx
        (float)cam->view.y * 0.5f / cam->perspective.focal, // ky
    };
}

static inline float gm_plane_distance(const gm_frustum *frust, gm_vec3 point, gm_ocode plane) {
    switch (plane) {
        case GM_CLIP_NEAR: return point.z - frust->near;
        case GM_CLIP_FAR: return frust->far - point.z;
        case GM_CLIP_LEFT: return point.z * frust->kx + point.x;
        case GM_CLIP_RIGHT: return point.z * frust->kx - point.x;
        case GM_CLIP_BOTTOM: return point.z * frust->ky + point.y;
        case GM_CLIP_TOP: return point.z * frust->ky - point.y;
        default: return 0.0f;
    };
}

static inline gm_vec3 gm_clip_lerp(gm_vec3 a, gm_vec3 b, float t) {
    return (gm_vec3) {
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t,
    };
}

static inline gm_ocode gm_outcode(const gm_frustum *frust, gm_vec3 point) {
    gm_ocode planes = 0;
    // Using bitwise to set planes as a 'flag'
    for (gm_ocode p = GM_CLIP_NEAR; p <= GM_CLIP_TOP; p <<= 1)
        if (gm_plane_distance(frust, point, p) < 0.0f)
            planes |= p;
    return planes;
}

// clips a camera-space polygon against given plane,
// returns modified vertex count
static uint32_t gm_clip_plane(
    const gm_vec3 *in, const gm_vec3 *w_in, const bool *e_in, uint32_t count,
    gm_vec3 *out, gm_vec3 *w_out, bool *e_out, gm_ocode plane, const gm_frustum *frust
) {
    float dist[GM_CLIP_MAX];
    for (uint32_t i = 0; i < count; ++i)
        dist[i] = gm_plane_distance(frust, in[i], plane);

    uint32_t oc = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t n = (i + 1) % count; // next
        bool cin = dist[i] >= 0.0f;
        bool nin = dist[n] >= 0.0f;

        if (cin) {
            e_out[oc] = e_in[i];
            w_out[oc] = w_in[i];
            out[oc++] = in[i];
        }
        if (cin != nin) {
            uint32_t a = cin ? i : n, b = cin ? n : i;
            float t = dist[a] / (dist[a] - dist[b]);
            e_out[oc] = !cin && e_in[i];
            w_out[oc] = gm_clip_lerp(w_in[a], w_in[b], t);
            out[oc++] = gm_clip_lerp(in[a], in[b], t);
        }
    }

    return oc;
}

static uint32_t gm_clip_tri(
    gm_tri3 tri, gm_tri3 w_tri, const gm_frustum *frust,
    gm_vec3 out[GM_CLIP_MAX], gm_vec3 w_out[GM_CLIP_MAX], bool edge[GM_CLIP_MAX]
) {
    uint32_t o_a = gm_outcode(frust, tri.a);
    uint32_t o_b = gm_outcode(frust, tri.b);
    uint32_t o_c = gm_outcode(frust, tri.c);

    // all outside of one plane
    if (o_a & o_b & o_c)
        return 0;

    // default to in tri
    out[0] = tri.a;
    out[1] = tri.b;
    out[2] = tri.c;
    w_out[0] = w_tri.a;
    w_out[1] = w_tri.b;
    w_out[2] = w_tri.c;
    edge[0] = edge[1] = edge[2] = true;

    uint32_t mask = o_a | o_b | o_c;
    // all outside of no planes
    if (mask == 0)
        return 3;

    gm_vec3 tmp[GM_CLIP_MAX];
    gm_vec3 w_tmp[GM_CLIP_MAX];
    bool e_tmp[GM_CLIP_MAX];
    gm_vec3 *src = out, *dst = tmp, *w_src = w_out, *w_dst = w_tmp;
    bool *e_src = edge, *e_dst = e_tmp;
    uint32_t n = 3;

    for (gm_ocode p = GM_CLIP_NEAR; p <= GM_CLIP_TOP; p <<= 1) {
        if (!(mask & p)) // not outside
            continue;

        n = gm_clip_plane(src, w_src, e_src, n, dst, w_dst, e_dst, p, frust);
        if (n < 3) // Out of view
            return 0;

        gm_vec3 *swap = src;
        src = dst;
        dst = swap;

        gm_vec3 *w_swap = w_src;
        w_src = w_dst;
        w_dst = w_swap;

        bool *e_swap = e_src;
        e_src = e_dst;
        e_dst = e_swap;
    }

    if (src != out) {
        memcpy(out, src, n * sizeof(gm_vec3));
        memcpy(w_out, w_src, n * sizeof(gm_vec3));
        memcpy(edge, e_src, n * sizeof(bool));
    }

    return n;
}

typedef int32_t gm_fixed;
typedef struct {
    int64_t row;
    int64_t step_x;
    int64_t step_y;
} gm_edge_func;
#define GM_SUBPIXEL_BITS 8
#define GM_SUBPIXEL_SCALE 256
#define GM_FIXED_TO_FLOAT (1.0f / 65536.0f)

// fixed point for precise fast math
static inline gm_fixed gm_tofixed(float x) {
    return (gm_fixed)lrintf(x * GM_SUBPIXEL_SCALE);
}
static inline gm_edge_func gm_edge_setup(
    gm_fixed ax, gm_fixed ay,
    gm_fixed bx, gm_fixed by,
    gm_fixed px, gm_fixed py,
    int sign,
    bool top_left
) {
    (void)top_left;
    gm_edge_func e = {
        .row = (
            ((int64_t)bx - ax) * (py - ay) -
            ((int64_t)by - ay) * (px - ax)
        ) * sign,

        .step_x = -((int64_t)by - ay) *
                  GM_SUBPIXEL_SCALE * sign,

        .step_y = ((int64_t)bx - ax) *
                  GM_SUBPIXEL_SCALE * sign,
    };

    /*if (!top_left)
        --e.row;*/

    return e;
}

static inline bool gm_topleft(
    gm_fixed ax, gm_fixed ay,
    gm_fixed bx, gm_fixed by,
    int sign
) {
    int64_t dx = ((int64_t)bx - ax) * sign;
    int64_t dy = ((int64_t)by - ay) * sign;

    return dy < 0 || (dy == 0 && dx > 0);
}

#ifdef GM_STATIC_HEADER
#include GM_STATIC_HEADER
#endif

#define GM_SHADE(i, f) color = f(color, f_pos, calls[i].arg);
#define GM_SH1(a)          GM_SHADE(0, a)
#define GM_SH2(a, b)       GM_SH1(a) GM_SHADE(1, b)
#define GM_SH3(a, b, c)    GM_SH2(a, b) GM_SHADE(2, c)
#define GM_SH4(a, b, c, d) GM_SH3(a, b, c) GM_SHADE(3, d)
#define GM_SH_PICK(_1, _2, _3, _4, N, ...) N
#define GM_SHADERS(...) GM_SH_PICK(__VA_ARGS__, GM_SH4, GM_SH3, GM_SH2, GM_SH1, 0)(__VA_ARGS__)
void gm_render_tri3_debug(
    gm_camera *cam,
    gm_tri3 stri, gm_tri3 w_tri,
    gm_renderpass pass,
    gm_renderinfo *info,

    gm_shadercall *calls,
    uint32_t call_c
) {
    if (cam == NULL || cam->fb.pixels == NULL || stri.ac.a == 0 ||
        (pass == GM_PASS_OPAQUE && stri.ac.a != 255) ||
        (pass == GM_PASS_TRANSPARENT && stri.ac.a == 255)
    ) return;

    if (info) {
        ++info->tris_accum;
        info->verts_accum += 3;
    }

    float alpha = (float)stri.ac.a / 255.0f;
    uint32_t min_x = (uint32_t)fmaxf(
        0.0f,
        floorf(fminf(stri.a.x, fminf(stri.b.x, stri.c.x)))
    );
    uint32_t min_y = (uint32_t)fmaxf(
        0.0f,
        floorf(fminf(stri.a.y, fminf(stri.b.y, stri.c.y)))
    );
    uint32_t max_x = (uint32_t)fminf(
        (float)cam->fb.size.x,
        ceilf(fmaxf(stri.a.x, fmaxf(stri.b.x, stri.c.x)))
    );
    uint32_t max_y = (uint32_t)fminf(
        (float)cam->fb.size.y,
        ceilf(fmaxf(stri.a.y, fmaxf(stri.b.y, stri.c.y)))
    );

    gm_fixed ax = gm_tofixed(stri.a.x), ay = gm_tofixed(stri.a.y);
    gm_fixed bx = gm_tofixed(stri.b.x), by = gm_tofixed(stri.b.y);
    gm_fixed cx = gm_tofixed(stri.c.x), cy = gm_tofixed(stri.c.y);
    int64_t area = ((int64_t)bx - ax) * (cy - ay) - ((int64_t)by - ay) * (cx - ax);
    if (area == 0)
        return;

    int sign = area > 0 ? 1 : -1;
    float inv_area =
        (float)(GM_SUBPIXEL_SCALE * GM_SUBPIXEL_SCALE) /
        (float)llabs(area);

    bool tl_ab = gm_topleft(ax, ay, bx, by, sign);
    bool tl_bc = gm_topleft(bx, by, cx, cy, sign);
    bool tl_ca = gm_topleft(cx, cy, ax, ay, sign);
    float iza = inv_area / stri.a.z;
    float izb = inv_area / stri.b.z;
    float izc = inv_area / stri.c.z;

    float *db = cam->db;
    float *revealance = cam->revealance;
    gm_pcolor *pixels = cam->fb.pixels;

    gm_fixed px = (int32_t)min_x * GM_SUBPIXEL_SCALE
                + GM_SUBPIXEL_SCALE / 2;
    gm_fixed py = (int32_t)min_y * GM_SUBPIXEL_SCALE
                + GM_SUBPIXEL_SCALE / 2;
    int is = sign > 0 ? 1 : -1;
    gm_edge_func ab = gm_edge_setup(ax, ay, bx, by, px, py, is, tl_ab);
    gm_edge_func bc = gm_edge_setup(bx, by, cx, cy, px, py, is, tl_bc);
    gm_edge_func ca = gm_edge_setup(cx, cy, ax, ay, px, py, is, tl_ca);

    for (uint32_t y = min_y; y < max_y; ++y) {
        int64_t eab = ab.row;
        int64_t ebc = bc.row;
        int64_t eca = ca.row;

        for (uint32_t x = min_x; x < max_x; ++x) {
            if (eab >= 0 && ebc >= 0 && eca >= 0) {
                size_t index = (size_t)y * (size_t)cam->fb.size.x + (size_t)x;
                float w_ab = (float)eab * GM_FIXED_TO_FLOAT;
                float w_bc = (float)ebc * GM_FIXED_TO_FLOAT;
                float w_ca = (float)eca * GM_FIXED_TO_FLOAT;

                float la = w_bc * iza;
                float lb = w_ca * izb;
                float lc = w_ab * izc;
                float inv_z = la + lb + lc;

                // check if new depth beats out already drawn depth
                if (inv_z > 0.0f && inv_z > db[index]) {
                    gm_color color = stri.ac;

                    // shaders
                    if (call_c) {
                        float z = 1.0f / inv_z;
                        gm_vec3 f_pos = {
                            (la * w_tri.a.x + lb * w_tri.b.x + lc * w_tri.c.x) * z,
                            (la * w_tri.a.y + lb * w_tri.b.y + lc * w_tri.c.y) * z,
                            (la * w_tri.a.z + lb * w_tri.b.z + lc * w_tri.c.z) * z,
                        };
                        #ifdef GM_STATIC_SHADERS
                        GM_SHADERS(GM_STATIC_SHADERS)
                        #else
                        for (uint32_t i = 0; i < call_c; ++i)
                            color = calls[i].fp(color, f_pos, calls[i].arg);
                        #endif
                    }

                    switch (pass) {
                        case GM_PASS_OPAQUE:
                        case GM_PASS_WIREFRAME: {
                            db[index] = inv_z;
                            pixels[index] = gm_to_pcolor(color);
                            break;
                        }
                        case GM_PASS_TRANSPARENT: {
                            float z = 1.0f / inv_z;
                            float w = alpha * fmaxf(
                                1e-2f,
                                fminf(
                                    3e3f,
                                    10.0f / (1e-5f + powf(z / 5.0f, 2.0f) +
                                    powf(z / 200.0f, 6.0f))
                                )
                            );
                            if (info) ++info->transparent_accum;

                            gm_vec4 b = cam->accum[index];
                            cam->accum[index] = (gm_vec4){
                                b.r + (float)color.r * alpha * w,
                                b.g + (float)color.g * alpha * w,
                                b.b + (float)color.b * alpha * w,
                                b.a + alpha * w,
                            };
                            revealance[index] *= 1.0f - alpha;
                            break;
                        }
                    }
                }
            }

            eab += ab.step_x;
            ebc += bc.step_x;
            eca += ca.step_x;
        }

        ab.row += ab.step_y;
        bc.row += bc.step_y;
        ca.row += ca.step_y;
    }
}
void gm_render_tri3(
    gm_camera *cam,
    gm_tri3 stri,
    gm_renderpass pass
) {
    gm_render_tri3_debug(cam, stri, stri, pass, NULL, NULL, 0);
}
void gm_render_tri3_shader(
    gm_camera *cam,
    gm_tri3 stri, gm_tri3 w_tri,
    gm_renderpass pass,

    gm_shadercall *calls,
    uint32_t call_c
) {
    gm_render_tri3_debug(cam, stri, w_tri, pass, NULL, calls, call_c);
}

// adapted from: https://en.wikipedia.org/wiki/Liang–Barsky_algorithm
static inline float gm_maxi_arr(float arr[], int n) {
    float m = 0;
    for (int i = 0; i < n; ++i)
        if (m < arr[i])
            m = arr[i];
    return m;
}
static inline float gm_mini_arr(float arr[], int n) {
    float m = 1;
    for (int i = 0; i < n; ++i)
        if (m > arr[i])
            m = arr[i];
    return m;
}
static inline bool gm_liang_barsky(gm_camera *cam, gm_vec3 *a, gm_vec3 *b) {
    float p1 = -(b->x - a->x);
    float p2 = -p1;
    float p3 = -(b->y - a->y);
    float p4 = -p3;

    float q1 = a->x;
    float q2 = (float)cam->view.x - a->x;
    float q3 = a->y;
    float q4 = (float)cam->view.y - a->y;

    float exitParams[3], entryParams[3];
    int exitIndex = 1, entryIndex = 1;
    exitParams[0] = 1;
    entryParams[0] = 0;

    float inv_za = 1.0f / a->z;
    float inv_zb = 1.0f / b->z;

    if ((p1 == 0 && q1 < 0) ||
        (p2 == 0 && q2 < 0) ||
        (p3 == 0 && q3 < 0) ||
        (p4 == 0 && q4 < 0))
        return false;

    if (p1 != 0) {
        float r1 = q1 / p1;
        float r2 = q2 / p2;
        if (p1 < 0) {
            entryParams[entryIndex++] = r1;
            exitParams[exitIndex++] = r2;
        } else {
            entryParams[entryIndex++] = r2;
            exitParams[exitIndex++] = r1;
        }
    }
    if (p3 != 0) {
        float r3 = q3 / p3;
        float r4 = q4 / p4;
        if (p3 < 0) {
            entryParams[entryIndex++] = r3;
            exitParams[exitIndex++] = r4;
        } else {
            entryParams[entryIndex++] = r4;
            exitParams[exitIndex++] = r3;
        }
    }

    float max, min;
    max = gm_maxi_arr(entryParams, entryIndex);
    min = gm_mini_arr(exitParams, exitIndex);

    // outside clipping window
    if (max > min)
        return false;

    float x1 = a->x, y1 = a->y;
    float x2 = b->x, y2 = b->y;

    a->x = x1 + (x2 - x1) * max;
    a->y = y1 + (y2 - y1) * max;
    b->x = x1 + (x2 - x1) * min;
    b->y = y1 + (y2 - y1) * min;

    a->z = 1.0f / (inv_za + (inv_zb - inv_za) * max);
    b->z = 1.0f / (inv_za + (inv_zb - inv_za) * min);

    return true;
}

void gm_render_line(gm_camera *cam, gm_vec3 a, gm_vec3 b, gm_color color) {
    if (!gm_liang_barsky(cam, &a, &b))
        return;

    const float ax = a.x, ay = a.y;
    const float az = a.z, bz = b.z;
    const float dx = b.x - ax;
    const float dy = b.y - ay;
    const float len_sq = dx * dx + dy * dy;

    size_t steps = (size_t)ceilf(fmaxf(fabsf(dx), fabsf(dy)));
    if (steps == 0)
        steps = 1;

    const float sx = dx / (float)steps;
    const float sy = dy / (float)steps;

    gm_pcolor pcolor = gm_to_pcolor(color);

    for (size_t i = 0; i <= steps; ++i) {
        int32_t px = (int32_t)floorf(ax + sx * (float)i);
        int32_t py = (int32_t)floorf(ay + sy * (float)i);

        if (px < 0 || py < 0 ||
            px >= (int32_t)cam->fb.size.x ||
            py >= (int32_t)cam->fb.size.y)
            continue;

        size_t index = (size_t)py * cam->fb.size.x + (size_t)px;

        float t = len_sq > 0.0f
            ? (((float)px + 0.5f - ax) * dx +
               ((float)py + 0.5f - ay) * dy) / len_sq
            : 0.0f;

        t = fmaxf(0.0f, fminf(1.0f, t));

        float inv_z = (1.0f - t) / az + t / bz + 0.0005f;
        if (inv_z > cam->db[index])
            cam->fb.pixels[index] = pcolor;
    }
}

void gm_draw_cam(gm_framebuffer *dest, gm_camera *cam, gm_vec2u position) {
    if (position.x >= dest->size.x || position.y >= dest->size.y)
        return;
    uint32_t wtodraw = GM_MIN(cam->fb.size.x, dest->size.x - position.x);

    uint32_t i = position.y * dest->size.x + position.x;
    uint32_t line = 0;
    while (i < dest->rawsize && line < cam->fb.size.y) {
        memcpy(
            dest->pixels + i,
            cam->fb.pixels + line * cam->fb.size.x,
            GM_MIN(dest->rawsize - i, wtodraw) * sizeof(gm_pcolor)
        );
        i += dest->size.x;
        ++line;
    }
}


void gm_render_mesh_raw(
    gm_camera *cam,
    gm_mesh *mesh,
    gm_transform *transform,
    gm_renderpass pass,
    gm_color color,
    gm_renderinfo *info,

    gm_shadercall *calls,
    uint32_t call_c
) {
    gm_frustum frust = gm_camera_frustum(cam);
    gm_affine o2w = gm_affine_obj2world(transform);
    gm_affine o2c = gm_affine_obj2cam(transform, &cam->transform);
    for (gm_tri3 *tri = mesh->tris; tri < mesh->tris + mesh->tri_c; ++tri) {
        gm_tri3 screenspace = {
            gm_affine_apply(&o2c, tri->a),
            gm_affine_apply(&o2c, tri->b),
            gm_affine_apply(&o2c, tri->c),
            tri->ac, tri->bc, tri->cc
        };

        gm_tri3 rotated = screenspace;
        if (call_c) {
            rotated.a = gm_affine_apply(&o2w, tri->a);
            rotated.b = gm_affine_apply(&o2w, tri->b);
            rotated.c = gm_affine_apply(&o2w, tri->c);
        }

        // Clip to frustum
        gm_vec3 clipped[GM_CLIP_MAX];
        gm_vec3 world[GM_CLIP_MAX];
        bool edge[GM_CLIP_MAX];
        uint32_t n = gm_clip_tri(screenspace, rotated, &frust, clipped, world, edge);
        if (n == 0) continue;

        // project in place
        for (uint32_t i = 0; i < n; ++i)
            clipped[i] = gm_camera_pvec(clipped[i], cam);

        switch (pass) {
            case GM_PASS_WIREFRAME: {
                for (uint32_t i = 0; i < n; ++i) {
                    if (edge[i])
                        gm_render_line(cam, clipped[i], clipped[(i + 1) % n], color);
                }
                break;
            }
            default: {
                for (uint32_t i = 1; i + 1 < n; ++i) {
                    gm_render_tri3_debug(cam, (gm_tri3) {
                        clipped[0], clipped[i], clipped[i + 1],
                        tri->ac, tri->bc, tri->cc
                    }, (gm_tri3) {
                        world[0], world[i], world[i + 1],
                        tri->ac, tri->bc, tri->cc
                    }, pass, info, calls, call_c);
                }
                break;
            }
        }
    }
}

void gm_render_mesh(gm_camera *cam, gm_mesh *mesh, gm_transform *transform, gm_renderpass pass) {
    gm_render_mesh_raw(cam, mesh, transform, pass, GM_GREEN, NULL, NULL, 0);
}
void gm_render_shader(
    gm_camera *cam, gm_mesh *mesh, gm_transform *transform,
    gm_renderpass pass, gm_shadercall *calls, uint32_t call_c
) {
    gm_render_mesh_raw(cam, mesh, transform, pass, GM_GREEN, NULL, calls, call_c);
}
void gm_render_debug(
    gm_camera *cam, gm_mesh *mesh, gm_transform *transform, gm_renderpass pass,
    gm_renderinfo *info, gm_shadercall *calls, uint32_t call_c
) {
    gm_render_mesh_raw(cam, mesh, transform, pass, GM_GREEN, info, calls, call_c);
}
void gm_render_wireframe(gm_camera *cam, gm_mesh *mesh, gm_transform *transform, gm_color color) {
    gm_render_mesh_raw(cam, mesh, transform, GM_PASS_WIREFRAME, color, NULL, NULL, 0);
}


void gm_render_composite(gm_camera *cam) {
    for (size_t i = 0; i < cam->fb.rawsize; ++i) {
        float reveal = cam->revealance[i];
        if (reveal >= 1.0f)
            continue;

        gm_vec4 *acc = cam->accum + i;
        float inv_w = 1.0f / fmaxf(acc->a, 1e-5f);
        float cover = 1.0f - reveal;

        gm_color dst = gm_to_rgba(cam->fb.pixels[i]);
        cam->fb.pixels[i] = gm_rgba(
            (uint8_t)fminf(255.0f, acc->r * inv_w * cover + dst.r * reveal),
            (uint8_t)fminf(255.0f, acc->g * inv_w * cover + dst.g * reveal),
            (uint8_t)fminf(255.0f, acc->b * inv_w * cover + dst.b * reveal),
            255
        );
    }
}
