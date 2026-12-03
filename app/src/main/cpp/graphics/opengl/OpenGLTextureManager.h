#pragma once

#include <GLES3/gl3.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace ogx::graphics {

class OpenGLTextureManager {
public:
    explicit OpenGLTextureManager(size_t memoryBudgetBytes);
    ~OpenGLTextureManager();

    OpenGLTextureManager(const OpenGLTextureManager&) = delete;
    OpenGLTextureManager& operator=(const OpenGLTextureManager&) = delete;

    bool GetOrCreateRgba8(uint64_t key, uint32_t width, uint32_t height,
                          const uint8_t* pixels, size_t byteCount,
                          GLuint* textureId, std::string* error);
    void Destroy();

    size_t ResidentBytes() const { return residentBytes_; }
    size_t EntryCount() const { return entries_.size(); }
    size_t CacheHits() const { return cacheHits_; }
    size_t CacheMisses() const { return cacheMisses_; }

private:
    struct Entry {
        GLuint texture = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        size_t bytes = 0;
        uint64_t lastUse = 0;
    };

    void EvictUntilFits(size_t requestedBytes);

    size_t memoryBudgetBytes_;
    size_t residentBytes_ = 0;
    uint64_t useCounter_ = 0;
    size_t cacheHits_ = 0;
    size_t cacheMisses_ = 0;
    std::unordered_map<uint64_t, Entry> entries_;
};

}  // namespace ogx::graphics
