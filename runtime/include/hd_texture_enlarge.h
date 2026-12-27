#ifndef PSXRECOMP_HD_TEXTURE_ENLARGE_H
#define PSXRECOMP_HD_TEXTURE_ENLARGE_H

#include <stdint.h>
#include <vector>

/* Texels a caller must supply around the image on every side. Every output
 * pixel depends on source texels at most this far away, so two neighbouring
 * pieces of one picture, each with the other in its border, join exactly. */
constexpr unsigned kHdEnlargeBorder = 8;

/* Enlarge one PSX texture: soft interpolation, hard edges drawn narrow again.
 * source is (width + 2*border) x (height + 2*border) RGBA whose alpha is one
 * of the PSX classes 0 (cutout), 128 (STP) or 255 (opaque); out becomes
 * width*factor x height*factor. Classes are discrete in the result too, and
 * colors are never mixed between them. factor is 2 or 4; false on bad input. */
bool hd_texture_enlarge(const uint8_t* source, uint32_t width, uint32_t height,
                        unsigned factor, std::vector<uint8_t>& out);

#endif
