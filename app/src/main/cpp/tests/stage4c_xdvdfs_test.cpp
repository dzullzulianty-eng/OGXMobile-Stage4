#include "emulator/xbox/DiscImage.h"
#include "emulator/xbox/XbeLoader.h"
#include "emulator/xbox/XbeExecutionSession.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

using namespace ogx::xbox;

namespace {

constexpr uint64_t kGlobalOffset = 0x0FD90000ULL;
constexpr uint32_t kRootSector = 0x108U;
constexpr uint32_t kXbeSector = 0x109U;
constexpr uint32_t kFolderSector = 0x10AU;
constexpr uint32_t kTextSector = 0x10BU;
constexpr uint32_t kInnerXbeSector = 0x10CU;
constexpr uint32_t kXbeBase = 0x00010000U;
constexpr uint32_t kEntryXor = 0xA8FC57ABU;
constexpr uint32_t kThunkXor = 0x5B6D40B6U;
constexpr size_t kXdvdfsSector = 2048U;

void Put16(std::vector<uint8_t>* bytes, size_t offset, uint16_t value) {
    (*bytes)[offset] = static_cast<uint8_t>(value & 0xFFU);
    (*bytes)[offset + 1U] = static_cast<uint8_t>(value >> 8U);
}

void Put32(std::vector<uint8_t>* bytes, size_t offset, uint32_t value) {
    (*bytes)[offset] = static_cast<uint8_t>(value & 0xFFU);
    (*bytes)[offset + 1U] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
    (*bytes)[offset + 2U] = static_cast<uint8_t>((value >> 16U) & 0xFFU);
    (*bytes)[offset + 3U] = static_cast<uint8_t>((value >> 24U) & 0xFFU);
}

void Put64(std::vector<uint8_t>* bytes, size_t offset, uint64_t value) {
    Put32(bytes, offset, static_cast<uint32_t>(value));
    Put32(bytes, offset + 4U, static_cast<uint32_t>(value >> 32U));
}

void PutAscii(std::vector<uint8_t>* bytes, size_t offset, const std::string& value) {
    for (size_t index = 0U; index < value.size(); ++index)
        (*bytes)[offset + index] = static_cast<uint8_t>(value[index]);
}

bool Equal(const std::string& lhs, const std::string& rhs) {
    if (lhs.size() != rhs.size()) return false;
    for (size_t index = 0U; index < lhs.size(); ++index) {
        const auto a = static_cast<unsigned char>(lhs[index]);
        const auto b = static_cast<unsigned char>(rhs[index]);
        if (std::toupper(a) != std::toupper(b)) return false;
    }
    return true;
}

std::vector<uint8_t> MakeXbe() {
    std::vector<uint8_t> file(0x640U, 0U);
    file[0] = 'X'; file[1] = 'B'; file[2] = 'E'; file[3] = 'H';
    Put32(&file, 0x104U, kXbeBase);
    Put32(&file, 0x108U, 0x500U);
    Put32(&file, 0x10CU, 0x3000U);
    Put32(&file, 0x110U, 0x178U);
    Put32(&file, 0x118U, kXbeBase + 0x300U);
    Put32(&file, 0x11CU, 2U);
    Put32(&file, 0x120U, kXbeBase + 0x200U);
    Put32(&file, 0x128U, (kXbeBase + 0x1010U) ^ kEntryXor);
    Put32(&file, 0x130U, 0x10000U);
    Put32(&file, 0x158U, (kXbeBase + 0x2040U) ^ kThunkXor);

    // RX .text section
    Put32(&file, 0x200U, 0x06U);
    Put32(&file, 0x204U, kXbeBase + 0x1000U);
    Put32(&file, 0x208U, 0x100U);
    Put32(&file, 0x20CU, 0x500U);
    Put32(&file, 0x210U, 0x100U);
    Put32(&file, 0x214U, kXbeBase + 0x2A0U);
    // RW .data section; includes a zero-terminated kernel thunk table.
    Put32(&file, 0x238U, 0x01U);
    Put32(&file, 0x23CU, kXbeBase + 0x2000U);
    Put32(&file, 0x240U, 0x200U);
    Put32(&file, 0x244U, 0x600U);
    Put32(&file, 0x248U, 0x40U);
    Put32(&file, 0x24CU, kXbeBase + 0x2A8U);
    PutAscii(&file, 0x2A0U, ".text");
    file[0x2A5U] = 0U;
    PutAscii(&file, 0x2A8U, ".data");
    file[0x2ADU] = 0U;
    Put32(&file, 0x300U, 0x1D0U);
    Put32(&file, 0x308U, 0x4F475843U); // OGXC
    const std::u16string title = u"OGX DIAGNOSTIC ONLY";
    for (size_t index = 0U; index < title.size(); ++index)
        Put16(&file, 0x30CU + index * 2U, static_cast<uint16_t>(title[index]));

    // MOV EAX, 0x4F4758 ('OGX'); HLT. Not a retail game.
    constexpr std::array<uint8_t, 6> code{0xB8U, 0x58U, 0x47U, 0x4FU, 0x00U, 0xF4U};
    std::copy(code.begin(), code.end(), file.begin() + 0x510U);
    // Empty kernel thunk table terminator is the zero-filled DWORD at file 0x640? 
    // It maps at guest VA +0x2040 from the zero-filled virtual .data section.
    return file;
}

class MemoryImage final : public RandomAccessImage {
public:
    explicit MemoryImage(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}
    uint64_t Size() const noexcept override { return bytes_.size(); }
    bool ReadAt(uint64_t offset, void* destination, size_t bytes) const noexcept override {
        ++readCalls;
        bytesRead += bytes;
        if ((destination == nullptr && bytes != 0U) || offset > bytes_.size()
                || bytes > bytes_.size() - static_cast<size_t>(offset)) return false;
        if (bytes != 0U)
            std::copy_n(bytes_.data() + static_cast<size_t>(offset), bytes,
                        static_cast<uint8_t*>(destination));
        return true;
    }
    mutable size_t readCalls = 0U;
    mutable uint64_t bytesRead = 0U;
private:
    std::vector<uint8_t> bytes_;
};

class SparseImage final : public RandomAccessImage {
public:
    struct Segment { uint64_t offset; std::vector<uint8_t> bytes; };
    explicit SparseImage(uint64_t size) : size_(size) {}
    void Add(uint64_t offset, std::vector<uint8_t> bytes) {
        segments_.push_back({offset, std::move(bytes)});
    }
    uint64_t Size() const noexcept override { return size_; }
    bool ReadAt(uint64_t offset, void* destination, size_t bytes) const noexcept override {
        ++readCalls;
        bytesRead += bytes;
        if ((destination == nullptr && bytes != 0U) || offset > size_ || bytes > size_ - offset) return false;
        for (const Segment& segment : segments_) {
            if (offset >= segment.offset && bytes <= segment.bytes.size()
                    && offset - segment.offset <= segment.bytes.size() - bytes) {
                if (bytes != 0U)
                    std::copy_n(segment.bytes.data() + static_cast<size_t>(offset - segment.offset),
                                bytes, static_cast<uint8_t*>(destination));
                return true;
            }
        }
        return false;
    }
    mutable size_t readCalls = 0U;
    mutable uint64_t bytesRead = 0U;
private:
    uint64_t size_;
    std::vector<Segment> segments_;
};

void WriteDirectoryEntry(std::vector<uint8_t>* image, size_t tableOffset,
                         uint16_t left, uint16_t right, uint32_t startSector,
                         uint32_t size, uint8_t attributes, const std::string& name) {
    Put16(image, tableOffset, left);
    Put16(image, tableOffset + 2U, right);
    Put32(image, tableOffset + 4U, startSector);
    Put32(image, tableOffset + 8U, size);
    (*image)[tableOffset + 12U] = attributes;
    (*image)[tableOffset + 13U] = static_cast<uint8_t>(name.size());
    PutAscii(image, tableOffset + 14U, name);
}

std::vector<uint8_t> MakeXiso(uint64_t partitionOffset = 0U,
                              uint32_t descriptorSector = 32U) {
    const uint64_t minimumSize = partitionOffset + 0x100000U;
    std::vector<uint8_t> image(static_cast<size_t>(minimumSize), 0U);
    const size_t descriptor = static_cast<size_t>(partitionOffset
            + static_cast<uint64_t>(descriptorSector) * kXdvdfsSector);
    const std::string magic = "MICROSOFT*XBOX*MEDIA";
    PutAscii(&image, descriptor, magic);
    Put32(&image, descriptor + 0x14U, kRootSector);
    Put32(&image, descriptor + 0x18U, 2048U);
    Put64(&image, descriptor + 0x1CU, 0x01D9000000000000ULL);
    PutAscii(&image, descriptor + 0x7ECU, magic);

    const size_t root = static_cast<size_t>(partitionOffset + kRootSector * kXdvdfsSector);
    // Root table binary tree: "folder" is the root node, default.xbe is its
    // left child, root.txt is its right child. Child pointers are 4-byte units.
    WriteDirectoryEntry(&image, root, 8U, 16U, kFolderSector, 2048U, 0x10U, "folder");
    WriteDirectoryEntry(&image, root + 32U, 0U, 0U, kXbeSector,
                        static_cast<uint32_t>(MakeXbe().size()), 0x20U, "default.xbe");
    WriteDirectoryEntry(&image, root + 64U, 0U, 0U, kTextSector, 5U, 0x80U, "root.txt");

    const size_t folder = static_cast<size_t>(partitionOffset + kFolderSector * kXdvdfsSector);
    WriteDirectoryEntry(&image, folder, 0U, 0U, kInnerXbeSector,
                        static_cast<uint32_t>(MakeXbe().size()), 0x20U, "inner.xbe");

    const std::vector<uint8_t> xbe = MakeXbe();
    std::copy(xbe.begin(), xbe.end(), image.begin()
            + static_cast<size_t>(partitionOffset + kXbeSector * kXdvdfsSector));
    std::copy(xbe.begin(), xbe.end(), image.begin()
            + static_cast<size_t>(partitionOffset + kInnerXbeSector * kXdvdfsSector));
    constexpr std::array<uint8_t, 5> text{'O','G','X','\n','!'};
    std::copy(text.begin(), text.end(), image.begin()
            + static_cast<size_t>(partitionOffset + kTextSector * kXdvdfsSector));
    return image;
}

int Fail(unsigned check, const std::string& message) {
    std::cerr << "FAIL | Stage 4C check " << check << ": " << message << '\n';
    return static_cast<int>(check);
}

int SmokeXisoFile(const char* path) {
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return Fail(1U, "diagnostic XISO file cannot be opened");
    std::string error;
    auto source = FileDescriptorImage::Create(fd, &error);
    if (source == nullptr) {
        ::close(fd);
        return Fail(2U, "diagnostic XISO file descriptor is not seekable: " + error);
    }
    auto mounted = XdvdfsVolume::Mount(source);
    if (!mounted.IsSuccess()) {
        ::close(fd);
        return Fail(3U, "diagnostic XISO could not be mounted: " + mounted.message);
    }
    DiscDirectoryEntry xbeEntry;
    if (!mounted.volume->FindFile("default.xbe", &xbeEntry, &error)) {
        ::close(fd);
        return Fail(4U, "diagnostic XISO does not contain root default.xbe: " + error);
    }
    std::vector<uint8_t> xbe(xbeEntry.sizeBytes);
    size_t count = 0U;
    if (!mounted.volume->ReadFile(xbeEntry, 0U, xbe.data(), xbe.size(), &count)
            || count != xbe.size()) {
        ::close(fd);
        return Fail(5U, "diagnostic XBE could not be read from the XISO");
    }
    ::close(fd);
    auto loaded = XbeLoader::Load(xbe);
    if (!loaded.IsSuccess()) return Fail(6U, "diagnostic XBE parser rejected the sample: " + loaded.message);
    ogx::xbox::XbeExecutionSession session;
    const auto prepared = session.Prepare(std::move(loaded));
    if (!prepared.IsReady()) return Fail(7U, "diagnostic XBE session could not be prepared: " + prepared.message);
    const auto run = session.RunSlice(16U);
    if (run.status != ogx::xbox::XbeSessionStatus::Halted
            || session.Cpu().Reg(ogx::cpu::x86::Gpr::Eax) != 0x004F4758U)
        return Fail(8U, "diagnostic XBE did not reach its expected HLT test marker");
    std::cout << "PASS | Diagnostic XISO mounted, default.xbe extracted and XBE bootstrap halted with EAX=0x004F4758. NOT A GAME.\n";
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1) return SmokeXisoFile(argv[1]);
    unsigned check = 1U;
    auto image = std::make_shared<MemoryImage>(MakeXiso());
    auto mounted = XdvdfsVolume::Mount(image);
    if (!mounted.IsSuccess()) return Fail(check, mounted.message);
    ++check;
    if (mounted.volume->Info().layout != DiscLayout::StandardXbox
            || mounted.volume->Info().descriptorSector != 32U
            || mounted.volume->Info().rootDirectorySector != kRootSector)
        return Fail(check, "standard sector-32 XDVDFS descriptor is detected");
    ++check;

    std::vector<DiscDirectoryEntry> root;
    std::string error;
    if (!mounted.volume->ListDirectory("/", &root, &error) || root.size() != 3U)
        return Fail(check, "root directory tree is listed: " + error);
    ++check;
    const auto hasName = [&root](const std::string& name, bool directory) {
        return std::any_of(root.begin(), root.end(), [&](const DiscDirectoryEntry& entry) {
            return Equal(entry.name, name) && entry.isDirectory == directory;
        });
    };
    // local lambda helper avoids dependence on platform locale for ASCII names.
    if (!hasName("folder", true) || !hasName("default.xbe", false)
            || !hasName("root.txt", false))
        return Fail(check, "directory flag and XDVDFS attributes are interpreted correctly");
    ++check;

    DiscDirectoryEntry defaultXbe;
    if (!mounted.volume->FindFile("DEFAULT.XBE", &defaultXbe, &error)
            || defaultXbe.sizeBytes != MakeXbe().size())
        return Fail(check, "case-insensitive default.xbe lookup: " + error);
    ++check;
    std::vector<uint8_t> extracted(defaultXbe.sizeBytes);
    size_t bytesRead = 0U;
    if (!mounted.volume->ReadFile(defaultXbe, 0U, extracted.data(), extracted.size(), &bytesRead)
            || bytesRead != extracted.size() || extracted[0] != 'X'
            || extracted[1] != 'B' || extracted[2] != 'E' || extracted[3] != 'H')
        return Fail(check, "XBE file data is read lazily from the disc image");
    ++check;
    auto parsedXbe = XbeLoader::Load(extracted);
    if (!parsedXbe.IsSuccess() || parsedXbe.metadata.entryPoint != kXbeBase + 0x1010U)
        return Fail(check, "default.xbe extracted from XISO passes the existing XBE parser");
    ++check;
    ogx::xbox::XbeExecutionSession bootstrap;
    const auto prepared = bootstrap.Prepare(std::move(parsedXbe));
    if (!prepared.IsReady())
        return Fail(check, "default.xbe from XISO prepares the bounded guest execution session: " + prepared.message);
    const auto run = bootstrap.RunSlice(16U);
    if (run.status != ogx::xbox::XbeSessionStatus::Halted
            || bootstrap.Cpu().Reg(ogx::cpu::x86::Gpr::Eax) != 0x004F4758U)
        return Fail(check, "diagnostic XBE reached MOV EAX,'OGX' and HLT through the interpreter");
    ++check;

    DiscDirectoryEntry inner;
    if (!mounted.volume->FindFile("folder/inner.xbe", &inner, &error)
            || inner.sizeBytes != extracted.size())
        return Fail(check, "nested XDVDFS directory lookup: " + error);
    ++check;
    std::array<uint8_t, 16> tail{};
    if (!mounted.volume->ReadFile(inner, inner.sizeBytes - 3U, tail.data(), tail.size(), &bytesRead)
            || bytesRead != 3U)
        return Fail(check, "file reads clamp at the declared XDVDFS file size");
    ++check;

    if (mounted.volume->FindFile("../default.xbe", &inner, &error))
        return Fail(check, "path traversal components are rejected");
    ++check;
    if (mounted.volume->FindFile("folder/does-not-exist.xbe", &inner, &error))
        return Fail(check, "missing file lookup reports failure");
    ++check;

    DiscImageOptions shallowOptions;
    shallowOptions.maximumDirectoryDepth = 1U;
    auto shallowMount = XdvdfsVolume::Mount(std::make_shared<MemoryImage>(MakeXiso()), shallowOptions);
    if (!shallowMount.IsSuccess()
            || shallowMount.volume->FindFile("folder/does-not-exist/deeper.xbe", &inner, &error)
            || error.find("depth limit") == std::string::npos)
        return Fail(check, "configured directory-depth limit is enforced for nested directory paths");
    ++check;

    auto rebuilt = std::make_shared<MemoryImage>(MakeXiso(0U, 0U));
    auto rebuiltMount = XdvdfsVolume::Mount(rebuilt);
    if (!rebuiltMount.IsSuccess() || rebuiltMount.volume->Info().layout != DiscLayout::RebuiltXiso)
        return Fail(check, "rebuilt XISO with volume descriptor at offset zero is detected");
    ++check;

    // Sparse source proves partition-offset detection without allocating a
    // 266 MiB buffer in the test process.
    auto sparse = std::make_shared<SparseImage>(kGlobalOffset + 0x100000U);
    sparse->Add(kGlobalOffset, MakeXiso());
    auto globalMount = XdvdfsVolume::Mount(sparse);
    if (!globalMount.IsSuccess() || globalMount.volume->Info().layout != DiscLayout::GlobalPartition
            || globalMount.volume->Info().partitionOffset != kGlobalOffset)
        return Fail(check, "GLOBAL partition XISO variant is detected using sparse random-access reads");
    ++check;
    if (sparse->bytesRead > 16U * 1024U)
        return Fail(check, "mounting a large image reads only small metadata ranges");
    ++check;

    auto invalidMagic = MakeXiso();
    invalidMagic[0x10000U + 0x7ECU] = 'X';
    if (XdvdfsVolume::Mount(std::make_shared<MemoryImage>(std::move(invalidMagic))).status
            != DiscImageStatus::InvalidVolumeDescriptor)
        return Fail(check, "invalid leading/trailing volume signatures are rejected");
    ++check;

    auto invalidRoot = MakeXiso();
    Put32(&invalidRoot, 0x10000U + 0x14U, 0xFFFFFFFFU);
    if (XdvdfsVolume::Mount(std::make_shared<MemoryImage>(std::move(invalidRoot))).status
            != DiscImageStatus::InvalidVolumeDescriptor)
        return Fail(check, "root directory sector outside the image is rejected");
    ++check;

    auto invalidPointer = MakeXiso();
    Put16(&invalidPointer, kRootSector * kXdvdfsSector, 0x7FFFU);
    auto badPointerMount = XdvdfsVolume::Mount(std::make_shared<MemoryImage>(std::move(invalidPointer)));
    std::vector<DiscDirectoryEntry> badEntries;
    if (!badPointerMount.IsSuccess()
            || badPointerMount.volume->ListDirectory("", &badEntries, &error))
        return Fail(check, "directory subtree pointers outside the table are rejected");
    ++check;

    auto cyclic = MakeXiso();
    Put16(&cyclic, kRootSector * kXdvdfsSector + 32U, 8U);
    auto cyclicMount = XdvdfsVolume::Mount(std::make_shared<MemoryImage>(std::move(cyclic)));
    if (!cyclicMount.IsSuccess() || cyclicMount.volume->ListDirectory("", &badEntries, &error))
        return Fail(check, "directory binary-tree cycles and duplicate child links are rejected");
    ++check;

    auto truncatedName = MakeXiso();
    truncatedName[kRootSector * kXdvdfsSector + 13U] = 255U;
    auto truncatedMount = XdvdfsVolume::Mount(std::make_shared<MemoryImage>(std::move(truncatedName)));
    if (!truncatedMount.IsSuccess() || truncatedMount.volume->ListDirectory("", &badEntries, &error))
        return Fail(check, "truncated/oversized directory names are rejected");
    ++check;

    auto empty = MakeXiso();
    Put32(&empty, 0x10000U + 0x14U, 0U);
    Put32(&empty, 0x10000U + 0x18U, 0U);
    auto emptyMount = XdvdfsVolume::Mount(std::make_shared<MemoryImage>(std::move(empty)));
    if (!emptyMount.IsSuccess() || !emptyMount.volume->ListDirectory("", &badEntries, &error)
            || !badEntries.empty())
        return Fail(check, "valid empty XDVDFS volume mounts as an empty filesystem");
    ++check;

    auto badSize = MakeXiso();
    Put32(&badSize, 0x10000U + 0x18U, 2049U);
    if (XdvdfsVolume::Mount(std::make_shared<MemoryImage>(std::move(badSize))).status
            != DiscImageStatus::InvalidVolumeDescriptor)
        return Fail(check, "unaligned root directory table size is rejected");
    ++check;

    auto tooLarge = MakeXiso();
    DiscImageOptions smallLimits;
    smallLimits.maximumDirectoryTableBytes = 1024U;
    if (XdvdfsVolume::Mount(std::make_shared<MemoryImage>(std::move(tooLarge)), smallLimits).status
            != DiscImageStatus::InvalidArgument)
        return Fail(check, "invalid safety limits are rejected before parsing");
    ++check;

    const char* path = "/tmp/ogx_stage4c_disc_testXXXXXX";
    std::array<char, 64> tempPath{};
    std::copy(path, path + std::strlen(path) + 1U, tempPath.begin());
    const int fd = ::mkstemp(tempPath.data());
    if (fd < 0) return Fail(check, "temporary file for pread source can be created");
    const std::vector<uint8_t> fdImage = MakeXiso();
    const ssize_t written = ::write(fd, fdImage.data(), fdImage.size());
    if (written != static_cast<ssize_t>(fdImage.size())) {
        ::close(fd); ::unlink(tempPath.data());
        return Fail(check, "temporary test image can be written");
    }
    std::string fdError;
    auto fdSource = FileDescriptorImage::Create(fd, &fdError);
    auto fdMounted = XdvdfsVolume::Mount(fdSource);
    const bool fdPassed = fdMounted.IsSuccess()
            && fdMounted.volume->FindFile("default.xbe", &defaultXbe, &error);
    ::close(fd);
    ::unlink(tempPath.data());
    if (!fdPassed) return Fail(check, "borrowed seekable file descriptor can mount through pread: " + fdError + error);
    ++check;

    int pipeDescriptors[2] = {-1, -1};
    if (::pipe(pipeDescriptors) != 0) return Fail(check, "non-seekable pipe can be created for provider fallback test");
    const std::array<uint8_t, 4> pipeBytes{'I','S','O','!'};
    const ssize_t pipeWritten = ::write(pipeDescriptors[1], pipeBytes.data(), pipeBytes.size());
    if (pipeWritten != static_cast<ssize_t>(pipeBytes.size())) {
        ::close(pipeDescriptors[0]);
        ::close(pipeDescriptors[1]);
        return Fail(check, "non-seekable pipe fixture can be written");
    }
    std::string pipeError;
    auto pipeSource = FileDescriptorImage::Create(pipeDescriptors[0], &pipeError);
    ::close(pipeDescriptors[0]);
    ::close(pipeDescriptors[1]);
    if (pipeSource != nullptr || pipeError.find("SEEKABLE_SOURCE_REQUIRED") == std::string::npos)
        return Fail(check, "non-seekable document descriptors are identified for Android cache fallback");
    ++check;

    std::cout << "PASS | Stage 4C XDVDFS checks: " << (check - 1U) << '\n';
    return 0;
}
