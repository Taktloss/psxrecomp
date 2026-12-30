#include "stereo_depth.h"
#include <string.h>

#define GW STEREO_DEPTH_W
#define GH STEREO_DEPTH_H
static uint8_t s_cur[GW * GH];
static uint8_t s_ready[2][GW * GH];
static uint8_t s_over[2][GW * GH];   /* 255: 2D drawn over the scene (HUD); s_ready keeps the scene behind it */
static int s_pw[2] = {512, 512}, s_ph[2] = {256, 256};
static uint64_t s_gen = 0;
static uint32_t s_tris_cur = 0, s_tris_last = 0;
static int s_enabled = 0;
static int s_quad_pending = 0;
static uint8_t s_hud[GW * GH];
static uint32_t s_2dseq[GW * GH];
/* A small 2D sprite in the middle of the picture is a character/item standing in the world, not HUD: it must not
 * get its own zero-depth rectangle (that showed up as a frame around figures). HUD sits at the borders or is big. */
static int scene_sprite(int x0, int y0, int x1, int y1) {
    const int w = x1 - x0 + 1, h = y1 - y0 + 1;
    if (w > 42 || h > 42) return 0;
    const float cx = ((float)(x0 + x1) * 0.5f) / (float)GW, cy = ((float)(y0 + y1) * 0.5f) / (float)GH;
    return cx > 0.28f && cx < 0.74f && cy > 0.25f && cy < 0.88f;
}

/* Characters are 2D sprites: they carry the floor depth under them and look flat. Lift an inscribed oval of the sprite
 * (inset, so the transparent corners of its box do not shift with it) in front of the floor. */
static float s_sprite_boost = 0.0f;
void stereo_depth_set_sprite_boost(float b) { s_sprite_boost = b; }
static void sprite_pop(int x0, int y0, int x1, int y1) {
    const float cx = (float)(x0 + x1) * 0.5f, cy = (float)(y0 + y1) * 0.5f;
    const float rx = (float)(x1 - x0 + 1) * 0.40f, ry = (float)(y1 - y0 + 1) * 0.42f;
    if (rx < 1.0f || ry < 1.0f) return;
    const int add = (int)(s_sprite_boost * 127.0f + 0.5f);
    if (add <= 0) return;
    for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
        const float u = ((float)x - cx) / rx, v = ((float)y - cy) / ry;
        if (u * u + v * v > 1.0f) continue;
        uint8_t *d = &s_cur[y * GW + x];
        const int q = (*d ? *d : (int)(0.45f * 127.0f)) + add;
        *d = (uint8_t)(q > 255 ? 255 : q);
        s_hud[y * GW + x] = 0;
    }
}
static uint8_t s_layers[GW * GH];
static float s_menu_conv = 0.45f, s_menu_step = 0.30f;
void stereo_depth_set_menu(float conv, float step) { s_menu_conv = conv; s_menu_step = step; }
static uint32_t s_seq = 0, s_last3d = 0;
static int s_gte_source = 0;
void stereo_depth_set_gte_source(int on) { s_gte_source = on; }
static int s_gpu_tris = 0, s_gpu_2d = 0;
static uint64_t s_life_3d = 0, s_life_2d = 0;
uint64_t stereo_depth_life_3d(void) { return s_life_3d; }
uint64_t stereo_depth_life_2d(void) { return s_life_2d; }

void stereo_depth_set_enabled(int on) { s_enabled = on; }
int stereo_depth_enabled(void) { return s_enabled; }
uint32_t stereo_depth_last_tri_count(void) { return s_tris_last; }

static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static void raster(const int32_t x[3], const int32_t y[3], const int32_t z[3]) {
    /* depth must be positive and the three vertices sane */
    float t[3], fx[3], fy[3];
    for (int i = 0; i < 3; i++) {
        if (z[i] <= 16) return;            /* behind / at the camera */
        if (x[i] < -2048 || x[i] > 2048 || y[i] < -2048 || y[i] > 2048) return;
        t[i] = 2000.0f / (float)z[i];
        fx[i] = (float)x[i] * 0.5f;        /* picture px -> grid cells */
        fy[i] = (float)y[i] * 0.5f;
    }
    float minx = fx[0], maxx = fx[0], miny = fy[0], maxy = fy[0];
    for (int i = 1; i < 3; i++) {
        if (fx[i] < minx) minx = fx[i]; if (fx[i] > maxx) maxx = fx[i];
        if (fy[i] < miny) miny = fy[i]; if (fy[i] > maxy) maxy = fy[i];
    }
    int x0 = clampi((int)minx, 0, GW - 1), x1 = clampi((int)maxx + 1, 0, GW - 1);
    int y0 = clampi((int)miny, 0, GH - 1), y1 = clampi((int)maxy + 1, 0, GH - 1);
    if (maxx < 0 || minx > GW || maxy < 0 || miny > GH) return;
    if ((x1 - x0 + 1) * (y1 - y0 + 1) > GW * GH * 3 / 4) return;  /* full-screen backdrop: not geometry */
    float d = (fy[1] - fy[2]) * (fx[0] - fx[2]) + (fx[2] - fx[1]) * (fy[0] - fy[2]);
    if (d > -1e-6f && d < 1e-6f) {
        /* degenerate (edge-on): mark the cells under its vertices */
        for (int i = 0; i < 3; i++) {
            int cx = clampi((int)fx[i], 0, GW - 1), cy = clampi((int)fy[i], 0, GH - 1);
            int q = clampi((int)(t[i] * 127.0f + 0.5f), 1, 255);
            if (q > s_cur[cy * GW + cx]) s_cur[cy * GW + cx] = (uint8_t)q;
        }
        return;
    }
    float inv = 1.0f / d;
    for (int cy = y0; cy <= y1; cy++) {
        for (int cx = x0; cx <= x1; cx++) {
            float px = (float)cx + 0.5f, py = (float)cy + 0.5f;
            float a = ((fy[1] - fy[2]) * (px - fx[2]) + (fx[2] - fx[1]) * (py - fy[2])) * inv;
            float b = ((fy[2] - fy[0]) * (px - fx[2]) + (fx[0] - fx[2]) * (py - fy[2])) * inv;
            float c = 1.0f - a - b;
            /* cell centre inside, with a one-cell tolerance so thin slivers still mark */
            const float e = -0.02f;
            if (a < e || b < e || c < e) continue;
            float tv = a * t[0] + b * t[1] + c * t[2];
            int q = clampi((int)(tv * 127.0f + 0.5f), 1, 255);
            uint8_t *dst = &s_cur[cy * GW + cx];
            if (q > *dst) *dst = (uint8_t)q;       /* nearest (largest 1/z) wins */
            s_hud[cy * GW + cx] = 0;
        }
    }
}

void stereo_depth_note_tri(const int32_t x[3], const int32_t y[3], const int32_t z[3]) {
    if (!s_enabled || !s_gte_source) return;
    raster(x, y, z);
    s_tris_cur++;
    s_quad_pending = 1;
}
void stereo_depth_note_rtps_fifo(const int32_t x[3], const int32_t y[3], const int32_t z[3]) {
    if (!s_enabled || !s_gte_source) return;
    if (!s_quad_pending) return;
    s_quad_pending = 0;
    raster(x, y, z);
    s_tris_cur++;
}
void stereo_depth_note_non_projection(void) { s_quad_pending = 0; }


void stereo_depth_gpu_tri(const float x[3], const float y[3], const float z[3], int ox, int oy) {
    if (!s_enabled) return;
    if (z) {
        int32_t ix[3], iy[3], iz[3];
        for (int i = 0; i < 3; i++) { ix[i] = (int32_t)(x[i] - (float)ox); iy[i] = (int32_t)(y[i] - (float)oy); iz[i] = (int32_t)z[i]; }
        raster(ix, iy, iz);
        s_last3d = ++s_seq;
        s_gpu_tris++; s_life_3d++;
        return;
    }
    /* 2D triangle: reset the cells it covers (cell centre inside) */
    float fx[3], fy[3];
    for (int i = 0; i < 3; i++) { fx[i] = (x[i] - (float)ox) * 0.5f; fy[i] = (y[i] - (float)oy) * 0.5f; }
    float minx = fx[0], maxx = fx[0], miny = fy[0], maxy = fy[0];
    for (int i = 1; i < 3; i++) {
        if (fx[i] < minx) minx = fx[i]; if (fx[i] > maxx) maxx = fx[i];
        if (fy[i] < miny) miny = fy[i]; if (fy[i] > maxy) maxy = fy[i];
    }
    if (maxx < 0 || minx > GW || maxy < 0 || miny > GH) return;
    int x0 = clampi((int)minx, 0, GW - 1), x1 = clampi((int)maxx, 0, GW - 1);
    int y0 = clampi((int)miny, 0, GH - 1), y1 = clampi((int)maxy, 0, GH - 1);
    float d = (fy[1] - fy[2]) * (fx[0] - fx[2]) + (fx[2] - fx[1]) * (fy[0] - fy[2]);
    s_gpu_2d++; s_life_2d++; ++s_seq;
    if (scene_sprite(x0, y0, x1, y1)) { sprite_pop(x0, y0, x1, y1); return; }
    const int small = (x1 - x0 + 1) * (y1 - y0 + 1) < GW * GH / 10;   /* big areas are backdrop/panels: they stay flat */
    if (d > -1e-6f && d < 1e-6f) return;
    float inv = 1.0f / d;
    for (int cy = y0; cy <= y1; cy++) for (int cx = x0; cx <= x1; cx++) {
        float px = (float)cx + 0.5f, py = (float)cy + 0.5f;
        float a = ((fy[1] - fy[2]) * (px - fx[2]) + (fx[2] - fx[1]) * (py - fy[2])) * inv;
        float b = ((fy[2] - fy[0]) * (px - fx[2]) + (fx[0] - fx[2]) * (py - fy[2])) * inv;
        if (a < 0 || b < 0 || 1.0f - a - b < 0) continue;
        s_2dseq[cy * GW + cx] = s_seq; if (small && s_layers[cy * GW + cx] < 255) s_layers[cy * GW + cx]++;
    }
}
void stereo_depth_gpu_rect(int x, int y, int w, int h, int ox, int oy) {
    if (!s_enabled || w <= 0 || h <= 0) return;
    int x0 = clampi((x - ox) / 2, 0, GW - 1), x1 = clampi((x - ox + w - 1) / 2, 0, GW - 1);
    int y0 = clampi((y - oy) / 2, 0, GH - 1), y1 = clampi((y - oy + h - 1) / 2, 0, GH - 1);
    if (x - ox + w < 0 || y - oy + h < 0 || x - ox >= GW * 2 || y - oy >= GH * 2) return;
    s_gpu_2d++; s_life_2d++; ++s_seq;
    if (scene_sprite(x0, y0, x1, y1)) { sprite_pop(x0, y0, x1, y1); return; }
    const int small = (x1 - x0 + 1) * (y1 - y0 + 1) < GW * GH / 10;
    for (int cy = y0; cy <= y1; cy++) for (int cx = x0; cx <= x1; cx++) { s_2dseq[cy * GW + cx] = s_seq; if (small && s_layers[cy * GW + cx] < 255) s_layers[cy * GW + cx]++; }
}

static uint32_t s_last_pub_n = 0, s_skipped = 0;
static float s_tmax[2] = {1.0f, 1.0f};
float stereo_depth_tmax(int age) { return s_tmax[age ? 1 : 0]; }
static int s_flat;
/* Menu overlay on a held frame: publish a flat map (screen plane) so the panel is not warped by the last race frame. */
void stereo_depth_set_flat(int on) {
    s_flat = on;
    if (!on || !s_enabled) return;
    memset(s_ready[0], clampi((int)(0.45f * 127.0f + 0.5f), 1, 255), sizeof s_ready[0]);
    memcpy(s_ready[1], s_ready[0], sizeof s_ready[0]); memset(s_over, 0, sizeof s_over);
    if (!s_pw[0]) { s_pw[0] = s_pw[1] = 512; s_ph[0] = s_ph[1] = 256; }
    s_tmax[0] = s_tmax[1] = 0.45f;
    s_gen++;
}

void stereo_depth_frame_end(int pic_w, int pic_h) {
    if (!s_enabled || s_flat) return;
    /* A present without new guest drawing (50 Hz game on a 60 Hz clock) or a present in the middle of a frame
     * must not replace the map: keep accumulating and keep the previous map. */
    if (s_seq == 0) return;
    const uint32_t n3d = (uint32_t)s_gpu_tris;
    if (s_last_pub_n > 150 && n3d < s_last_pub_n * 35u / 100u && s_skipped < 4) { s_skipped++; return; }
    s_skipped = 0; s_last_pub_n = n3d;
    /* shift history */
    memcpy(s_ready[1], s_ready[0], sizeof s_ready[0]); memcpy(s_over[1], s_over[0], sizeof s_over[0]);
    s_pw[1] = s_pw[0]; s_ph[1] = s_ph[0];
    /* Fill holes (the half of a quad only seen as one triangle, gaps between tiles): a few rounds of
     * "empty cell takes the largest 4-neighbour". Growth stays small, so the far background stays empty. */
    static uint8_t tmp[GW * GH];
    memcpy(s_ready[0], s_cur, sizeof s_cur);
    for (int it = 0; it < 6; it++) {
        memcpy(tmp, s_ready[0], sizeof tmp);
        for (int y = 0; y < GH; y++) for (int x = 0; x < GW; x++) {
            if (tmp[y * GW + x] || s_hud[y * GW + x]) continue;
            uint8_t v = 0;
            if (x > 0 && tmp[y * GW + x - 1] > v) v = tmp[y * GW + x - 1];
            if (x < GW - 1 && tmp[y * GW + x + 1] > v) v = tmp[y * GW + x + 1];
            if (y > 0 && tmp[(y - 1) * GW + x] > v) v = tmp[(y - 1) * GW + x];
            if (y < GH - 1 && tmp[(y + 1) * GW + x] > v) v = tmp[(y + 1) * GW + x];
            s_ready[0][y * GW + x] = v;
        }
    }
    /* 2D drawn after the last 3D triangle of the frame is HUD: screen plane. Earlier 2D is scene sprite. */
    memset(s_over[0], 0, sizeof s_over[0]);
    /* One cell wider: a glyph that only touches a cell must not lose its edge to the scene beside it. */
    if (s_gpu_tris) for (int y = 0; y < GH; y++) for (int x = 0; x < GW; x++) {
        if (s_2dseq[y * GW + x] <= s_last3d) continue;
        for (int j = y > 0 ? y - 1 : 0; j <= y + 1 && j < GH; j++)
            for (int i = x > 0 ? x - 1 : 0; i <= x + 1 && i < GW; i++) s_over[0][j * GW + i] = 255;
    }
    if (s_gpu_tris == 0) {
        /* 2D-only frame (menu): depth by number of cards stacked on a cell. 1 = background (behind the screen),
         * 2 = on the screen plane, 3+ = in front. A 3x3 box blur keeps the edges soft. */
        static uint8_t lay[GW * GH];
        for (int y = 0; y < GH; y++) for (int x = 0; x < GW; x++) {
            int i = y * GW + x;
            /* Smooth curved backdrop only (centre nearer than the edges). Per-element layers produced double edges
             * because glyph boxes contain background pixels, so they are not used. */
            float u = ((float)x + 0.5f) / (float)GW * 2.0f - 1.0f, v = ((float)y + 0.5f) / (float)GH * 2.0f - 1.0f;
            float t = s_menu_conv + s_menu_step * (1.0f - 0.75f * u * u - 0.25f * v * v) - 0.5f * s_menu_step;
            lay[i] = (uint8_t)clampi((int)(t * 127.0f + 0.5f), 1, 255);
        }
        memcpy(s_ready[0], lay, sizeof lay);   /* sharp edges: the presenter searches along the shift */
    }
    s_pw[0] = pic_w > 0 ? pic_w : 512; s_ph[0] = pic_h > 0 ? pic_h : 256;
    memset(s_cur, 0, sizeof s_cur); memset(s_hud, 0, sizeof s_hud); memset(s_2dseq, 0, sizeof s_2dseq); memset(s_layers, 0, sizeof s_layers); s_seq = 0; s_last3d = 0;
    s_tris_last = s_tris_cur + (uint32_t)s_gpu_tris; s_gpu_tris = 0; s_gpu_2d = 0;
    s_tris_cur = 0; s_tris_cur = 0; s_quad_pending = 0;
    s_tmax[1] = s_tmax[0];
    { int mx = 0; for (int i = 0; i < GW * GH; i++) if (s_ready[0][i] > mx) mx = s_ready[0][i]; s_tmax[0] = mx > 0 ? (float)mx / 127.0f : 1.0f; }
    s_gen++;
}

const uint8_t *stereo_depth_get(int age, int *pic_w, int *pic_h, uint64_t *generation) {
    if (!s_gen) return NULL;
    if (age < 0) age = 0; if (age > 1) age = 1;
    if (pic_w) *pic_w = s_pw[age];
    if (pic_h) *pic_h = s_ph[age];
    if (generation) *generation = s_gen;
    return s_ready[age];
}
const uint8_t *stereo_depth_overlay(int age) { return s_over[age > 0 ? 1 : 0]; }
