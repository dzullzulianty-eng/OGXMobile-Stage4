#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ogx::graphics {

struct RgbaTextureData {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> pixels;
};

inline RgbaTextureData MakeDiagnosticTexture() {
    RgbaTextureData texture;
    texture.width = 64;
    texture.height = 64;
    texture.pixels.resize(static_cast<size_t>(texture.width) * texture.height * 4U);
    for (uint32_t y = 0; y < texture.height; ++y) {
        for (uint32_t x = 0; x < texture.width; ++x) {
            const bool cell = ((x / 8U) ^ (y / 8U)) % 2U == 0U;
            const size_t offset = (static_cast<size_t>(y) * texture.width + x) * 4U;
            texture.pixels[offset + 0U] = cell ? 40U : 12U;
            texture.pixels[offset + 1U] = cell ? 170U : 66U;
            texture.pixels[offset + 2U] = cell ? 255U : 160U;
            texture.pixels[offset + 3U] = 255U;
        }
    }
    return texture;
}

}  // namespace ogx::graphics
