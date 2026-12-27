#ifndef PSXRECOMP_HD_TEXTURE_AUTO_H
#define PSXRECOMP_HD_TEXTURE_AUTO_H

#include "hd_texture_pack.h"

#include <memory>
#include <vector>

/* Enlarges the textures a game draws while it runs. Native VRAM is the only
 * source, pictures stay in memory and nothing is written to disk.
 *
 * A texture is an area of a texture page seen through one CLUT: the texels
 * draws really use, areas that overlap being one. It is enlarged by a worker
 * thread once it has stayed unchanged for kHdAutoQuietFrames; what keeps
 * changing (animated palettes, streamed pictures) keeps its original look.
 * 15-bit pages are never enlarged: videos and copies of the finished picture
 * live there. Every method belongs to the thread that draws. */
constexpr unsigned kHdAutoQuietFrames = 4;
constexpr unsigned kHdAutoRestlessChanges = 3, kHdAutoRestlessFrames = 100;

struct HdAutoImage {
    std::shared_ptr<const std::vector<uint8_t>> rgba; /* empty: the GL cache owns it */
    uint32_t width = 0, height = 0;
    int origin_u = 0, origin_v = 0;
    uint32_t source_width = 0, source_height = 0;
    uint64_t key = 0;   /* of the content; bit 62 set, bit 63 clear */
};
struct HdAutoStats {
    uint64_t queued = 0, enlarged = 0, held_back = 0;
    size_t waiting = 0, ready = 0, bytes = 0, areas = 0;
};

class HdTextureAuto {
public:
    using Resident = bool (*)(uint64_t key);   /* the renderer still holds this picture */
    HdTextureAuto(unsigned factor, size_t cpu_budget, Resident resident = nullptr);
    ~HdTextureAuto();
    HdTextureAuto(const HdTextureAuto&) = delete;
    HdTextureAuto& operator=(const HdTextureAuto&) = delete;

    void frame();                                 /* one real frame was drawn */
    void invalidate(int x, int y, int w, int h);  /* VRAM words changed; wraps */
    void reset();                                 /* any of VRAM may have changed */
    bool lookup(const HdTextureDrawQuery& query, bool may_queue, HdAutoImage& out);
    HdAutoStats stats() const;
    void wait_idle();                             /* tests: until the worker has nothing left */

private:
    struct State;
    std::unique_ptr<State> s_;
};

#endif
