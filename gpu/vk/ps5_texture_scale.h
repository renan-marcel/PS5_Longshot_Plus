#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace ps5_texture_scale {

// 0 selects the console profile. Positive values are percentages of the guest dimensions.
inline int setting(int percent) {
    return std::clamp((std::clamp(percent, 0, 200) + 12) / 25 * 25, 0, 200);
}

struct Plan {
    uint32_t width, height, skip, levels;
};

inline Plan plan(uint32_t width, uint32_t height, uint32_t levels, unsigned percent) {
    const auto scaled = [percent](uint32_t size) {
        return static_cast<uint32_t>(std::clamp<uint64_t>(uint64_t(size) * percent / 100, 1, UINT32_MAX));
    };
    Plan p{scaled(width), scaled(height), 0, levels};
    // Start with the closest original mip at least as large as the requested image.
    while (p.levels > 1 && (width > 1 || height > 1)) {
        width = std::max(1u, width / 2);
        height = std::max(1u, height / 2);
        if (width < p.width || height < p.height) break;
        ++p.skip;
        --p.levels;
    }
    p.levels = std::min(p.levels, static_cast<uint32_t>(std::bit_width(std::max(p.width, p.height))));
    return p;
}

// Only use a scaled binding for stages which sample filtered colours. A dimension query,
// integer fetch, gather, texel offset or raw image operation must see the guest geometry.
inline bool filtered_stage(const uint32_t* words, size_t count) {
    if (count < 5 || words[0] != 0x07230203u) return false;
    bool samples = false;
    for (size_t at = 5; at < count;) {
        const uint32_t length = words[at] >> 16, op = words[at] & 0xffff;
        if (!length || length > count - at) return false;
        if (op == 87 || op == 88) { // OpImageSampleImplicitLod / ExplicitLod
            if (length < 5 || (length > 5 && (words[at + 5] & ~7u))) return false;
            samples = true; // Bias, Lod and Grad use normalized coordinates.
        } else if ((op >= 89 && op <= 107 && op != 100) || (op >= 305 && op <= 320)) {
            return false;
        }
        at += length;
    }
    return samples;
}

} // namespace ps5_texture_scale
