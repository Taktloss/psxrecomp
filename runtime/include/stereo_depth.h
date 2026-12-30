/* Stereo depth map from GTE projections (game-agnostic).
 * Every RTPT projects one triangle (and an RTPS right after it the second
 * triangle of a quad). The projected screen position and depth are rasterised
 * into a small inverse-depth grid; the presenter reads the grid of the finished
 * frame to shift the picture per eye. Host-only: guest state is never touched. */
#ifndef PSX_STEREO_DEPTH_H
#define PSX_STEREO_DEPTH_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define STEREO_DEPTH_W 256   /* 2x2 picture pixels per cell, 512x256 picture */
#define STEREO_DEPTH_H 128
/* Called from the GTE: screen X/Y (picture pixels) and SZ of the three vertices. */
void stereo_depth_note_tri(const int32_t x[3], const int32_t y[3], const int32_t z[3]);
/* RTPS after an RTPT: the quad's second triangle is v1,v2,v3 of the FIFO. */
void stereo_depth_note_rtps_fifo(const int32_t x[3], const int32_t y[3], const int32_t z[3]);
void stereo_depth_note_non_projection(void);
/* Renderer-side (preferred): every triangle/rect the GPU backend is asked to draw, in draw order.
 * z != NULL: a 3D (PGXP) triangle with SZ per vertex. z == NULL: 2D, which resets the covered
 * cells to "screen plane" (HUD, text, sprites drawn over the scene). ox/oy: draw offset. */
void stereo_depth_gpu_tri(const float x[3], const float y[3], const float z[3], int ox, int oy);
void stereo_depth_gpu_rect(int x, int y, int w, int h, int ox, int oy);
void stereo_depth_set_gte_source(int on);
/* 2D-only frames (menus): layer the cards by draw order. conv = 1/z of the screen plane (as the presenter uses),
 * step = depth per layer (menu background one layer behind the screen, panels on it, text in front). */
void stereo_depth_set_menu(float conv, float step);
/* extra nearness of small in-world 2D sprites (characters), in t units (1/z scale) */
void stereo_depth_set_sprite_boost(float b);
/* Presenter: one fresh frame has been shown. Publishes the geometry seen since the previous call. */
void stereo_depth_set_flat(int on);   /* menu overlay: publish a flat map and hold it */
void stereo_depth_frame_end(int pic_w, int pic_h);
/* Latest published map (STEREO_DEPTH_W*STEREO_DEPTH_H bytes, 0 = no geometry, else
 * round(127 * 2000 / SZ) clamped 1..255), picture size it covers, generation count.
 * `age` 0 = newest completed frame, 1 = the one before. Returns NULL before the first. */
const uint8_t *stereo_depth_get(int age, int *pic_w, int *pic_h, uint64_t *generation);
/* Same grid: 255 where 2D was drawn over the finished scene (HUD, text). It belongs on the screen plane. */
const uint8_t *stereo_depth_overlay(int age);
uint32_t stereo_depth_last_tri_count(void);
float stereo_depth_tmax(int age);   /* largest inverse depth (t = 2000/z) of the map, for the shift search range */
void stereo_depth_set_enabled(int on);
int stereo_depth_enabled(void);
#ifdef __cplusplus
}
#endif
#endif
