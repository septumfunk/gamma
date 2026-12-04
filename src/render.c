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
static inline gm_vec2 gm_uv_lerp(gm_vec2 a, gm_vec2 b, float t) {
    return (gm_vec2) {
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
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
    const gm_vec3 *in, gm_vec2 *uv_in, const gm_vec3 *w_in, const bool *e_in, uint32_t count,
    gm_vec3 *out, gm_vec2 *uv_out, gm_vec3 *w_out, bool *e_out, gm_ocode plane, const gm_frustum *frust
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
            if (uv_in)
                uv_out[oc] = uv_in[i];
            w_out[oc] = w_in[i];
            out[oc++] = in[i];
        }
        if (cin != nin) {
            uint32_t a = cin ? i : n, b = cin ? n : i;
            float t = dist[a] / (dist[a] - dist[b]);
            e_out[oc] = !cin && e_in[i];
            if (uv_in)
                uv_out[oc] = gm_uv_lerp(uv_in[a], uv_in[b], t);
            w_out[oc] = gm_clip_lerp(w_in[a], w_in[b], t);
            out[oc++] = gm_clip_lerp(in[a], in[b], t);
        }
    }

    return oc;
}

static uint32_t gm_clip_tri(
    gm_tri3 tri, const gm_vec2 *uv, gm_tri3 w_tri, const gm_frustum *frust,
    gm_vec3 out[GM_CLIP_MAX], gm_vec2 uv_out[GM_CLIP_MAX], gm_vec3 w_out[GM_CLIP_MAX], bool edge[GM_CLIP_MAX]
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
    uv_out[0] = uv[0];
    uv_out[1] = uv[1];
    uv_out[2] = uv[2];
    w_out[0] = w_tri.a;
    w_out[1] = w_tri.b;
    w_out[2] = w_tri.c;
    edge[0] = edge[1] = edge[2] = true;

    uint32_t mask = o_a | o_b | o_c;
    // all outside of no planes
    if (mask == 0)
        return 3;

    gm_vec3 tmp[GM_CLIP_MAX];
    gm_vec2 uv_tmp[GM_CLIP_MAX];
    gm_vec3 w_tmp[GM_CLIP_MAX];
    bool e_tmp[GM_CLIP_MAX];
    gm_vec3 *src = out, *dst = tmp, *w_src = w_out, *w_dst = w_tmp;
    gm_vec2 *uv_src = uv_out, *uv_dst = uv_tmp;
    bool *e_src = edge, *e_dst = e_tmp;
    uint32_t n = 3;

    for (gm_ocode p = GM_CLIP_NEAR; p <= GM_CLIP_TOP; p <<= 1) {
        if (!(mask & p)) // not outside
            continue;

        n = gm_clip_plane(src, uv_src, w_src, e_src, n, dst, uv_dst, w_dst, e_dst, p, frust);
        if (n < 3) // Out of view
            return 0;

        gm_vec3 *swap = src;
        src = dst;
        dst = swap;

        gm_vec2 *uv_swap = uv_src;
        uv_src = uv_dst;
        uv_dst = uv_swap;

        gm_vec3 *w_swap = w_src;
        w_src = w_dst;
        w_dst = w_swap;

        bool *e_swap = e_src;
        e_src = e_dst;
        e_dst = e_swap;
    }

    if (src != out) {
        memcpy(out, src, n * sizeof(gm_vec3));
        memcpy(uv_out, uv_src, n * sizeof(gm_vec2));
        memcpy(w_out, w_src, n * sizeof(gm_vec3));
        memcpy(edge, e_src, n * sizeof(bool));
    }

    return n;
}

static inline float gm_edge(gm_vec3 a, gm_vec3 b, float x, float y) {
    return (x - a.x) * (b.y - a.y)
        - (y - a.y) * (b.x - a.x);
}
static inline float gm_edge_c(gm_vec3 a, gm_vec3 b, float x, float y) {
    if (a.y < b.y || (a.y == b.y && a.x < b.x))
        return -gm_edge(b, a, x, y);
    return gm_edge(a, b, x, y);
}
static inline bool gm_topleft(gm_vec3 a, gm_vec3 b, float sign) {
    float nx = (b.y - a.y) * sign;
    float ny = -(b.x - a.x) * sign;
    return nx > 0.0f || (nx == 0.0f && ny > 0.0f);
}

#ifdef GM_STATIC_HEADER
#include GM_STATIC_HEADER
#endif

static inline float gm_oit_weight(float z, float alpha) {
    float z2 = z * z;

    float q = z * 0.005f;
    float q2 = q * q;
    float q6 = q2 * q2 * q2;

    float weight = 10.0f / (1e-5f + z2 * 0.04f + q6);

    if (weight < 0.01f) weight = 0.01f;
    if (weight > 3000.0f) weight = 3000.0f;

    return alpha * weight;
}

#define GM_SHADE(i, f) color = f(color, f_pos, iuv, stri.shaderdata, calls[i].arg);
#define GM_SH1(a)          GM_SHADE(0, a)
#define GM_SH2(a, b)       GM_SH1(a) GM_SHADE(1, b)
#define GM_SH3(a, b, c)    GM_SH2(a, b) GM_SHADE(2, c)
#define GM_SH4(a, b, c, d) GM_SH3(a, b, c) GM_SHADE(3, d)
#define GM_SH_PICK(_1, _2, _3, _4, N, ...) N
#define GM_SHADERS(...) GM_SH_PICK(__VA_ARGS__, GM_SH4, GM_SH3, GM_SH2, GM_SH1, 0)(__VA_ARGS__)
static inline void gm_render_tri3_opaque(
    gm_camera *cam,
    gm_tri3 stri, gm_tri3 w_tri,
    gm_renderinfo *info,
    const gm_texture *tex,
    const gm_vec2 *uv,

    gm_shadercall *calls,
    uint32_t call_c
) {
    float area;
    if (cam == NULL || cam->fb.pixels == NULL ||
        (area = gm_edge(stri.a, stri.b, stri.c.x, stri.c.y)) == 0.0f
    ) return;
    if (stri.ac.a == 0 || stri.ac.a != 255)
        return;

    if (info) {
        ++info->tris_accum;
        info->verts_accum += 3;
    }

    uint32_t min_x = (uint32_t)GM_MAX(
        0.0f,
        floorf(GM_MIN(stri.a.x, GM_MIN(stri.b.x, stri.c.x)))
    );
    uint32_t min_y = (uint32_t)GM_MAX(
        0.0f,
        floorf(GM_MIN(stri.a.y, GM_MIN(stri.b.y, stri.c.y)))
    );
    uint32_t max_x = (uint32_t)GM_MIN(
        (float)cam->fb.size.x,
        ceilf(GM_MAX(stri.a.x, GM_MAX(stri.b.x, stri.c.x)))
    );
    uint32_t max_y = (uint32_t)GM_MIN(
        (float)cam->fb.size.y,
        ceilf(GM_MAX(stri.a.y, GM_MAX(stri.b.y, stri.c.y)))
    );

    float sign = area > 0.0f ? 1.0f : -1.0f;
    float inv_area = 1.0f / fabsf(area);

    bool tl_ab = gm_topleft(stri.a, stri.b, sign);
    bool tl_bc = gm_topleft(stri.b, stri.c, sign);
    bool tl_ca = gm_topleft(stri.c, stri.a, sign);
    float iza = inv_area / stri.a.z;
    float izb = inv_area / stri.b.z;
    float izc = inv_area / stri.c.z;

    float *db = cam->db;
    gm_pcolor *pixels = cam->fb.pixels;

    for (uint32_t y = min_y; y < max_y; ++y) {
        float py = (float)y + 0.5f;

        for (uint32_t x = min_x; x < max_x; ++x) {
            float px = (float)x + 0.5f;

            float w_ab = gm_edge_c(stri.a, stri.b, px, py) * sign;
            float w_bc = gm_edge_c(stri.b, stri.c, px, py) * sign;
            float w_ca = gm_edge_c(stri.c, stri.a, px, py) * sign;

            if (
                (w_ab > 0.0f || (w_ab == 0.0f && tl_ab)) &&
                (w_bc > 0.0f || (w_bc == 0.0f && tl_bc)) &&
                (w_ca > 0.0f || (w_ca == 0.0f && tl_ca))
            ) {
                size_t index =
                    (size_t)y * (size_t)cam->fb.size.x + (size_t)x;
                float la = w_bc * iza;
                float lb = w_ca * izb;
                float lc = w_ab * izc;
                float inv_z = la + lb + lc;

                // check if new depth beats out already drawn depth
                if (inv_z > 0.0f && inv_z > db[index]) {
                    gm_color color = stri.ac;
                    float z = 1.0f / inv_z;

                    // uvs
                    gm_vec2 iuv = GM_VEC2_NULL;
                    if (uv) {
                        iuv = (gm_vec2) {
                            (la * uv[0].x + lb * uv[1].x + lc * uv[2].x) * z,
                            (la * uv[0].y + lb * uv[1].y + lc * uv[2].y) * z,
                        };
                    }
                    if (tex) {
                        gm_color texel = gm_texture_sample(tex, iuv);
                        if (texel.a == 0) continue;
                        color = gm_color_mul(color, texel);
                    }
                    // shaders
                    if (call_c) {
                        gm_vec3 f_pos = {
                            (la * w_tri.a.x + lb * w_tri.b.x + lc * w_tri.c.x) * z,
                            (la * w_tri.a.y + lb * w_tri.b.y + lc * w_tri.c.y) * z,
                            (la * w_tri.a.z + lb * w_tri.b.z + lc * w_tri.c.z) * z,
                        };
                        #ifdef GM_STATIC_SHADERS
                        GM_SHADERS(GM_STATIC_SHADERS)
                        #else
                        for (uint32_t i = 0; i < call_c; ++i)
                            color = calls[i].fp(color, f_pos, iuv, stri.shaderdata, calls[i].arg);
                        #endif
                    }

                    float alpha = (float)color.a / 255.0f;
                    if (alpha < 1.0f)
                        continue;

                    db[index] = inv_z;
                    pixels[index] = gm_to_pcolor(color);
                }
            }
        }
    }
}
static inline void gm_render_tri3_trans(
    gm_camera *cam,
    gm_tri3 stri, gm_tri3 w_tri,
    gm_renderinfo *info,
    const gm_texture *tex,
    const gm_vec2 *uv,

    gm_shadercall *calls,
    uint32_t call_c
) {
    float area;
    if (cam == NULL || cam->fb.pixels == NULL ||
        (area = gm_edge(stri.a, stri.b, stri.c.x, stri.c.y)) == 0.0f
    ) return;
    if (stri.ac.a == 0 || stri.ac.a == 255) 
        return;

    if (info) {
        ++info->tris_accum;
        info->verts_accum += 3;
    }

    uint32_t min_x = (uint32_t)GM_MAX(
        0.0f,
        floorf(GM_MIN(stri.a.x, GM_MIN(stri.b.x, stri.c.x)))
    );
    uint32_t min_y = (uint32_t)GM_MAX(
        0.0f,
        floorf(GM_MIN(stri.a.y, GM_MIN(stri.b.y, stri.c.y)))
    );
    uint32_t max_x = (uint32_t)GM_MIN(
        (float)cam->fb.size.x,
        ceilf(GM_MAX(stri.a.x, GM_MAX(stri.b.x, stri.c.x)))
    );
    uint32_t max_y = (uint32_t)GM_MIN(
        (float)cam->fb.size.y,
        ceilf(GM_MAX(stri.a.y, GM_MAX(stri.b.y, stri.c.y)))
    );

    float sign = area > 0.0f ? 1.0f : -1.0f;
    float inv_area = 1.0f / fabsf(area);

    bool tl_ab = gm_topleft(stri.a, stri.b, sign);
    bool tl_bc = gm_topleft(stri.b, stri.c, sign);
    bool tl_ca = gm_topleft(stri.c, stri.a, sign);
    float iza = inv_area / stri.a.z;
    float izb = inv_area / stri.b.z;
    float izc = inv_area / stri.c.z;

    float *db = cam->db;
    float *revealance = cam->revealance;

    for (uint32_t y = min_y; y < max_y; ++y) {
        float py = (float)y + 0.5f;

        for (uint32_t x = min_x; x < max_x; ++x) {
            float px = (float)x + 0.5f;

            float w_ab = gm_edge_c(stri.a, stri.b, px, py) * sign;
            float w_bc = gm_edge_c(stri.b, stri.c, px, py) * sign;
            float w_ca = gm_edge_c(stri.c, stri.a, px, py) * sign;

            if (
                (w_ab > 0.0f || (w_ab == 0.0f && tl_ab)) &&
                (w_bc > 0.0f || (w_bc == 0.0f && tl_bc)) &&
                (w_ca > 0.0f || (w_ca == 0.0f && tl_ca))
            ) {
                size_t index =
                    (size_t)y * (size_t)cam->fb.size.x + (size_t)x;
                float la = w_bc * iza;
                float lb = w_ca * izb;
                float lc = w_ab * izc;
                float inv_z = la + lb + lc;

                // check if new depth beats out already drawn depth
                if (inv_z > 0.0f && inv_z > db[index]) {
                    gm_color color = stri.ac;
                    float z = 1.0f / inv_z;

                    // uvs
                    gm_vec2 iuv = GM_VEC2_NULL;
                    if (uv) {
                        iuv = (gm_vec2) {
                            (la * uv[0].x + lb * uv[1].x + lc * uv[2].x) * z,
                            (la * uv[0].y + lb * uv[1].y + lc * uv[2].y) * z,
                        };
                    }
                    if (tex) {
                        gm_color texel = gm_texture_sample(tex, iuv);
                        if (texel.a == 0) continue;
                        color = gm_color_mul(color, texel);
                    }
                    // shaders
                    if (call_c) {
                        gm_vec3 f_pos = {
                            (la * w_tri.a.x + lb * w_tri.b.x + lc * w_tri.c.x) * z,
                            (la * w_tri.a.y + lb * w_tri.b.y + lc * w_tri.c.y) * z,
                            (la * w_tri.a.z + lb * w_tri.b.z + lc * w_tri.c.z) * z,
                        };
                        #ifdef GM_STATIC_SHADERS
                        GM_SHADERS(GM_STATIC_SHADERS)
                        #else
                        for (uint32_t i = 0; i < call_c; ++i)
                            color = calls[i].fp(color, f_pos, iuv, stri.shaderdata, calls[i].arg);
                        #endif
                    }

                    float alpha = (float)color.a / 255.0f;
                    if (alpha <= 0.0f)
                        continue;

                    float weight = gm_oit_weight(z, alpha);
                    float aw = alpha * weight;

                    gm_vec4 *acc = &cam->accum[index];

                    acc->r += (float)color.r * aw;
                    acc->g += (float)color.g * aw;
                    acc->b += (float)color.b * aw;
                    acc->a += aw;

                    revealance[index] *= 1.0f - alpha;

                    if (info)
                        ++info->transparent_accum;
                }
            }
        }
    }
}
static inline void gm_render_tri3(
    gm_renderpass pass,
    gm_camera *cam,
    gm_tri3 stri, gm_tri3 w_tri,
    gm_renderinfo *info,
    const gm_texture *tex,
    const gm_vec2 *uv,

    gm_shadercall *calls,
    uint32_t call_c
) {
    switch (pass) {
        case GM_PASS_TRANSPARENT:
            gm_render_tri3_trans(cam, stri, w_tri, info, tex, uv, calls, call_c);
            return;
        default: 
            gm_render_tri3_opaque(cam, stri, w_tri, info, tex, uv, calls, call_c);
            return;
    }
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

    size_t steps = (size_t)ceilf(GM_MAX(fabsf(dx), fabsf(dy)));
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

        t = GM_MAX(0.0f, GM_MIN(1.0f, t));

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


void gm_mesh_texture(gm_mesh *mesh, gm_texture *tex, gm_vec2 *uvs) {
    assert(mesh && tex && uvs);

    gm_vec2 *owned = malloc(sizeof(gm_vec2) * mesh->tri_c * 3);
    memcpy(owned, uvs, sizeof(gm_vec2) * mesh->tri_c * 3);
    free(mesh->uvs);

    mesh->uvs = owned;
    mesh->tex = tex;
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
            tri->ac, tri->bc, tri->cc, tri->shaderdata
        };

        gm_tri3 rotated = screenspace;
        if (call_c) {
            rotated.a = gm_affine_apply(&o2w, tri->a);
            rotated.b = gm_affine_apply(&o2w, tri->b);
            rotated.c = gm_affine_apply(&o2w, tri->c);
        }

        gm_vec2 tri_uv[3] = {GM_VEC2_NULL, GM_VEC2_NULL, GM_VEC2_NULL};
        if (mesh->uvs)
            memcpy(tri_uv, mesh->uvs + (tri - mesh->tris) * 3, sizeof(tri_uv));

        // Clip to frustum
        gm_vec3 clipped[GM_CLIP_MAX];
        gm_vec2 uv[GM_CLIP_MAX];
        gm_vec3 world[GM_CLIP_MAX];
        bool edge[GM_CLIP_MAX];
        uint32_t n = gm_clip_tri(screenspace, tri_uv, rotated, &frust, clipped, uv, world, edge);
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
                    gm_render_tri3(pass, cam, (gm_tri3) {
                        clipped[0], clipped[i], clipped[i + 1],
                        tri->ac, tri->bc, tri->cc,
                        tri->shaderdata
                    }, (gm_tri3) {
                        world[0], world[i], world[i + 1],
                        tri->ac, tri->bc, tri->cc,
                        tri->shaderdata
                    }, info, mesh->tex, (gm_vec2[]) {
                        uv[0], uv[i], uv[i + 1]
                    }, calls, call_c);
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
        float inv_w = 1.0f / GM_MAX(acc->a, 1e-5f);
        float cover = 1.0f - reveal;

        gm_color dst = gm_to_rgba(cam->fb.pixels[i]);
        cam->fb.pixels[i] = gm_rgba(
            (uint8_t)GM_MIN(255.0f, acc->r * inv_w * cover + dst.r * reveal),
            (uint8_t)GM_MIN(255.0f, acc->g * inv_w * cover + dst.g * reveal),
            (uint8_t)GM_MIN(255.0f, acc->b * inv_w * cover + dst.b * reveal),
            255
        );
    }
}
