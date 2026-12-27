#include "hd_texture_auto.h"
#include "hd_texture_enlarge.h"

#define XXH_INLINE_ALL
#include "../third_party/xxhash.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace {
constexpr int kVramWidth = 1024, kVramHeight = 512, kCell = 16;
constexpr int kCellsX = kVramWidth / kCell, kCellsY = kVramHeight / kCell;
constexpr size_t kMaxWaiting = 64, kMaxShown = 4;
constexpr uint64_t kForgetFrames = 1000;

struct Rect {   /* texels of the page, inclusive */
    int u0, v0, u1, v1;
    int width() const { return u1 - u0 + 1; }
    int height() const { return v1 - v0 + 1; }
    bool contains(const Rect& r) const { return r.u0 >= u0 && r.v0 >= v0 && r.u1 <= u1 && r.v1 <= v1; }
    /* Tiles whose bounds touch, or share the one texel an inclusive bound
     * may add, are still different textures. */
    bool overlaps(const Rect& r) const {
        return std::min(u1, r.u1) - std::max(u0, r.u0) >= 1 && std::min(v1, r.v1) - std::max(v0, r.v0) >= 1;
    }
    void add(const Rect& r) {
        u0 = std::min(u0, r.u0); v0 = std::min(v0, r.v0); u1 = std::max(u1, r.u1); v1 = std::max(v1, r.v1);
    }
};
struct Shown { Rect rect; uint64_t key; };
struct Area {
    Rect rect{};
    uint64_t pixels = 0, colors = 0, key = 0;   /* content hashes */
    uint64_t checked = 0;                       /* change clock of the hashes */
    uint64_t quiet_since = 0, last_use = 0;     /* frames */
    uint64_t changes[kHdAutoRestlessChanges]{}; /* frames + 1 of the latest changes */
    bool restless = false;
    std::vector<Shown> shown;                   /* finished pictures of parts, while it grows */
};
struct Place {   /* a texture page through one CLUT */
    uint16_t page_x, page_y, clut_x, clut_y;
    uint8_t depth;
    int per_word() const { return depth == HD_TEXTURE_DEPTH_4BPP ? 4 : 2; }
    int colors() const { return depth == HD_TEXTURE_DEPTH_4BPP ? 16 : 256; }
    uint64_t id() const {
        return uint64_t(page_x) | uint64_t(page_y) << 12 | uint64_t(clut_x) << 24 | uint64_t(clut_y) << 36 | uint64_t(depth) << 48;
    }
};
struct Job { uint64_t key; uint32_t width, height; std::vector<uint8_t> source; };
using Pixels = std::shared_ptr<const std::vector<uint8_t>>;
struct Ready { Pixels rgba; uint64_t last_use; };
}

struct HdTextureAuto::State {
    const unsigned factor;
    const size_t budget;
    const Resident resident;

    /* Drawing thread only. */
    uint64_t now = 0, clock = 0, uses = 0;
    uint64_t changed[kCellsY][kCellsX]{};
    std::unordered_map<uint64_t, std::vector<Area>> places;
    std::unordered_map<uint64_t, Ready> ready;
    std::unordered_set<uint64_t> pending;   /* waiting, in work or finished but not collected */
    size_t bytes = 0;
    HdAutoStats counts;

    /* Shared with the worker. */
    mutable std::mutex mutex;
    std::condition_variable wake, idle;
    std::deque<Job> jobs;
    std::vector<std::pair<uint64_t, Pixels>> finished;
    bool busy = false, stop = false;
    std::thread worker;

    State(unsigned f, size_t b, Resident r) : factor(f), budget(b), resident(r) {}

    void work() {
        std::unique_lock<std::mutex> lock(mutex);
        for (;;) {
            wake.wait(lock, [this] { return stop || !jobs.empty(); });
            if (stop) return;
            Job job = std::move(jobs.front()); jobs.pop_front();
            busy = true;
            lock.unlock();
            Pixels result;
            try {
                auto out = std::make_shared<std::vector<uint8_t>>();
                if (hd_texture_enlarge(job.source.data(), job.width, job.height, factor, *out)) result = std::move(out);
            } catch (const std::exception&) {}   /* out of memory: stays original */
            lock.lock();
            finished.emplace_back(job.key, std::move(result));
            busy = false;
            if (jobs.empty()) idle.notify_all();
        }
    }
    void collect() {
        std::vector<std::pair<uint64_t, Pixels>> got;
        { std::lock_guard<std::mutex> lock(mutex); got.swap(finished); }
        for (auto& [key, rgba] : got) {
            pending.erase(key);
            if (!rgba) continue;
            ++counts.enlarged;
            while (!ready.empty() && bytes + rgba->size() > budget) {
                auto oldest = std::min_element(ready.begin(), ready.end(),
                    [](const auto& a, const auto& b) { return a.second.last_use < b.second.last_use; });
                bytes -= oldest->second.rgba->size(); ready.erase(oldest);
            }
            bytes += rgba->size();
            ready[key] = {std::move(rgba), ++uses};
        }
    }

    uint64_t newest_change(int x, int y, int w, int h) const {
        uint64_t newest = 0;
        for (int cy = y / kCell; cy <= (y + h - 1) / kCell; ++cy) for (int cx = x / kCell; cx <= (x + w - 1) / kCell; ++cx)
            newest = std::max(newest, changed[cy][cx]);
        return newest;
    }
    uint64_t newest_change(const Place& p, const Rect& r) const {
        const int first = r.u0 / p.per_word(), last = r.u1 / p.per_word();
        uint64_t newest = newest_change(p.page_x + first, p.page_y + r.v0, last - first + 1, r.height());
        const int inside = std::min(p.colors(), kVramWidth - p.clut_x);
        newest = std::max(newest, newest_change(p.clut_x, p.clut_y, inside, 1));
        if (inside < p.colors()) newest = std::max(newest, newest_change(0, p.clut_y, p.colors() - inside, 1));
        return newest;
    }
    static void read_colors(const Place& p, const uint16_t* vram, uint16_t* out) {
        for (int i = 0; i < p.colors(); ++i) out[i] = vram[size_t(p.clut_y) * kVramWidth + ((p.clut_x + i) & (kVramWidth - 1))];
    }
    static uint64_t hash_pixels(const Place& p, const Rect& r, const uint16_t* vram) {
        const int first = r.u0 / p.per_word(), last = r.u1 / p.per_word();
        XXH3_state_t state; XXH3_64bits_reset(&state);
        for (int v = r.v0; v <= r.v1; ++v)
            XXH3_64bits_update(&state, vram + size_t(p.page_y + v) * kVramWidth + p.page_x + first, size_t(last - first + 1) * 2);
        return XXH3_64bits_digest(&state);
    }
    /* Take the content of the area as it is now. */
    void identify(const Place& p, Area& area, uint64_t pixels, uint64_t colors) {
        area.pixels = pixels; area.colors = colors; area.checked = clock; area.quiet_since = now;
        const uint64_t parts[4] = {pixels, colors, factor | uint64_t(p.depth) << 8 | uint64_t(area.rect.u0 % p.per_word()) << 16,
                                   uint64_t(area.rect.width()) << 32 | uint32_t(area.rect.height())};
        area.key = (XXH3_64bits(parts, sizeof(parts)) >> 2) | UINT64_C(1) << 62;
    }
    static uint64_t hash_colors(const Place& p, const uint16_t* vram) {
        uint16_t colors[256]; read_colors(p, vram, colors);
        return XXH3_64bits(colors, size_t(p.colors()) * 2);
    }
    void refresh(const Place& p, Area& area, const Rect& wanted, const uint16_t* vram) {
        if (newest_change(p, area.rect) <= area.checked) return;
        uint64_t pixels = hash_pixels(p, area.rect, vram);
        const uint64_t colors = hash_colors(p, vram);
        area.checked = clock;
        if (pixels == area.pixels && colors == area.colors) return;
        if (pixels != area.pixels) {
            /* Other pixels, perhaps other textures: learn the area anew. */
            area.rect = wanted; pixels = hash_pixels(p, wanted, vram);
        }
        area.shown.clear();
        identify(p, area, pixels, colors);
        std::rotate(area.changes, area.changes + 1, area.changes + kHdAutoRestlessChanges);
        area.changes[kHdAutoRestlessChanges - 1] = now + 1;
        const uint64_t oldest = area.changes[0];
        if (oldest && now + 1 - oldest < kHdAutoRestlessFrames && !area.restless) { area.restless = true; ++counts.held_back; }
    }
    Area& area_for(const Place& p, const Rect& wanted, const uint16_t* vram) {
        auto& areas = places[p.id()];
        for (Area& area : areas) if (area.rect.contains(wanted)) {
            refresh(p, area, wanted, vram);
            return area;
        }
        Area merged; merged.rect = wanted;
        for (size_t i = 0; i < areas.size();) {
            Area& area = areas[i];
            if (!area.rect.overlaps(merged.rect)) { ++i; continue; }
            refresh(p, area, area.rect, vram);
            merged.rect.add(area.rect);
            for (const Shown& s : area.shown) merged.shown.push_back(s);
            if (have(area.key)) merged.shown.push_back({area.rect, area.key});
            if (area.changes[0] > merged.changes[0]) std::copy(std::begin(area.changes), std::end(area.changes), merged.changes);
            merged.restless |= area.restless;
            areas.erase(areas.begin() + ptrdiff_t(i));
            i = 0;   /* the larger area may reach others */
        }
        if (merged.shown.size() > kMaxShown) merged.shown.erase(merged.shown.begin(), merged.shown.end() - kMaxShown);
        identify(p, merged, hash_pixels(p, merged.rect, vram), hash_colors(p, vram));
        areas.push_back(std::move(merged));
        return areas.back();
    }

    bool have(uint64_t key) const { return ready.count(key) || (resident && resident(key)); }
    bool give(uint64_t key, const Rect& r, HdAutoImage& out) {
        const auto found = ready.find(key);
        if (found != ready.end()) { found->second.last_use = ++uses; out.rgba = found->second.rgba; }
        else if (!resident || !resident(key)) return false;
        out.key = key;
        out.width = uint32_t(r.width()) * factor; out.height = uint32_t(r.height()) * factor;
        out.origin_u = r.u0; out.origin_v = r.v0;
        out.source_width = uint32_t(r.width()); out.source_height = uint32_t(r.height());
        return true;
    }
    void queue(const Place& p, const Area& area, const uint16_t* vram) {
        const Rect& r = area.rect;
        if (pending.count(area.key) || size_t(r.width()) * r.height() * factor * factor * 4 > budget) return;
        { std::lock_guard<std::mutex> lock(mutex); if (jobs.size() + busy >= kMaxWaiting) return; }
        uint16_t colors[256]; read_colors(p, vram, colors);
        uint8_t rgba[256][4];
        for (int i = 0; i < p.colors(); ++i) {
            const unsigned c = colors[i];
            for (int channel = 0; channel < 3; ++channel)
                rgba[i][channel] = uint8_t((((c >> (channel * 5)) & 31u) * 255u + 15u) / 31u);
            rgba[i][3] = !c ? 0 : (c & 0x8000u) ? 128 : 255;
        }
        constexpr int border = int(kHdEnlargeBorder);
        Job job{area.key, uint32_t(r.width()), uint32_t(r.height()), {}};
        job.source.resize(size_t(r.width() + 2 * border) * (r.height() + 2 * border) * 4);
        uint8_t* to = job.source.data();
        const int per_word = p.per_word(), bits = 16 / per_word, mask = (1 << bits) - 1;
        /* The border repeats the edge: what lies beside it in VRAM is
         * usually another texture. */
        for (int y = r.v0 - border; y <= r.v1 + border; ++y) {
            const uint16_t* row = vram + size_t(p.page_y + std::clamp(y, r.v0, r.v1)) * kVramWidth + p.page_x;
            for (int x = r.u0 - border; x <= r.u1 + border; ++x, to += 4) {
                const int u = std::clamp(x, r.u0, r.u1);
                std::copy_n(rgba[(row[u / per_word] >> (u % per_word * bits)) & mask], 4, to);
            }
        }
        { std::lock_guard<std::mutex> lock(mutex); jobs.push_back(std::move(job)); }
        pending.insert(area.key); ++counts.queued;
        wake.notify_one();
    }
};

HdTextureAuto::HdTextureAuto(unsigned factor, size_t cpu_budget, Resident resident)
    : s_(std::make_unique<State>(factor, cpu_budget, resident)) {
    s_->worker = std::thread([state = s_.get()] { state->work(); });
}
HdTextureAuto::~HdTextureAuto() {
    { std::lock_guard<std::mutex> lock(s_->mutex); s_->stop = true; }
    s_->wake.notify_one();
    s_->worker.join();
}
void HdTextureAuto::frame() {
    State& s = *s_;
    if (++s.now % kForgetFrames) return;
    for (auto place = s.places.begin(); place != s.places.end();) {
        auto& areas = place->second;
        areas.erase(std::remove_if(areas.begin(), areas.end(),
            [&](const Area& a) { return a.last_use + kForgetFrames < s.now; }), areas.end());
        place = areas.empty() ? s.places.erase(place) : std::next(place);
    }
}
void HdTextureAuto::invalidate(int x, int y, int w, int h) {
    if (w < 1 || h < 1) return;
    State& s = *s_;
    ++s.clock;
    x &= kVramWidth - 1; y &= kVramHeight - 1;
    w = std::min(w, kVramWidth); h = std::min(h, kVramHeight);
    const int last_x = (x + w - 1) / kCell, last_y = (y + h - 1) / kCell;
    for (int cy = y / kCell; cy <= last_y; ++cy) for (int cx = x / kCell; cx <= last_x; ++cx)
        s.changed[cy % kCellsY][cx % kCellsX] = s.clock;
}
void HdTextureAuto::reset() { s_->places.clear(); }
bool HdTextureAuto::lookup(const HdTextureDrawQuery& q, bool may_queue, HdAutoImage& out) {
    out = {};
    if (!q.vram || q.vram_word_count < size_t(kVramWidth) * kVramHeight || q.depth > HD_TEXTURE_DEPTH_8BPP ||
        q.u_first >= q.u_last || q.v_first >= q.v_last || q.page_y + q.v_last >= kVramHeight) return false;
    const Place place{q.page_x, q.page_y, uint16_t(q.clut_x & (kVramWidth - 1)), uint16_t(q.clut_y & (kVramHeight - 1)), q.depth};
    if (q.page_x + q.u_last / place.per_word() >= kVramWidth) return false;
    State& s = *s_;
    s.collect();
    const Rect wanted{q.u_first, q.v_first, q.u_last, q.v_last};
    Area& area = s.area_for(place, wanted, q.vram);
    area.last_use = s.now;
    if (area.restless) {
        if (s.now - area.quiet_since < kHdAutoRestlessFrames) return false;
        area.restless = false;
        std::fill(std::begin(area.changes), std::end(area.changes), uint64_t(0));
    }
    if (s.give(area.key, area.rect, out)) { area.shown.clear(); return true; }
    if (may_queue && s.now - area.quiet_since >= kHdAutoQuietFrames) s.queue(place, area, q.vram);
    for (const Shown& shown : area.shown)
        if (shown.rect.contains(wanted) && s.give(shown.key, shown.rect, out)) return true;
    return false;
}
HdAutoStats HdTextureAuto::stats() const {
    s_->collect();
    HdAutoStats r = s_->counts;
    { std::lock_guard<std::mutex> lock(s_->mutex); r.waiting = s_->jobs.size() + s_->busy; }
    r.ready = s_->ready.size(); r.bytes = s_->bytes;
    for (const auto& place : s_->places) r.areas += place.second.size();
    return r;
}
void HdTextureAuto::wait_idle() {
    std::unique_lock<std::mutex> lock(s_->mutex);
    s_->idle.wait(lock, [this] { return s_->jobs.empty() && !s_->busy; });
}
