#pragma once
#include <cmath>
#include <cstdint>

namespace gpu {
struct RasterSize {
    uint32_t w, h;
};

// Only the display-sized surfaces represent the anamorphic Xbox picture.
// Atlas UVs, guest memory pitches and non-display targets stay in their own coordinate space.
inline RasterSize RasterDimensions(uint32_t gw, uint32_t gh, float scale, bool wideFrame) {
    const auto pixels = [](double v) { return v < 1 ? 1u : uint32_t(std::lround(v)); };
    const double height = gh * double(scale);
    return {pixels(wideFrame ? height * 16.0 / 9.0 : gw * double(scale)), pixels(height)};
}

// A blur needs few pixels, so its surfaces stay at 2 to 4 host pixels per console pixel. A full screen pass that leaves
// out the XDK's viewport offset ends 0.53 console pixels short of the right and bottom edge, a strip of whole host
// pixels: only a scale that leaves the strip as wide as the render scale does keeps the picture's edge the same.
inline float GlowScale(float scale) {
    const float strip = std::round(0.53125f * scale);
    for (float n = 1; n < strip; n++)
        if (scale * n / strip >= 2) return scale * n / strip;
    return scale;
}
}  // namespace gpu
