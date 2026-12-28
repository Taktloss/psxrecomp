#include "hd_texture_enlarge.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace {
constexpr int kBorder = static_cast<int>(kHdEnlargeBorder);
/* Filter taps reach this many texels, a color this many further for a texel
 * of its own class (fill). Together with the neighbourhood they stay within
 * the border. */
constexpr int kReach = 3, kTaps = 2 * kReach + 1, kFill = 4;
constexpr int kMargin = kReach + 1;
static_assert(kTaps == 7, "resample() spells its taps out");
static_assert(kReach + kFill <= kBorder, "border too small");

struct Kernel { std::array<std::array<float, kTaps>, 4> phase{}; };
struct Kernels { Kernel smooth, rounded, linear; };

double cubic(double x) {   /* Keys, a = -0.5 */
    x = std::fabs(x);
    if (x < 1) return (1.5 * x - 2.5) * x * x + 1;
    if (x < 2) return ((-0.5 * x + 2.5) * x - 4) * x + 2;
    return 0;
}
/* Weights of the texels around the one an output pixel lies in. The rounded
 * kernel is the soft one blurred by 0.45 texels: without it the steps of the
 * small picture would survive along slanted edges. */
Kernels make_kernels(int factor) {
    Kernels k;
    const double sigma = factor * 0.45;
    const int reach = static_cast<int>(std::ceil(sigma * 2));
    for (int phase = 0; phase < factor; ++phase) {
        std::array<double, kTaps> smooth{}, rounded{}, linear{};
        for (int tap = -kReach; tap <= kReach; ++tap) {
            const double at = (phase + 0.5) / factor - 0.5;
            smooth[tap + kReach] = cubic(tap - at);
            linear[tap + kReach] = std::max(0.0, 1 - std::fabs(tap - at));
            for (int s = -reach; s <= reach; ++s)
                rounded[tap + kReach] += std::exp(-0.5 * (s / sigma) * (s / sigma)) *
                    cubic(tap - (at + static_cast<double>(s) / factor));
        }
        const auto store = [phase](const std::array<double, kTaps>& from, Kernel& to) {
            double sum = 0;
            for (double w : from) sum += w;
            for (int i = 0; i < kTaps; ++i) to.phase[phase][i] = static_cast<float>(from[i] / sum);
        };
        store(smooth, k.smooth); store(rounded, k.rounded); store(linear, k.linear);
    }
    return k;
}

struct Offset { int dx, dy, distance; };
/* Texels around one, nearest first. */
std::vector<Offset> fill_offsets() {
    std::vector<Offset> all;
    for (int dy = -kFill; dy <= kFill; ++dy) for (int dx = -kFill; dx <= kFill; ++dx)
        if (dx || dy) all.push_back({dx, dy, dx * dx + dy * dy});
    std::sort(all.begin(), all.end(), [](const Offset& a, const Offset& b) { return a.distance < b.distance; });
    return all;
}

/* One channel of the source with kMargin texels around the image. */
struct Plane {
    int width, height;   /* of the image, without margin */
    std::vector<float> data;
    Plane(int w, int h) : width(w), height(h), data(size_t(w + 2 * kMargin) * (h + 2 * kMargin)) {}
    int stride() const { return width + 2 * kMargin; }
    float* row(int y) { return data.data() + size_t(y + kMargin) * stride() + kMargin; }
    const float* row(int y) const { return data.data() + size_t(y + kMargin) * stride() + kMargin; }
};

/* Source rows from..to-1. */
void resample(const Plane& in, const Kernel& kernel, int factor, int from, int to, std::vector<float>& out) {
    const int width = in.width, out_width = width * factor;
    out.resize(size_t(out_width) * (to - from) * factor);
    std::vector<float> line(size_t(width) + 2 * kReach);
    float* const middle = line.data() + kReach;
    for (int y = from; y < to; ++y) for (int py = 0; py < factor; ++py) {
        std::fill(line.begin(), line.end(), 0.f);
        for (int tap = -kReach; tap <= kReach; ++tap) {
            const float w = kernel.phase[py][tap + kReach];
            if (w == 0) continue;
            const float* source = in.row(y + tap);
            for (int x = -kReach; x < width + kReach; ++x) middle[x] += w * source[x];
        }
        float* target = out.data() + (size_t(y - from) * factor + py) * out_width;
        for (int px = 0; px < factor; ++px) {
            const auto& k = kernel.phase[px];
            for (int x = 0; x < width; ++x) {
                const float* m = middle + x;
                target[x * factor + px] = k[0] * m[-3] + k[1] * m[-2] + k[2] * m[-1] + k[3] * m[0] +
                                          k[4] * m[1] + k[5] * m[2] + k[6] * m[3];
            }
        }
    }
}

/* Plain comparisons: these vectorize without -ffast-math. */
inline float smaller(float a, float b) { return a < b ? a : b; }
inline float larger(float a, float b) { return a > b ? a : b; }
inline float clamped(float v, float least, float most) { return smaller(larger(v, least), most); }

template <class Pick> Plane neighbourhood(const Plane& in, Pick pick) {
    Plane across(in.width, in.height), out(in.width, in.height);
    for (int y = -kMargin; y < in.height + kMargin; ++y) {
        const float* s = in.row(y); float* d = across.row(y);
        for (int x = 1 - kMargin; x < in.width + kMargin - 1; ++x) d[x] = pick(pick(s[x - 1], s[x]), s[x + 1]);
    }
    for (int y = 1 - kMargin; y < in.height + kMargin - 1; ++y) {
        const float *a = across.row(y - 1), *b = across.row(y), *c = across.row(y + 1); float* d = out.row(y);
        for (int x = -kMargin; x < in.width + kMargin; ++x) d[x] = pick(pick(a[x], b[x]), c[x]);
    }
    return out;
}
}

bool hd_texture_enlarge(const uint8_t* source, uint32_t width, uint32_t height,
                        unsigned factor, std::vector<uint8_t>& out) {
    if (!source || !width || !height || width > 1024 || height > 1024 || (factor != 2 && factor != 4)) return false;
    static const Kernels two = make_kernels(2), four = make_kernels(4);
    /* Never destroyed: a worker may still enlarge while the process exits. */
    static const std::vector<Offset>& offsets = *new std::vector<Offset>(fill_offsets());
    const Kernels& kernels = factor == 2 ? two : four;
    const int w = static_cast<int>(width), h = static_cast<int>(height), f = static_cast<int>(factor);
    const ptrdiff_t stride = w + 2 * kBorder;
    const auto at = [&](int x, int y) { return source + ((y + kBorder) * stride + x + kBorder) * 4; };
    static constexpr uint8_t kClasses[3] = {0, 128, 255};
    const auto class_of = [](uint8_t alpha) { return alpha == 0 ? 0 : alpha == 255 ? 2 : 1; };

    bool present[3]{};
    for (int y = -kReach; y < h + kReach; ++y) for (int x = -kReach; x < w + kReach; ++x)
        present[class_of(at(x, y)[3])] = true;
    const int classes = present[0] + present[1] + present[2];
    const size_t pixels = size_t(w) * h * f * f;
    out.assign(pixels * 4, 0);

    /* The class with the largest share of the softly enlarged picture. */
    std::vector<uint8_t> chosen(pixels);
    std::vector<float> share, best;
    for (int c = 0; c < 3; ++c) {
        if (!present[c]) continue;
        if (classes == 1) { std::fill(chosen.begin(), chosen.end(), uint8_t(c)); break; }
        Plane mask(w, h);
        for (int y = -kMargin; y < h + kMargin; ++y) for (int x = -kMargin; x < w + kMargin; ++x)
            mask.row(y)[x] = class_of(at(x, y)[3]) == c ? 1.f : 0.f;
        resample(mask, kernels.rounded, f, 0, h, share);
        if (best.empty()) { best = share; std::fill(chosen.begin(), chosen.end(), uint8_t(c)); continue; }
        for (size_t i = 0; i < pixels; ++i) if (share[i] > best[i]) { best[i] = share[i]; chosen[i] = uint8_t(c); }
    }

    std::array<std::vector<float>, 3> smooth, rounded, low, high;
    for (int c = 1; c < 3; ++c) {   /* cutout has no color */
        if (!present[c]) continue;
        /* Texels of other classes take the color of the nearest texels of
         * this one, so hidden or foreign colors never reach an edge. */
        std::array<Plane, 3> color{Plane(w, h), Plane(w, h), Plane(w, h)};
        for (int y = -kMargin; y < h + kMargin; ++y) for (int x = -kMargin; x < w + kMargin; ++x) {
            const uint8_t* own = at(x, y);
            if (class_of(own[3]) == c) { for (int i = 0; i < 3; ++i) color[i].row(y)[x] = own[i]; continue; }
            int sum[3]{}, count = 0, nearest = 0;
            for (const Offset& o : offsets) {
                if (count && o.distance > nearest) break;
                const uint8_t* other = at(x + o.dx, y + o.dy);
                if (class_of(other[3]) != c) continue;
                nearest = o.distance;
                for (int i = 0; i < 3; ++i) sum[i] += other[i];
                ++count;
            }
            if (count) for (int i = 0; i < 3; ++i) color[i].row(y)[x] = static_cast<float>(sum[i]) / count;
        }
        std::vector<Plane> minima, maxima;
        for (const Plane& plane : color) {
            minima.push_back(neighbourhood(plane, smaller));
            maxima.push_back(neighbourhood(plane, larger));
        }
        /* The channel that differs most decides where an edge runs, for all
         * three: on their own they would cross it at different places and
         * leave a rim in a color of neither side. Blocks without branches,
         * for the vectorizer. */
        constexpr size_t kBlock = 256;
        const size_t row = size_t(w) * f * f;   /* pixels made from one source row */
        for (int y = 0; y < h; ++y) {
            for (int i = 0; i < 3; ++i) {
                resample(color[i], kernels.smooth, f, y, y + 1, smooth[i]);
                resample(color[i], kernels.rounded, f, y, y + 1, rounded[i]);
                resample(minima[i], kernels.linear, f, y, y + 1, low[i]);
                resample(maxima[i], kernels.linear, f, y, y + 1, high[i]);
            }
            const size_t first = y * row;
            for (size_t from = 0; from < row; from += kBlock) {
                const size_t count = std::min(kBlock, row - from);
                float span[kBlock], least[kBlock], lead[kBlock], hard[kBlock], closer[kBlock], value[kBlock];
                std::fill(span, span + count, -1.f);
                for (int i = 0; i < 3; ++i) {
                    const float *l = low[i].data() + from, *h = high[i].data() + from, *r = rounded[i].data() + from;
                    for (size_t n = 0; n < count; ++n) {
                        const float own = h[n] - l[n];
                        const bool more = own > span[n];
                        least[n] = more ? l[n] : least[n];
                        lead[n] = more ? r[n] : lead[n];
                        span[n] = more ? own : span[n];
                    }
                }
                for (size_t n = 0; n < count; ++n) {
                    /* Only hard edges: nothing below 80 levels between
                     * neighbours, everything from 160. */
                    hard[n] = clamped((span[n] - 80.f) / 80.f, 0.f, 1.f);
                    const float t = clamped((lead[n] - least[n]) / larger(span[n], 1.f), 0.f, 1.f);
                    /* How far from the nearer side, and how much of that stays. */
                    const float away = smaller(t, 1 - t);
                    const float steep = larger((away - 0.5f) * f * 0.75f + 0.5f, 0.f);
                    closer[n] = steep * steep * (3 - 2 * steep) / larger(away, 1e-6f);
                }
                for (int i = 0; i < 3; ++i) {
                    const float *l = low[i].data() + from, *h = high[i].data() + from;
                    const float *r = rounded[i].data() + from, *s = smooth[i].data() + from;
                    for (size_t n = 0; n < count; ++n) {
                        /* Never beyond the neighbours: overshoot is a rim too. */
                        const float soft = clamped(s[n], l[n], h[n]), round = clamped(r[n], l[n], h[n]);
                        const float near = round - l[n] > h[n] - round ? h[n] : l[n];
                        const float edge = near + (round - near) * closer[n];
                        value[n] = clamped(soft + (edge - soft) * hard[n] + 0.5f, 0.f, 255.f);
                    }
                    const uint8_t* const own = chosen.data() + first + from;
                    uint8_t* const target = out.data() + (first + from) * 4 + i;
                    for (size_t n = 0; n < count; ++n)
                        target[n * 4] = own[n] == c ? static_cast<uint8_t>(static_cast<int>(value[n])) : target[n * 4];
                }
            }
        }
    }
    for (size_t p = 0; p < pixels; ++p) out[p * 4 + 3] = kClasses[chosen[p]];
    return true;
}
