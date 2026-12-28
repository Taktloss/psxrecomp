/* Enlarging one texture: exact size, discrete alpha classes, no dark fringes,
 * no seam between separately enlarged pieces. */
#include "hd_texture_enlarge.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>

namespace {
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using Pixel = std::array<uint8_t, 4>;
using Paint = std::function<Pixel(int, int)>;   /* coordinates may be negative: the border */
constexpr int B = kHdEnlargeBorder;

std::vector<uint8_t> image(int w, int h, const Paint& paint) {
    std::vector<uint8_t> out;
    for (int y = -B; y < h + B; ++y) for (int x = -B; x < w + B; ++x)
        for (uint8_t c : paint(x, y)) out.push_back(c);
    return out;
}
std::vector<uint8_t> enlarge(int w, int h, unsigned f, const Paint& paint) {
    std::vector<uint8_t> out;
    CHECK(hd_texture_enlarge(image(w, h, paint).data(), w, h, f, out));
    CHECK(out.size() == size_t(w) * h * f * f * 4);
    for (size_t i = 3; i < out.size(); i += 4) CHECK(out[i] == 0 || out[i] == 128 || out[i] == 255);
    return out;
}
Pixel noise(int x, int y) {
    uint32_t v = uint32_t(x + 64) * 2654435761u ^ uint32_t(y + 64) * 40503u;
    v ^= v >> 13; v *= 1274126177u; v ^= v >> 16;
    static const uint8_t classes[4] = {0, 128, 255, 255};
    const uint8_t a = classes[(v >> 24) & 3];
    return {uint8_t(a ? v : 0), uint8_t(a ? v >> 8 : 0), uint8_t(a ? v >> 16 : 0), a};
}
}

int main() {
    std::vector<uint8_t> out;
    const auto plain = image(4, 4, [](int, int) { return Pixel{1, 2, 3, 255}; });
    CHECK(!hd_texture_enlarge(plain.data(), 4, 4, 3, out));
    CHECK(!hd_texture_enlarge(plain.data(), 0, 4, 2, out));
    CHECK(!hd_texture_enlarge(plain.data(), 4, 0, 2, out));
    CHECK(!hd_texture_enlarge(nullptr, 4, 4, 2, out));

    for (unsigned f : {2u, 4u}) {
        for (const Pixel p : {Pixel{200, 17, 255, 255}, Pixel{9, 130, 77, 128}, Pixel{0, 0, 0, 0}, Pixel{0, 0, 0, 255}}) {
            const auto r = enlarge(17, 5, f, [&](int, int) { return p; });
            for (size_t i = 0; i < r.size(); ++i) CHECK(r[i] == p[i % 4]);
        }
        /* White next to cutout, whose hidden color is black. */
        const auto white = enlarge(16, 16, f, [](int x, int y) {
            return x + y < 16 ? Pixel{255, 255, 255, 255} : Pixel{0, 0, 0, 0}; });
        size_t seen = 0;
        for (size_t i = 0; i < white.size(); i += 4) if (white[i + 3]) {
            ++seen; CHECK(white[i] >= 250 && white[i + 1] >= 250 && white[i + 2] >= 250);
        }
        CHECK(seen > 0 && seen < white.size() / 4);

        /* A slanted edge: fewer pixels on the wrong side of the ideal line
         * than plain repetition leaves. */
        const auto inside = [](double x, double y) { return y < 4 + x * 0.5; };
        const auto edge = enlarge(32, 32, f, [&](int x, int y) {
            return inside(x + .5, y + .5) ? Pixel{255, 255, 255, 255} : Pixel{0, 0, 0, 0}; });
        size_t wrong = 0, repeated = 0;
        for (unsigned y = 0; y < 32 * f; ++y) for (unsigned x = 0; x < 32 * f; ++x) {
            const bool ideal = inside((x + .5) / f, (y + .5) / f);
            wrong += (edge[(size_t(y) * 32 * f + x) * 4 + 3] != 0) != ideal;
            repeated += inside(x / f + .5, y / f + .5) != ideal;
        }
        std::printf("slanted edge %ux: %zu wrong, repetition %zu\n", f, wrong, repeated);
        CHECK(wrong < repeated);

        /* Opaque red beside semitransparent blue: neither bleeds. */
        const auto two = enlarge(16, 16, f, [](int x, int y) {
            return (x * 2 + y) < 24 ? Pixel{255, 0, 0, 255} : Pixel{0, 0, 255, 128}; });
        size_t red = 0, blue = 0;
        for (size_t i = 0; i < two.size(); i += 4) {
            if (two[i + 3] == 255) { ++red; CHECK(two[i] >= 250 && two[i + 2] <= 5); }
            else { ++blue; CHECK(two[i + 3] == 128 && two[i] <= 5 && two[i + 2] >= 250); }
        }
        CHECK(red && blue);

        /* Two opaque colors, one brighter in red and green, the other in blue:
         * every pixel lies between them. A third color would be a rim. */
        const std::array<double, 3> yellow{230, 220, 110}, sky{30, 90, 170};
        const std::function<bool(int, int)> edges[3] = {
            [](int x, int) { return x < 8; }, [](int x, int y) { return x * 2 + y < 24; },
            [](int x, int y) { return (x >> 2) + (y >> 2) < 4; }};
        for (const auto& first : edges) {
            const auto r = enlarge(16, 16, f, [&](int x, int y) {
                return first(x, y) ? Pixel{230, 220, 110, 255} : Pixel{30, 90, 170, 255}; });
            double worst = 0;
            for (size_t i = 0; i < r.size(); i += 4) {
                double along = 0, length = 0;
                for (int c = 0; c < 3; ++c) {
                    along += (r[i + c] - yellow[c]) * (sky[c] - yellow[c]);
                    length += (sky[c] - yellow[c]) * (sky[c] - yellow[c]);
                }
                along = std::min(1., std::max(0., along / length));
                for (int c = 0; c < 3; ++c)
                    worst = std::max(worst, std::abs(r[i + c] - (yellow[c] + along * (sky[c] - yellow[c]))));
            }
            std::printf("two colors %ux: %.1f levels off\n", f, worst);
            CHECK(worst <= 6);
        }
        /* Three colors at a corner: no channel leaves the range they span. */
        const auto corner = enlarge(16, 16, f, [](int x, int y) {
            return y < 8 ? Pixel{200, 60, 90, 255} : x < 8 ? Pixel{70, 190, 60, 255} : Pixel{90, 80, 210, 255}; });
        for (size_t i = 0; i < corner.size(); i += 4)
            CHECK(corner[i] >= 69 && corner[i] <= 201 && corner[i + 1] >= 59 && corner[i + 1] <= 191 &&
                  corner[i + 2] >= 59 && corner[i + 2] <= 211);

        /* Two pieces with each other in their borders equal the whole. */
        const auto whole = enlarge(32, 24, f, noise);
        CHECK(whole == enlarge(32, 24, f, noise));
        const auto left = enlarge(13, 24, f, noise);
        const auto right = enlarge(19, 24, f, [](int x, int y) { return noise(x + 13, y); });
        const auto top = enlarge(32, 7, f, noise);
        const auto bottom = enlarge(32, 17, f, [](int x, int y) { return noise(x, y + 7); });
        for (size_t y = 0; y < 24 * f; ++y) for (size_t x = 0; x < 32 * f; ++x) for (size_t c = 0; c < 4; ++c) {
            const uint8_t want = whole[(y * 32 * f + x) * 4 + c];
            CHECK(want == (x < 13 * f ? left[(y * 13 * f + x) * 4 + c] : right[(y * 19 * f + x - 13 * f) * 4 + c]));
            CHECK(want == (y < 7 * f ? top[(y * 32 * f + x) * 4 + c] : bottom[((y - 7 * f) * 32 * f + x) * 4 + c]));
        }
    }
    const Paint photo = [](int x, int y) { Pixel p = noise(x, y); p[3] = 255; return p; };
    for (const Paint& paint : {photo, Paint(noise)}) {
        const auto source = image(256, 32, paint);
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < 10; ++i) CHECK(hd_texture_enlarge(source.data(), 256, 32, 4, out));
        std::printf("256x32 at 4x: %.2f ms\n",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 10);
    }
    std::puts("hd_texture_enlarge_test: ok");
}
