/* The store of textures enlarged while the game runs. */
#include "hd_texture_auto.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <set>

namespace {
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
constexpr size_t kBudget = 64u << 20;
std::vector<uint16_t> vram(1024 * 512);

struct Rect { int u0, v0, u1, v1; };   /* inclusive texels */
HdTextureDrawQuery query(Rect r, int depth = 0, int page = 5, int clut_y = 480) {
    HdTextureDrawQuery q{};
    q.page_x = uint16_t(page * 64); q.depth = uint8_t(depth);
    q.u_first = uint8_t(r.u0); q.v_first = uint8_t(r.v0); q.u_last = uint8_t(r.u1); q.v_last = uint8_t(r.v1);
    q.clut_y = uint16_t(clut_y); q.vram = vram.data(); q.vram_word_count = vram.size();
    return q;
}
void palette(HdTextureAuto& a, int y, int seed) {
    for (int i = 0; i < 256; ++i) vram[size_t(y) * 1024 + i] = uint16_t(0x8000 * (i % 5 == 0) | ((i * 997 + seed * 71 + 1) & 0x7FFF));
    a.invalidate(0, y, 256, 1);
}
/* Fill texels u0.. of 4-bit page 5 with a pattern. */
void paint(HdTextureAuto& a, Rect r, int seed) {
    for (int v = r.v0; v <= r.v1; ++v) for (int w = r.u0 / 4; w <= r.u1 / 4; ++w)
        vram[size_t(v) * 1024 + 320 + w] = uint16_t((w * 7919 + v * 104729 + seed * 1299709) >> 3);
    a.invalidate(320 + r.u0 / 4, r.v0, r.u1 / 4 - r.u0 / 4 + 1, r.v1 - r.v0 + 1);
}
void setup(HdTextureAuto& a) {
    std::fill(vram.begin(), vram.end(), uint16_t(0)); a.reset();
    palette(a, 480, 1); palette(a, 481, 2); paint(a, {0, 0, 255, 255}, 1);
}
bool see(HdTextureAuto& a, Rect r, HdAutoImage& out, int clut_y = 480) {
    return a.lookup(query(r, 0, 5, clut_y), true, out);
}
/* Draw an area for some frames, letting the worker finish; is it enlarged? */
bool settle(HdTextureAuto& a, Rect r, HdAutoImage& out, int frames = 6, int clut_y = 480) {
    bool found = false;
    for (int i = 0; i < frames; ++i) { found = see(a, r, out, clut_y); a.frame(); a.wait_idle(); }
    return found;
}
std::set<uint64_t> on_gpu;
bool resident(uint64_t key) { return on_gpu.count(key) != 0; }
}

int main() {
    const Rect tile{32, 16, 63, 47};
    HdAutoImage image, other;
    {   /* appears after four quiet frames, with the right cut and factor */
        HdTextureAuto a(4, kBudget); setup(a);
        for (unsigned i = 0; i < kHdAutoQuietFrames; ++i) { CHECK(!see(a, tile, image)); a.frame(); a.wait_idle(); }
        CHECK(a.stats().queued == 0);
        CHECK(!see(a, tile, image)); a.wait_idle();
        CHECK(see(a, tile, image));
        CHECK(image.width == 128 && image.height == 128 && image.rgba && image.rgba->size() == 128u * 128 * 4);
        CHECK(image.origin_u == 32 && image.origin_v == 16 && image.source_width == 32 && image.source_height == 32);
        CHECK((image.key >> 62) == 1);
        CHECK(a.stats().queued == 1 && a.stats().enlarged == 1 && a.stats().ready == 1);

        /* Another CLUT is another texture; both stay. */
        CHECK(settle(a, tile, other, 6, 481) && other.key != image.key);
        CHECK(see(a, tile, other) && other.key == image.key);

        /* New pixels: gone at once. Old pixels back: there without new work. */
        const uint64_t before = image.key, queued = a.stats().queued;
        for (int i = 0; i < 200; ++i) { see(a, tile, image); a.frame(); }
        paint(a, tile, 9); CHECK(!see(a, tile, image));
        paint(a, tile, 1); CHECK(see(a, tile, image) && image.key == before);
        CHECK(a.stats().queued == queued);
        /* A change of the palette words alone counts too. */
        for (int i = 0; i < 200; ++i) { see(a, tile, image); a.frame(); }
        palette(a, 480, 7); CHECK(!see(a, tile, image));
        CHECK(settle(a, tile, image) && image.key != before);
        /* reset() alone forgets no finished picture. */
        a.reset(); CHECK(see(a, tile, other) && other.key == image.key);
    }
    {   /* triangles of one surface share a picture, touching tiles do not */
        HdTextureAuto a(2, kBudget); setup(a);
        const Rect left{32, 16, 60, 47}, right{35, 18, 63, 47}, beside{64, 16, 95, 47};
        for (int i = 0; i < 6; ++i) { see(a, left, image); see(a, right, other); see(a, beside, other); a.frame(); a.wait_idle(); }
        CHECK(see(a, left, image) && see(a, right, other) && image.key == other.key);
        CHECK(image.source_width == 32 && image.origin_u == 32 && image.width == 64);
        CHECK(see(a, beside, other) && other.key != image.key && other.origin_u == 64 && other.source_width == 32);
        CHECK(a.stats().areas == 2 && a.stats().queued == 2);
        /* The neighbour's colors do not reach into the tile. */
        const auto alone = *image.rgba;
        paint(a, beside, 5);
        CHECK(settle(a, left, image) && *image.rgba == alone);
        /* While an area grows, what was sharp stays sharp. */
        const Rect wide{40, 20, 80, 40};
        see(a, wide, other); CHECK(see(a, left, image) && *image.rgba == alone);
    }
    {   /* what keeps changing keeps its original look until it calms down */
        HdTextureAuto a(4, kBudget); setup(a);
        CHECK(settle(a, tile, image));
        for (int change = 0; change < 8; ++change) {
            palette(a, 480, 20 + change % 2);
            for (int i = 0; i < 10; ++i) {
                const bool sharp = see(a, tile, image);
                if (change >= 3) CHECK(!sharp);
                a.frame(); a.wait_idle();
            }
        }
        CHECK(a.stats().held_back > 0);
        const uint64_t queued = a.stats().queued;
        for (int i = 0; i < 80; ++i) { CHECK(!see(a, tile, image)); a.frame(); }
        CHECK(a.stats().queued == queued);
        CHECK(settle(a, tile, image, 30));
    }
    {   /* changes while the worker is busy never show an old picture */
        HdTextureAuto a(4, kBudget); setup(a);
        const Rect all{0, 0, 255, 255};
        for (int round = 0; round < 6; ++round) {
            for (int i = 0; i < 120; ++i) { see(a, all, image); a.frame(); }
            round & 1 ? a.reset() : (void)0;
            paint(a, all, 100 + round); CHECK(!see(a, all, image));
        }
        CHECK(settle(a, all, image, 130));
        HdTextureAuto fresh(4, kBudget); fresh.reset();
        CHECK(settle(fresh, all, other) && *other.rgba == *image.rgba && other.key == image.key);
    }
    {   /* drawing for presentation only starts no work */
        HdTextureAuto a(4, kBudget); setup(a);
        for (int i = 0; i < 20; ++i) { CHECK(!a.lookup(query(tile), false, image)); a.frame(); }
        CHECK(a.stats().queued == 0);
    }
    {   /* 15-bit pages, bad queries and pages past the edge of VRAM */
        HdTextureAuto a(4, kBudget); setup(a);
        for (int i = 0; i < 20; ++i) {
            CHECK(!a.lookup(query(tile, 2), true, image));
            CHECK(!a.lookup(query({0, 0, 255, 255}, 1, 15), true, image));
            CHECK(!a.lookup(query({9, 0, 3, 7}), true, image));
            a.frame(); a.wait_idle();
        }
        CHECK(a.stats().queued == 0);
        for (int i = 0; i < 6; ++i) { a.lookup(query(tile, 1), true, image); a.frame(); a.wait_idle(); }
        CHECK(a.lookup(query(tile, 1), true, image) && image.width == 128);   /* 8 bit */
    }
    {   /* bounded memory; a picture the renderer holds needs no copy here */
        const size_t one = 128u * 128 * 4, budget = one * 3;
        HdTextureAuto a(4, budget, resident); setup(a);
        std::vector<uint64_t> keys;
        for (int i = 0; i < 6; ++i) {
            const Rect r{i * 32, 64, i * 32 + 31, 95};
            CHECK(settle(a, r, image) && image.rgba);
            keys.push_back(image.key); on_gpu.insert(image.key);
            CHECK(a.stats().bytes <= budget);
        }
        const uint64_t queued = a.stats().queued;
        CHECK(see(a, {0, 64, 31, 95}, image) && !image.rgba && image.key == keys[0] && image.width == 128);
        CHECK(a.stats().queued == queued);
        on_gpu.clear();   /* evicted there as well: computed again */
        CHECK(settle(a, {0, 64, 31, 95}, image) && image.rgba && image.key == keys[0]);
        CHECK(a.stats().queued == queued + 1);
    }
    {   /* ending with a full queue is quick */
        auto a = std::make_unique<HdTextureAuto>(4, kBudget); setup(*a);
        for (int f = 0; f < 6; ++f) {
            for (int v = 0; v < 256; v += 16) for (int u = 0; u < 256; u += 16) see(*a, {u, v, u + 15, v + 15}, image);
            a->frame();
        }
        CHECK(a->stats().waiting <= 64);
        const auto start = std::chrono::steady_clock::now();
        a.reset();
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
    }
    std::puts("hd_texture_auto_test: ok");
    /* The process may end while the worker is busy (run under ASan). */
    static HdTextureAuto last(4, kBudget); setup(last);
    for (int f = 0; f < 6; ++f) {
        for (int v = 0; v < 256; v += 64) see(last, {0, v, 255, v + 63}, image);
        last.frame();
    }
    CHECK(last.stats().waiting > 0);
    std::exit(0);
}
