#include "OpenGLTextureManager.h"

#include <algorithm>
#include <limits>
#include <sstream>

namespace ogx::graphics {

OpenGLTextureManager::OpenGLTextureManager(size_t memoryBudgetBytes)
        : memoryBudgetBytes_(std::max<size_t>(memoryBudgetBytes, 4U * 1024U)) {}

OpenGLTextureManager::~OpenGLTextureManager() {
    Destroy();
}

void OpenGLTextureManager::EvictUntilFits(size_t requestedBytes) {
    while (residentBytes_ + requestedBytes > memoryBudgetBytes_ && !entries_.empty()) {
        auto oldest = std::min_element(entries_.begin(), entries_.end(),
                [](const auto& left, const auto& right) {
                    return left.second.lastUse < right.second.lastUse;
                });
        if (oldest == entries_.end()) break;
        if (oldest->second.texture != 0) glDeleteTextures(1, &oldest->second.texture);
        residentBytes_ -= std::min(residentBytes_, oldest->second.bytes);
        entries_.erase(oldest);
    }
}

bool OpenGLTextureManager::GetOrCreateRgba8(uint64_t key, uint32_t width, uint32_t height,
                                            const uint8_t* pixels, size_t byteCount,
                                            GLuint* textureId, std::string* error) {
    if (textureId == nullptr || pixels == nullptr || width == 0 || height == 0) {
        if (error) *error = "Texture request has a null output/pixel pointer or zero dimensions.";
        return false;
    }
    if (width > static_cast<uint32_t>(std::numeric_limits<GLsizei>::max())
            || height > static_cast<uint32_t>(std::numeric_limits<GLsizei>::max())
            || static_cast<size_t>(width) > std::numeric_limits<size_t>::max() / 4U / height) {
        if (error) *error = "Texture dimensions overflow the RGBA8 allocation size.";
        return false;
    }
    const size_t requiredBytes = static_cast<size_t>(width) * height * 4U;
    if (byteCount != requiredBytes) {
        if (error) *error = "RGBA8 texture byte count does not match width x height x 4.";
        return false;
    }

    auto found = entries_.find(key);
    if (found != entries_.end() && found->second.width == width
            && found->second.height == height && found->second.texture != 0) {
        found->second.lastUse = ++useCounter_;
        ++cacheHits_;
        *textureId = found->second.texture;
        return true;
    }
    if (found != entries_.end()) {
        if (found->second.texture != 0) glDeleteTextures(1, &found->second.texture);
        residentBytes_ -= std::min(residentBytes_, found->second.bytes);
        entries_.erase(found);
    }

    ++cacheMisses_;
    if (requiredBytes > memoryBudgetBytes_) {
        if (error) *error = "Texture exceeds the configured GPU texture-cache memory budget.";
        return false;
    }
    EvictUntilFits(requiredBytes);

    GLint maxTextureSize = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTextureSize);
    if (maxTextureSize <= 0 || width > static_cast<uint32_t>(maxTextureSize)
            || height > static_cast<uint32_t>(maxTextureSize)) {
        if (error) *error = "Texture exceeds GL_MAX_TEXTURE_SIZE.";
        return false;
    }

    GLuint texture = 0;
    glGenTextures(1, &texture);
    if (texture == 0) {
        if (error) *error = "glGenTextures returned texture 0.";
        return false;
    }
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);

    GLint previousAlignment = 4;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &previousAlignment);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(width),
            static_cast<GLsizei>(height), 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glPixelStorei(GL_UNPACK_ALIGNMENT, previousAlignment);
    const GLenum glError = glGetError();
    if (glError != GL_NO_ERROR) {
        glDeleteTextures(1, &texture);
        if (error) {
            std::ostringstream out;
            out << "OpenGL texture upload failed (0x" << std::hex << glError << ").";
            *error = out.str();
        }
        return false;
    }

    Entry entry;
    entry.texture = texture;
    entry.width = width;
    entry.height = height;
    entry.bytes = requiredBytes;
    entry.lastUse = ++useCounter_;
    entries_[key] = entry;
    residentBytes_ += requiredBytes;
    *textureId = texture;
    return true;
}

void OpenGLTextureManager::Destroy() {
    for (auto& item : entries_) {
        if (item.second.texture != 0) glDeleteTextures(1, &item.second.texture);
    }
    entries_.clear();
    residentBytes_ = 0;
}

}  // namespace ogx::graphics
