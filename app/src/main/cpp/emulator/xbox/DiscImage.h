#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace ogx::xbox {

constexpr uint32_t kXdvdfsSectorBytes = 2048U;
constexpr size_t kXdvdfsVolumeDescriptorBytes = 2048U;
constexpr uint8_t kXdvdfsAttributeDirectory = 0x10U;
constexpr size_t kXdvdfsMaximumNameBytes = 255U;

/** Read-only random-access view over a disc image. Reads must be exact. */
class RandomAccessImage {
public:
    virtual ~RandomAccessImage() = default;
    virtual uint64_t Size() const noexcept = 0;
    virtual bool ReadAt(uint64_t offset, void* destination, size_t bytes) const noexcept = 0;
};

/** Borrowed POSIX/Android file descriptor. The owner must keep it open while used. */
class FileDescriptorImage final : public RandomAccessImage {
public:
    static std::shared_ptr<FileDescriptorImage> Create(int fileDescriptor,
                                                        std::string* error = nullptr);
    uint64_t Size() const noexcept override { return size_; }
    bool ReadAt(uint64_t offset, void* destination, size_t bytes) const noexcept override;
    int FileDescriptor() const noexcept { return fd_; }

private:
    FileDescriptorImage(int fd, uint64_t size) noexcept : fd_(fd), size_(size) {}
    int fd_ = -1;
    uint64_t size_ = 0U;
};

enum class DiscImageStatus : uint8_t {
    Success,
    InvalidArgument,
    EmptyImage,
    VolumeDescriptorNotFound,
    InvalidVolumeDescriptor,
    EmptyVolume,
    InvalidDirectoryTable,
    DirectoryLimitExceeded,
    InvalidPath,
    PathNotFound,
    NotDirectory,
    NotFile,
    FileRangeInvalid,
    ReadFailure
};

enum class DiscLayout : uint8_t {
    StandardXbox,
    RebuiltXiso,
    GlobalPartition,
    Xgd3Partition,
    Xgd2HybridPartition,
    Xgd1DualLayerPartition
};

struct DiscImageOptions {
    size_t maximumDirectoryTableBytes = 4U * 1024U * 1024U;
    size_t maximumEntriesPerDirectory = 16384U;
    size_t maximumTotalEntries = 100000U;
    size_t maximumDirectoryDepth = 32U;
};

struct DiscImageInfo {
    uint64_t imageBytes = 0U;
    uint64_t partitionOffset = 0U;
    uint64_t descriptorOffset = 0U;
    uint64_t volumeTimestampFileTime = 0U;
    uint32_t descriptorSector = 32U;
    uint32_t rootDirectorySector = 0U;
    uint32_t rootDirectoryBytes = 0U;
    DiscLayout layout = DiscLayout::StandardXbox;
};

struct DiscDirectoryEntry {
    std::string name;
    std::string path;
    uint32_t startSector = 0U;
    uint32_t sizeBytes = 0U;
    uint8_t attributes = 0U;
    bool isDirectory = false;
};

struct DiscImageMountResult;

class XdvdfsVolume final {
public:
    static DiscImageMountResult Mount(std::shared_ptr<RandomAccessImage> image,
                                      const DiscImageOptions& options = {});

    const DiscImageInfo& Info() const noexcept { return info_; }
    const char* LayoutName() const noexcept;

    bool ListDirectory(const std::string& path,
                       std::vector<DiscDirectoryEntry>* entries,
                       std::string* error = nullptr) const;
    bool FindFile(const std::string& path,
                  DiscDirectoryEntry* entry,
                  std::string* error = nullptr) const;
    bool ReadFile(const DiscDirectoryEntry& file, uint64_t fileOffset,
                  void* destination, size_t bytes,
                  size_t* bytesRead = nullptr) const noexcept;

private:
    XdvdfsVolume(std::shared_ptr<RandomAccessImage> image,
                 DiscImageOptions options, DiscImageInfo info) noexcept;

    bool ReadDirectoryTable(uint32_t startSector, uint32_t tableBytes,
                            const std::string& parentPath,
                            std::vector<DiscDirectoryEntry>* entries,
                            std::string* error,
                            size_t depth,
                            size_t* totalEntries) const;
    bool ResolveDirectory(const std::string& path,
                          uint32_t* sector, uint32_t* tableBytes,
                          std::string* error) const;
    bool ReadDirectoryEntry(const std::vector<uint8_t>& table, uint32_t offset,
                            DiscDirectoryEntry* entry, uint16_t* left,
                            uint16_t* right) const noexcept;
    bool IsImageRangeValid(uint32_t sector, uint32_t sizeBytes) const noexcept;

    std::shared_ptr<RandomAccessImage> image_;
    DiscImageOptions options_;
    DiscImageInfo info_;
};

struct DiscImageMountResult {
    DiscImageStatus status = DiscImageStatus::InvalidArgument;
    std::string message;
    std::unique_ptr<XdvdfsVolume> volume;

    bool IsSuccess() const noexcept { return status == DiscImageStatus::Success && volume != nullptr; }
};

const char* DiscImageStatusName(DiscImageStatus status) noexcept;
const char* DiscLayoutName(DiscLayout layout) noexcept;

}  // namespace ogx::xbox
