#include "DiskCache.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace ogx::graphics::cache {
namespace {

bool EnsureDirectory(const std::string& path) {
    if (path.empty()) return false;
    std::string current;
    current.reserve(path.size());
    for (size_t i = 0; i < path.size(); ++i) {
        const char c = path[i];
        current.push_back(c);
        if (c == '/' && current.size() > 1) {
            if (mkdir(current.c_str(), 0700) != 0 && errno != EEXIST) return false;
        }
    }
    if (mkdir(current.c_str(), 0700) != 0 && errno != EEXIST) return false;
    struct stat info{};
    return stat(current.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

bool WriteAll(int fd, const uint8_t* data, size_t size) {
    size_t offset = 0;
    while (offset < size) {
        const ssize_t written = write(fd, data + offset, size - offset);
        if (written < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (written == 0) return false;
        offset += static_cast<size_t>(written);
    }
    return true;
}

}  // namespace

uint64_t Hash64(const void* bytes, size_t size, uint64_t seed) {
    const auto* data = static_cast<const uint8_t*>(bytes);
    uint64_t hash = seed;
    for (size_t i = 0; i < size; ++i) {
        hash ^= data[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::string MakeCacheDirectory(const std::string& baseDirectory) {
    if (baseDirectory.empty()) return {};
    std::string directory = baseDirectory;
    while (!directory.empty() && directory.back() == '/') directory.pop_back();
    directory += "/ogx_mobile";
    return EnsureDirectory(directory) ? directory : std::string{};
}

std::string JoinPath(const std::string& directory, const std::string& filename) {
    if (directory.empty() || filename.empty()) return {};
    return directory.back() == '/' ? directory + filename : directory + "/" + filename;
}

bool ReadFile(const std::string& path, std::vector<uint8_t>* output) {
    if (output == nullptr || path.empty()) return false;
    output->clear();
    FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) return false;
    if (std::fseek(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        return false;
    }
    const long length = std::ftell(file);
    if (length < 0 || static_cast<unsigned long>(length) > 128UL * 1024UL * 1024UL) {
        std::fclose(file);
        return false;
    }
    if (std::fseek(file, 0, SEEK_SET) != 0) {
        std::fclose(file);
        return false;
    }
    output->resize(static_cast<size_t>(length));
    const size_t readCount = output->empty() ? 0 : std::fread(output->data(), 1, output->size(), file);
    const bool ok = readCount == output->size() && std::ferror(file) == 0;
    std::fclose(file);
    if (!ok) output->clear();
    return ok;
}

bool WriteFileAtomically(const std::string& path, const void* bytes, size_t size) {
    if (path.empty() || (bytes == nullptr && size != 0)) return false;
    const size_t slash = path.find_last_of('/');
    if (slash == std::string::npos || !EnsureDirectory(path.substr(0, slash))) return false;

    const std::string temporary = path + ".tmp." + std::to_string(static_cast<long long>(getpid()));
    const int fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    const bool wrote = WriteAll(fd, static_cast<const uint8_t*>(bytes), size);
    const bool synced = wrote && fsync(fd) == 0;
    const bool closed = close(fd) == 0;
    if (!synced || !closed || rename(temporary.c_str(), path.c_str()) != 0) {
        unlink(temporary.c_str());
        return false;
    }
    return true;
}

}  // namespace ogx::graphics::cache
