#include "DiscImage.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cctype>
#include <cstring>
#include <limits>
#include <set>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace ogx::xbox {
namespace {

constexpr std::array<uint8_t, 20> kXdvdfsMagic = {
    'M','I','C','R','O','S','O','F','T','*','X','B','O','X','*','M','E','D','I','A'
};
constexpr uint64_t kGlobalPartitionOffset = 0x0FD90000ULL;
constexpr uint64_t kXgd3PartitionOffset = 0x02080000ULL;
constexpr uint64_t kXgd2HybridPartitionOffset = 0x89D80000ULL;
constexpr uint64_t kXgd1DualLayerPartitionOffset = 0x18300000ULL;
constexpr uint32_t kDirectoryEntryFixedBytes = 14U;

uint16_t ReadLe16(const uint8_t* bytes) noexcept {
    return static_cast<uint16_t>(bytes[0])
            | static_cast<uint16_t>(static_cast<uint16_t>(bytes[1]) << 8U);
}

uint32_t ReadLe32(const uint8_t* bytes) noexcept {
    return static_cast<uint32_t>(bytes[0])
            | (static_cast<uint32_t>(bytes[1]) << 8U)
            | (static_cast<uint32_t>(bytes[2]) << 16U)
            | (static_cast<uint32_t>(bytes[3]) << 24U);
}

uint64_t ReadLe64(const uint8_t* bytes) noexcept {
    return static_cast<uint64_t>(ReadLe32(bytes))
            | (static_cast<uint64_t>(ReadLe32(bytes + 4U)) << 32U);
}

bool AddWithin(uint64_t base, uint64_t offset, uint64_t length,
               uint64_t limit, uint64_t* absolute) noexcept {
    if (absolute == nullptr || offset > std::numeric_limits<uint64_t>::max() - base) return false;
    const uint64_t start = base + offset;
    if (length > limit || start > limit - length) return false;
    *absolute = start;
    return true;
}

std::string NormalizePath(const std::string& path, bool* valid) {
    if (valid != nullptr) *valid = false;
    std::string normalized;
    normalized.reserve(path.size());
    for (char value : path) {
        if (value == '\\') value = '/';
        if (value == '/') {
            if (!normalized.empty() && normalized.back() != '/') normalized.push_back('/');
            continue;
        }
        const unsigned char character = static_cast<unsigned char>(value);
        if (character < 0x20U || value == ':' || value == '\0') return {};
        normalized.push_back(static_cast<char>(std::toupper(character)));
    }
    while (!normalized.empty() && normalized.front() == '/') normalized.erase(normalized.begin());
    while (!normalized.empty() && normalized.back() == '/') normalized.pop_back();
    size_t start = 0U;
    while (start < normalized.size()) {
        const size_t end = normalized.find('/', start);
        const size_t length = (end == std::string::npos ? normalized.size() : end) - start;
        const std::string_view component(normalized.data() + start, length);
        if (component == "." || component == ".." || component.empty()) return {};
        if (end == std::string::npos) break;
        start = end + 1U;
    }
    if (valid != nullptr) *valid = true;
    return normalized;
}

bool EqualAsciiInsensitive(const std::string& lhs, const std::string& rhs) noexcept {
    if (lhs.size() != rhs.size()) return false;
    for (size_t index = 0U; index < lhs.size(); ++index) {
        const auto a = static_cast<unsigned char>(lhs[index]);
        const auto b = static_cast<unsigned char>(rhs[index]);
        if (std::toupper(a) != std::toupper(b)) return false;
    }
    return true;
}

struct VolumeCandidate {
    uint64_t partitionOffset;
    uint32_t descriptorSector;
    DiscLayout layout;
};

constexpr std::array<VolumeCandidate, 6> kCandidates{{
    {0U, 32U, DiscLayout::StandardXbox},
    {kGlobalPartitionOffset, 32U, DiscLayout::GlobalPartition},
    {kXgd3PartitionOffset, 32U, DiscLayout::Xgd3Partition},
    {kXgd2HybridPartitionOffset, 32U, DiscLayout::Xgd2HybridPartition},
    {kXgd1DualLayerPartitionOffset, 32U, DiscLayout::Xgd1DualLayerPartition},
    {0U, 0U, DiscLayout::RebuiltXiso}
}};

}  // namespace

std::shared_ptr<FileDescriptorImage> FileDescriptorImage::Create(int fileDescriptor,
                                                                 std::string* error) {
    if (fileDescriptor < 0) {
        if (error != nullptr) *error = "Invalid file descriptor.";
        return {};
    }
    struct stat information {};
    if (::fstat(fileDescriptor, &information) != 0 || information.st_size <= 0) {
        if (error != nullptr) *error = "SEEKABLE_SOURCE_REQUIRED | The selected document is empty or its size cannot be determined.";
        return {};
    }
    // Storage Access Framework providers may expose a pipe instead of a seekable file.
    // XDVDFS needs random access; the Android layer can spool such streams to app cache.
    if (::lseek(fileDescriptor, 0, SEEK_CUR) < 0) {
        if (error != nullptr) *error = "SEEKABLE_SOURCE_REQUIRED | This document provider returned a non-seekable stream.";
        return {};
    }
    return std::shared_ptr<FileDescriptorImage>(
            new FileDescriptorImage(fileDescriptor, static_cast<uint64_t>(information.st_size)));
}

bool FileDescriptorImage::ReadAt(uint64_t offset, void* destination, size_t bytes) const noexcept {
    if ((destination == nullptr && bytes != 0U) || offset > size_ || bytes > size_ - offset
            || offset > static_cast<uint64_t>(std::numeric_limits<off_t>::max())) return false;
    auto* output = static_cast<uint8_t*>(destination);
    size_t completed = 0U;
    while (completed < bytes) {
        const uint64_t current = offset + completed;
        if (current > static_cast<uint64_t>(std::numeric_limits<off_t>::max())) return false;
        const ssize_t result = ::pread(fd_, output + completed, bytes - completed,
                                       static_cast<off_t>(current));
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) return false;
        completed += static_cast<size_t>(result);
    }
    return true;
}

XdvdfsVolume::XdvdfsVolume(std::shared_ptr<RandomAccessImage> image,
                           DiscImageOptions options, DiscImageInfo info) noexcept
    : image_(std::move(image)), options_(options), info_(info) {}

DiscImageMountResult XdvdfsVolume::Mount(std::shared_ptr<RandomAccessImage> image,
                                         const DiscImageOptions& options) {
    DiscImageMountResult result;
    if (image == nullptr) {
        result.status = DiscImageStatus::InvalidArgument;
        result.message = "No disc-image source was provided.";
        return result;
    }
    if (image->Size() < kXdvdfsVolumeDescriptorBytes) {
        result.status = DiscImageStatus::EmptyImage;
        result.message = "The selected image is too small to contain an XDVDFS volume descriptor.";
        return result;
    }
    if (options.maximumDirectoryTableBytes < kXdvdfsSectorBytes
            || options.maximumEntriesPerDirectory == 0U
            || options.maximumTotalEntries == 0U
            || options.maximumDirectoryDepth == 0U) {
        result.status = DiscImageStatus::InvalidArgument;
        result.message = "XDVDFS safety limits are invalid.";
        return result;
    }

    std::array<uint8_t, kXdvdfsVolumeDescriptorBytes> descriptor{};
    bool foundSignature = false;
    for (const VolumeCandidate& candidate : kCandidates) {
        const uint64_t descriptorOffset = candidate.partitionOffset
                + static_cast<uint64_t>(candidate.descriptorSector) * kXdvdfsSectorBytes;
        if (descriptorOffset > image->Size()
                || descriptor.size() > image->Size() - descriptorOffset) continue;
        if (!image->ReadAt(descriptorOffset, descriptor.data(), descriptor.size())) continue;
        if (!std::equal(kXdvdfsMagic.begin(), kXdvdfsMagic.end(), descriptor.begin())) continue;
        foundSignature = true;
        if (!std::equal(kXdvdfsMagic.begin(), kXdvdfsMagic.end(), descriptor.begin() + 0x7ECU)) {
            continue;
        }

        DiscImageInfo info;
        info.imageBytes = image->Size();
        info.partitionOffset = candidate.partitionOffset;
        info.descriptorOffset = descriptorOffset;
        info.descriptorSector = candidate.descriptorSector;
        info.layout = candidate.layout;
        info.rootDirectorySector = ReadLe32(descriptor.data() + 0x14U);
        info.rootDirectoryBytes = ReadLe32(descriptor.data() + 0x18U);
        info.volumeTimestampFileTime = ReadLe64(descriptor.data() + 0x1CU);
        if ((info.rootDirectorySector == 0U) != (info.rootDirectoryBytes == 0U)) {
            result.status = DiscImageStatus::InvalidVolumeDescriptor;
            result.message = "The XDVDFS root-directory sector and size must either both be zero or both be nonzero.";
            return result;
        }
        if (info.rootDirectoryBytes > options.maximumDirectoryTableBytes
                || (info.rootDirectoryBytes != 0U
                    && info.rootDirectoryBytes % kXdvdfsSectorBytes != 0U)) {
            result.status = DiscImageStatus::InvalidVolumeDescriptor;
            result.message = "The XDVDFS root directory table size is unaligned or exceeds the configured safety limit.";
            return result;
        }
        const uint64_t partitionBytes = image->Size() - candidate.partitionOffset;
        const uint64_t rootOffset = static_cast<uint64_t>(info.rootDirectorySector) * kXdvdfsSectorBytes;
        if (rootOffset > partitionBytes || info.rootDirectoryBytes > partitionBytes - rootOffset) {
            result.status = DiscImageStatus::InvalidVolumeDescriptor;
            result.message = "The XDVDFS root directory table points outside the selected image partition.";
            return result;
        }
        result.status = DiscImageStatus::Success;
        result.message = info.rootDirectoryBytes == 0U
                ? "A valid empty XDVDFS volume descriptor was found."
                : "A valid read-only XDVDFS volume was mounted.";
        result.volume.reset(new XdvdfsVolume(std::move(image), options, info));
        return result;
    }
    result.status = foundSignature ? DiscImageStatus::InvalidVolumeDescriptor
                                   : DiscImageStatus::VolumeDescriptorNotFound;
    result.message = foundSignature
            ? "The XDVDFS leading signature exists, but the trailing signature or volume metadata is invalid."
            : "No supported Original Xbox XDVDFS volume descriptor was found. The image may be a non-Xbox ISO, a raw dump layout not supported here, or a compressed container.";
    return result;
}

const char* XdvdfsVolume::LayoutName() const noexcept {
    return DiscLayoutName(info_.layout);
}

bool XdvdfsVolume::IsImageRangeValid(uint32_t sector, uint32_t sizeBytes) const noexcept {
    const uint64_t relative = static_cast<uint64_t>(sector) * kXdvdfsSectorBytes;
    const uint64_t partitionSize = info_.imageBytes - info_.partitionOffset;
    return relative <= partitionSize && sizeBytes <= partitionSize - relative;
}

bool XdvdfsVolume::ReadDirectoryEntry(const std::vector<uint8_t>& table, uint32_t offset,
                                     DiscDirectoryEntry* entry, uint16_t* left,
                                     uint16_t* right) const noexcept {
    if (entry == nullptr || left == nullptr || right == nullptr
            || offset > table.size() || kDirectoryEntryFixedBytes > table.size() - offset) return false;
    const uint8_t* data = table.data() + offset;
    *left = ReadLe16(data);
    *right = ReadLe16(data + 2U);
    entry->startSector = ReadLe32(data + 4U);
    entry->sizeBytes = ReadLe32(data + 8U);
    entry->attributes = data[12U];
    const uint8_t nameLength = data[13U];
    if (nameLength == 0U || nameLength > kXdvdfsMaximumNameBytes
            || static_cast<size_t>(nameLength) > table.size() - offset - kDirectoryEntryFixedBytes) return false;
    entry->name.clear();
    entry->name.reserve(nameLength);
    for (size_t index = 0U; index < nameLength; ++index) {
        const uint8_t character = data[kDirectoryEntryFixedBytes + index];
        if (character < 0x20U || character == '/' || character == '\\' || character == 0U) return false;
        entry->name.push_back(static_cast<char>(character));
    }
    if (entry->name == "." || entry->name == "..") return false;
    entry->isDirectory = (entry->attributes & kXdvdfsAttributeDirectory) != 0U;
    if (entry->isDirectory) {
        if (entry->sizeBytes != 0U
                && (entry->sizeBytes % kXdvdfsSectorBytes != 0U
                    || entry->sizeBytes > options_.maximumDirectoryTableBytes
                    || !IsImageRangeValid(entry->startSector, entry->sizeBytes))) return false;
    } else if (!IsImageRangeValid(entry->startSector, entry->sizeBytes)) {
        return false;
    }
    return true;
}

bool XdvdfsVolume::ReadDirectoryTable(uint32_t startSector, uint32_t tableBytes,
                                      const std::string& parentPath,
                                      std::vector<DiscDirectoryEntry>* entries,
                                      std::string* error, size_t depth,
                                      size_t* totalEntries) const {
    if (entries == nullptr || totalEntries == nullptr) {
        if (error != nullptr) *error = "Directory output or traversal state is missing.";
        return false;
    }
    entries->clear();
    if (depth > options_.maximumDirectoryDepth) {
        if (error != nullptr) *error = "XDVDFS directory nesting exceeds the safety depth.";
        return false;
    }
    if (tableBytes == 0U) return true;
    if (tableBytes > options_.maximumDirectoryTableBytes
            || tableBytes % kXdvdfsSectorBytes != 0U
            || !IsImageRangeValid(startSector, tableBytes)) {
        if (error != nullptr) *error = "XDVDFS directory table size or sector range is invalid.";
        return false;
    }
    const uint64_t absolute = info_.partitionOffset
            + static_cast<uint64_t>(startSector) * kXdvdfsSectorBytes;
    std::vector<uint8_t> table(tableBytes);
    if (!image_->ReadAt(absolute, table.data(), table.size())) {
        if (error != nullptr) *error = "Could not read the complete XDVDFS directory table.";
        return false;
    }
    if (table.size() >= 2U && ReadLe16(table.data()) == 0xFFFFU) return true;

    std::vector<uint32_t> pending{0U};
    std::set<uint32_t> visited;
    while (!pending.empty()) {
        const uint32_t offset = pending.back();
        pending.pop_back();
        if (offset == 0U && !visited.empty()) {
            // Offset zero is the root node only; a child pointer of zero is the
            // on-disk no-child sentinel and is never pushed below.
            continue;
        }
        if (!visited.insert(offset).second) {
            if (error != nullptr) *error = "XDVDFS directory tree contains a cycle or duplicate child pointer.";
            return false;
        }
        if (visited.size() > options_.maximumEntriesPerDirectory
                || *totalEntries >= options_.maximumTotalEntries) {
            if (error != nullptr) *error = "XDVDFS directory traversal exceeded the configured entry limit.";
            return false;
        }
        DiscDirectoryEntry entry;
        uint16_t left = 0U;
        uint16_t right = 0U;
        if (!ReadDirectoryEntry(table, offset, &entry, &left, &right)) {
            if (error != nullptr) *error = "XDVDFS directory entry is truncated, malformed or points outside the image.";
            return false;
        }
        const size_t alignedEntryBytes = (kDirectoryEntryFixedBytes + entry.name.size() + 3U) & ~size_t(3U);
        if (alignedEntryBytes > table.size() - offset) {
            if (error != nullptr) *error = "XDVDFS directory entry alignment crosses the table boundary.";
            return false;
        }
        entry.path = parentPath.empty() ? entry.name : parentPath + "/" + entry.name;
        entries->push_back(std::move(entry));
        ++(*totalEntries);
        const auto pushChild = [&](uint16_t child) -> bool {
            if (child == 0U || child == 0xFFFFU) return true;
            const uint32_t childOffset = static_cast<uint32_t>(child) * 4U;
            if (childOffset < kDirectoryEntryFixedBytes || childOffset >= table.size()) return false;
            pending.push_back(childOffset);
            return true;
        };
        if (!pushChild(left) || !pushChild(right)) {
            if (error != nullptr) *error = "XDVDFS child-tree index points outside the current directory table.";
            return false;
        }
    }
    std::sort(entries->begin(), entries->end(), [](const DiscDirectoryEntry& lhs,
                                                    const DiscDirectoryEntry& rhs) {
        return lhs.name < rhs.name;
    });
    return true;
}

bool XdvdfsVolume::ResolveDirectory(const std::string& path, uint32_t* sector,
                                    uint32_t* tableBytes, std::string* error) const {
    if (sector == nullptr || tableBytes == nullptr) {
        if (error != nullptr) *error = "Directory result pointers are missing.";
        return false;
    }
    bool valid = false;
    const std::string normalized = NormalizePath(path, &valid);
    if (!valid) {
        if (error != nullptr) *error = "Directory path contains invalid or traversal components.";
        return false;
    }
    uint32_t currentSector = info_.rootDirectorySector;
    uint32_t currentBytes = info_.rootDirectoryBytes;
    if (normalized.empty()) {
        *sector = currentSector;
        *tableBytes = currentBytes;
        return true;
    }
    size_t start = 0U;
    size_t totalEntries = 0U;
    size_t depth = 0U;
    while (start < normalized.size()) {
        ++depth;
        if (depth > options_.maximumDirectoryDepth) {
            if (error != nullptr) *error = "XDVDFS path exceeds the configured directory depth limit.";
            return false;
        }
        const size_t slash = normalized.find('/', start);
        const size_t end = slash == std::string::npos ? normalized.size() : slash;
        const std::string component = normalized.substr(start, end - start);
        std::vector<DiscDirectoryEntry> children;
        if (!ReadDirectoryTable(currentSector, currentBytes, {}, &children, error, depth, &totalEntries))
            return false;
        auto found = std::find_if(children.begin(), children.end(), [&](const DiscDirectoryEntry& child) {
            return EqualAsciiInsensitive(child.name, component);
        });
        if (found == children.end()) {
            if (error != nullptr) *error = "Directory component was not found: " + component;
            return false;
        }
        if (!found->isDirectory) {
            if (error != nullptr) *error = "A path component is a file, not a directory: " + component;
            return false;
        }
        currentSector = found->startSector;
        currentBytes = found->sizeBytes;
        if (slash == std::string::npos) break;
        start = slash + 1U;
    }
    *sector = currentSector;
    *tableBytes = currentBytes;
    return true;
}

bool XdvdfsVolume::ListDirectory(const std::string& path,
                                 std::vector<DiscDirectoryEntry>* entries,
                                 std::string* error) const {
    if (entries == nullptr) {
        if (error != nullptr) *error = "Directory output is missing.";
        return false;
    }
    uint32_t sector = 0U;
    uint32_t bytes = 0U;
    if (!ResolveDirectory(path, &sector, &bytes, error)) return false;
    bool valid = false;
    const std::string normalized = NormalizePath(path, &valid);
    if (!valid) {
        if (error != nullptr) *error = "Directory path contains invalid or traversal components.";
        return false;
    }
    const size_t depth = normalized.empty()
            ? 0U : 1U + static_cast<size_t>(std::count(normalized.begin(), normalized.end(), '/'));
    size_t totalEntries = 0U;
    if (!ReadDirectoryTable(sector, bytes, normalized, entries, error, depth, &totalEntries)) return false;
    if (entries->size() > options_.maximumEntriesPerDirectory) {
        if (error != nullptr) *error = "Directory entry count exceeds the configured safety limit.";
        return false;
    }
    return true;
}

bool XdvdfsVolume::FindFile(const std::string& path, DiscDirectoryEntry* entry,
                            std::string* error) const {
    if (entry == nullptr) {
        if (error != nullptr) *error = "File output is missing.";
        return false;
    }
    bool valid = false;
    const std::string normalized = NormalizePath(path, &valid);
    if (!valid || normalized.empty()) {
        if (error != nullptr) *error = "File path is empty or invalid.";
        return false;
    }
    const size_t slash = normalized.find_last_of('/');
    const std::string directory = slash == std::string::npos ? std::string{} : normalized.substr(0U, slash);
    const std::string filename = slash == std::string::npos ? normalized : normalized.substr(slash + 1U);
    std::vector<DiscDirectoryEntry> entries;
    if (!ListDirectory(directory, &entries, error)) return false;
    const auto found = std::find_if(entries.begin(), entries.end(), [&](const DiscDirectoryEntry& item) {
        return !item.isDirectory && EqualAsciiInsensitive(item.name, filename);
    });
    if (found == entries.end()) {
        if (error != nullptr) *error = "File was not found in the XDVDFS directory: " + path;
        return false;
    }
    *entry = *found;
    return true;
}

bool XdvdfsVolume::ReadFile(const DiscDirectoryEntry& file, uint64_t fileOffset,
                           void* destination, size_t bytes, size_t* bytesRead) const noexcept {
    if (bytesRead != nullptr) *bytesRead = 0U;
    if (file.isDirectory || (destination == nullptr && bytes != 0U)
            || fileOffset > file.sizeBytes) return false;
    const uint64_t available = static_cast<uint64_t>(file.sizeBytes) - fileOffset;
    const size_t count = static_cast<size_t>(std::min<uint64_t>(available, bytes));
    const uint64_t relative = static_cast<uint64_t>(file.startSector) * kXdvdfsSectorBytes + fileOffset;
    uint64_t absolute = 0U;
    if (!AddWithin(info_.partitionOffset, relative, count, info_.imageBytes, &absolute)) return false;
    if (count == 0U) {
        if (bytesRead != nullptr) *bytesRead = 0U;
        return true;
    }
    if (!image_->ReadAt(absolute, destination, count)) return false;
    if (bytesRead != nullptr) *bytesRead = count;
    return true;
}

const char* DiscImageStatusName(DiscImageStatus status) noexcept {
    switch (status) {
        case DiscImageStatus::Success: return "Success";
        case DiscImageStatus::InvalidArgument: return "InvalidArgument";
        case DiscImageStatus::EmptyImage: return "EmptyImage";
        case DiscImageStatus::VolumeDescriptorNotFound: return "VolumeDescriptorNotFound";
        case DiscImageStatus::InvalidVolumeDescriptor: return "InvalidVolumeDescriptor";
        case DiscImageStatus::EmptyVolume: return "EmptyVolume";
        case DiscImageStatus::InvalidDirectoryTable: return "InvalidDirectoryTable";
        case DiscImageStatus::DirectoryLimitExceeded: return "DirectoryLimitExceeded";
        case DiscImageStatus::InvalidPath: return "InvalidPath";
        case DiscImageStatus::PathNotFound: return "PathNotFound";
        case DiscImageStatus::NotDirectory: return "NotDirectory";
        case DiscImageStatus::NotFile: return "NotFile";
        case DiscImageStatus::FileRangeInvalid: return "FileRangeInvalid";
        case DiscImageStatus::ReadFailure: return "ReadFailure";
    }
    return "Unknown";
}

const char* DiscLayoutName(DiscLayout layout) noexcept {
    switch (layout) {
        case DiscLayout::StandardXbox: return "Standard Original Xbox ISO (partition offset 0)";
        case DiscLayout::RebuiltXiso: return "Rebuilt XISO (descriptor at file offset 0)";
        case DiscLayout::GlobalPartition: return "GLOBAL partition image";
        case DiscLayout::Xgd3Partition: return "XGD3 game partition image";
        case DiscLayout::Xgd2HybridPartition: return "XGD2 hybrid game partition image";
        case DiscLayout::Xgd1DualLayerPartition: return "XGD1 dual-layer game partition image";
    }
    return "Unknown layout";
}

}  // namespace ogx::xbox
