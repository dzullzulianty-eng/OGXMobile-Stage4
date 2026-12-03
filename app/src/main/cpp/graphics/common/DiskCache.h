#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ogx::graphics::cache {

uint64_t Hash64(const void* bytes, size_t size, uint64_t seed = 14695981039346656037ULL);
std::string MakeCacheDirectory(const std::string& baseDirectory);
std::string JoinPath(const std::string& directory, const std::string& filename);
bool ReadFile(const std::string& path, std::vector<uint8_t>* output);
bool WriteFileAtomically(const std::string& path, const void* bytes, size_t size);

}  // namespace ogx::graphics::cache
