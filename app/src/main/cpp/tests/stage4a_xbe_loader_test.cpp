#include "emulator/xbox/XbeLoader.h"
#include "emulator/cpu/x86/CpuState.h"
#include "emulator/cpu/x86/X86Interpreter.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <vector>

using ogx::xbox::XbeLoadOptions;
using ogx::xbox::XbeLoadStatus;
using ogx::xbox::XbeLoader;
using ogx::cpu::x86::CpuState;
using ogx::cpu::x86::Gpr;
using ogx::cpu::x86::StepStatus;
using ogx::cpu::x86::X86Interpreter;

namespace {

constexpr uint32_t kBase = 0x00010000U;
constexpr uint32_t kRetailEntryXor = 0xA8FC57ABU;
constexpr uint32_t kRetailThunkXor = 0x5B6D40B6U;
constexpr size_t kFileSize = 0x640U;

void Put32(std::vector<uint8_t>* bytes, size_t offset, uint32_t value) {
    (*bytes)[offset] = static_cast<uint8_t>(value & 0xFFU);
    (*bytes)[offset + 1U] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
    (*bytes)[offset + 2U] = static_cast<uint8_t>((value >> 16U) & 0xFFU);
    (*bytes)[offset + 3U] = static_cast<uint8_t>((value >> 24U) & 0xFFU);
}

void Put16(std::vector<uint8_t>* bytes, size_t offset, uint16_t value) {
    (*bytes)[offset] = static_cast<uint8_t>(value & 0xFFU);
    (*bytes)[offset + 1U] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
}

void PutAscii(std::vector<uint8_t>* bytes, size_t offset, const std::string& value) {
    for (size_t index = 0U; index < value.size(); ++index)
        (*bytes)[offset + index] = static_cast<uint8_t>(value[index]);
    (*bytes)[offset + value.size()] = 0U;
}

std::vector<uint8_t> MakeXbe() {
    std::vector<uint8_t> file(kFileSize, 0U);
    file[0] = 'X'; file[1] = 'B'; file[2] = 'E'; file[3] = 'H';
    Put32(&file, 0x104U, kBase);
    Put32(&file, 0x108U, 0x500U);       // SizeOfHeaders
    Put32(&file, 0x10CU, 0x3000U);      // SizeOfImage
    Put32(&file, 0x110U, 0x178U);       // Minimum legacy image header
    Put32(&file, 0x114U, 0x65000000U);
    Put32(&file, 0x118U, kBase + 0x300U);
    Put32(&file, 0x11CU, 2U);
    Put32(&file, 0x120U, kBase + 0x200U);
    Put32(&file, 0x124U, 0U);
    Put32(&file, 0x128U, (kBase + 0x1010U) ^ kRetailEntryXor);
    Put32(&file, 0x12CU, 0U);
    Put32(&file, 0x130U, 0x10000U);
    Put32(&file, 0x158U, (kBase + 0x2040U) ^ kRetailThunkXor);
    Put32(&file, 0x160U, 0U);

    // Section 0: executable .text, with a tiny x86 diagnostic program.
    const size_t textHeader = 0x200U;
    Put32(&file, textHeader + 0x00U, 0x06U); // preload | executable
    Put32(&file, textHeader + 0x04U, kBase + 0x1000U);
    Put32(&file, textHeader + 0x08U, 0x100U);
    Put32(&file, textHeader + 0x0CU, 0x500U);
    Put32(&file, textHeader + 0x10U, 22U);
    Put32(&file, textHeader + 0x14U, kBase + 0x2A0U);
    Put32(&file, textHeader + 0x18U, 1U);

    // Section 1: writable data, with a short raw payload and a zero-fill tail.
    const size_t dataHeader = textHeader + 0x38U;
    Put32(&file, dataHeader + 0x00U, 0x01U);
    Put32(&file, dataHeader + 0x04U, kBase + 0x2000U);
    Put32(&file, dataHeader + 0x08U, 0x200U);
    Put32(&file, dataHeader + 0x0CU, 0x600U);
    Put32(&file, dataHeader + 0x10U, 8U);
    Put32(&file, dataHeader + 0x14U, kBase + 0x2A8U);
    Put32(&file, dataHeader + 0x18U, 1U);

    PutAscii(&file, 0x2A0U, ".text");
    PutAscii(&file, 0x2A8U, ".data");

    // Minimal certificate metadata: size, title ID and UTF-16 title.
    Put32(&file, 0x300U, 0x1D0U);
    Put32(&file, 0x308U, 0x12345678U);
    const std::u16string title = u"OGX TEST";
    for (size_t index = 0U; index < title.size(); ++index)
        Put16(&file, 0x30CU + index * 2U, static_cast<uint16_t>(title[index]));

    // MOV EAX,42 ; HLT
    for (size_t index = 0U; index < 16U; ++index) file[0x500U + index] = 0x90U;
    constexpr std::array<uint8_t, 6> code{0xB8U, 0x2AU, 0x00U, 0x00U, 0x00U, 0xF4U};
    for (size_t index = 0U; index < code.size(); ++index) file[0x510U + index] = code[index];
    for (size_t index = 0U; index < 8U; ++index) file[0x600U + index] = static_cast<uint8_t>(0xA0U + index);
    return file;
}

int Fail(unsigned check, const std::string& message) {
    std::cerr << "FAIL | Stage 4A check " << check << ": " << message << '\n';
    return static_cast<int>(check);
}

}  // namespace

int main() {
    unsigned check = 1U;
    const std::vector<uint8_t> validFile = MakeXbe();

    auto loaded = XbeLoader::Load(validFile);
    if (!loaded.IsSuccess()) return Fail(check, loaded.message);
    ++check;
    if (loaded.metadata.baseAddress != kBase || loaded.metadata.sizeOfHeaders != 0x500U
            || loaded.metadata.sizeOfImage != 0x3000U || loaded.metadata.sectionCount != 2U)
        return Fail(check, "fixed XBE header metadata parsed");
    ++check;
    if (loaded.metadata.entryPoint != kBase + 0x1010U
            || loaded.metadata.buildFlavor != ogx::xbox::XbeBuildFlavor::Retail)
        return Fail(check, "retail entry-point XOR key resolves inside executable section");
    ++check;
    if (loaded.metadata.kernelThunkAddress != kBase + 0x2040U
            || loaded.metadata.kernelThunkXorKey != kRetailThunkXor)
        return Fail(check, "retail kernel-thunk XOR key resolves to mapped image address");
    ++check;
    if (loaded.metadata.certificateTitleId != 0x12345678U
            || loaded.metadata.certificateTitle != u"OGX TEST")
        return Fail(check, "certificate title ID and UTF-16 title parsed");
    ++check;
    if (loaded.sections.size() != 2U || loaded.sections[0].name != ".text"
            || loaded.sections[1].name != ".data")
        return Fail(check, "section names resolved after image mapping");
    ++check;
    if (!loaded.IsExecutable(kBase + 0x1010U, 6U)
            || loaded.IsWritable(kBase + 0x1010U)
            || !loaded.IsWritable(kBase + 0x2000U)
            || !loaded.IsMapped(kBase + 0x2050U))
        return Fail(check, "section access metadata exposes executable/writable/mapped ranges");
    ++check;

    std::array<uint8_t, 6> copiedCode{};
    if (!loaded.memory->ReadBytes(kBase + 0x1010U, copiedCode.data(), copiedCode.size())
            || copiedCode != std::array<uint8_t, 6>{0xB8U, 0x2AU, 0x00U, 0x00U, 0x00U, 0xF4U})
        return Fail(check, "raw executable section copied to its virtual address");
    ++check;
    uint8_t zeroFill = 0xFFU;
    if (!loaded.memory->Read8(kBase + 0x2008U, &zeroFill) || zeroFill != 0U)
        return Fail(check, "virtual section tail is zero-filled");
    ++check;
    uint8_t rawData = 0U;
    if (!loaded.memory->Read8(kBase + 0x2007U, &rawData) || rawData != 0xA7U)
        return Fail(check, "raw data section bytes copied correctly");
    ++check;

    // End-to-end loader -> existing CPU interpreter smoke test. This is an
    // XBE parser/mapper test, not a kernel-backed retail game boot.
    CpuState cpu;
    cpu.Reset(loaded.metadata.entryPoint, kBase + loaded.metadata.sizeOfImage - 0x10U);
    X86Interpreter interpreter;
    auto step = interpreter.Step(cpu, *loaded.memory);
    if (step.status != StepStatus::Executed || cpu.Reg(Gpr::Eax) != 42U
            || cpu.eip != kBase + 0x1015U)
        return Fail(check, "loaded XBE entry point executes MOV EAX,42 through existing interpreter");
    ++check;
    step = interpreter.Step(cpu, *loaded.memory);
    if (step.status != StepStatus::Halted || !cpu.halted || cpu.eip != kBase + 0x1016U)
        return Fail(check, "loaded XBE code reaches HLT through existing interpreter");
    ++check;

    // Debug and beta entry-point flavors are also supported.
    auto debugFile = validFile;
    Put32(&debugFile, 0x128U, (kBase + 0x1010U) ^ 0x94859D4BU);
    auto debugLoaded = XbeLoader::Load(debugFile);
    if (!debugLoaded.IsSuccess() || debugLoaded.metadata.buildFlavor != ogx::xbox::XbeBuildFlavor::Debug)
        return Fail(check, "debug entry-point XOR flavor resolves");
    ++check;
    auto betaFile = validFile;
    Put32(&betaFile, 0x128U, (kBase + 0x1010U) ^ 0xE682F45BU);
    auto betaLoaded = XbeLoader::Load(betaFile);
    if (!betaLoaded.IsSuccess() || betaLoaded.metadata.buildFlavor != ogx::xbox::XbeBuildFlavor::Beta)
        return Fail(check, "beta entry-point XOR flavor resolves");
    ++check;

    if (XbeLoader::Load({}).status != XbeLoadStatus::EmptyInput)
        return Fail(check, "empty input rejected");
    ++check;
    if (XbeLoader::Load(std::span<const uint8_t>(validFile.data(), 0x100U)).status
            != XbeLoadStatus::TruncatedHeader)
        return Fail(check, "truncated fixed header rejected");
    ++check;
    auto badMagic = validFile;
    badMagic[0] = 'P';
    if (XbeLoader::Load(badMagic).status != XbeLoadStatus::BadMagic)
        return Fail(check, "non-XBE magic rejected");
    ++check;
    auto badHeader = validFile;
    Put32(&badHeader, 0x10CU, 0x400U);
    if (XbeLoader::Load(badHeader).status != XbeLoadStatus::InvalidHeader)
        return Fail(check, "image smaller than header rejected");
    ++check;
    auto overBudget = validFile;
    Put32(&overBudget, 0x10CU, 65U * 1024U * 1024U);
    if (XbeLoader::Load(overBudget).status != XbeLoadStatus::ImageTooLarge)
        return Fail(check, "image above 64 MiB default allocation budget rejected");
    ++check;
    auto badTable = validFile;
    Put32(&badTable, 0x120U, kBase + 0x4F0U);
    if (XbeLoader::Load(badTable).status != XbeLoadStatus::InvalidSectionTable)
        return Fail(check, "section table outside bounded header rejected");
    ++check;
    auto badRaw = validFile;
    Put32(&badRaw, 0x20CU, 0xFFFFFFF0U);
    if (XbeLoader::Load(badRaw).status != XbeLoadStatus::InvalidSection)
        return Fail(check, "section raw range outside file rejected");
    ++check;
    auto overlap = validFile;
    Put32(&overlap, 0x23CU, kBase + 0x1080U);
    if (XbeLoader::Load(overlap).status != XbeLoadStatus::OverlappingSections)
        return Fail(check, "overlapping virtual sections rejected");
    ++check;
    auto badEntry = validFile;
    Put32(&badEntry, 0x128U, 0x12345678U);
    if (XbeLoader::Load(badEntry).status != XbeLoadStatus::InvalidEntryPoint)
        return Fail(check, "entry point that does not resolve into executable section rejected");
    ++check;
    auto badCertificate = validFile;
    Put32(&badCertificate, 0x300U, 0xFFFFFFFFU);
    if (XbeLoader::Load(badCertificate).status != XbeLoadStatus::InvalidCertificate)
        return Fail(check, "out-of-image certificate size rejected");
    ++check;
    auto badLibraryTable = validFile;
    Put32(&badLibraryTable, 0x160U, 1U);
    Put32(&badLibraryTable, 0x164U, kBase + 0x2FFFU);
    if (XbeLoader::Load(badLibraryTable).status != XbeLoadStatus::InvalidHeader)
        return Fail(check, "truncated library-version table rejected");
    ++check;
    auto badTls = validFile;
    Put32(&badTls, 0x12CU, kBase + 0x2FF0U);
    if (XbeLoader::Load(badTls).status != XbeLoadStatus::InvalidHeader)
        return Fail(check, "truncated TLS directory rejected");
    ++check;
    auto badLogo = validFile;
    Put32(&badLogo, 0x170U, kBase + 0x2FF0U);
    Put32(&badLogo, 0x174U, 0x40U);
    if (XbeLoader::Load(badLogo).status != XbeLoadStatus::InvalidHeader)
        return Fail(check, "logo bitmap range outside image rejected");
    ++check;
    auto badSectionName = validFile;
    Put32(&badSectionName, 0x214U, 0xF0000000U);
    if (XbeLoader::Load(badSectionName).status != XbeLoadStatus::InvalidSection)
        return Fail(check, "section name pointer outside image rejected");
    ++check;
    auto rawLargerThanVirtual = validFile;
    Put32(&rawLargerThanVirtual, 0x210U, 0x101U);
    if (XbeLoader::Load(rawLargerThanVirtual).status != XbeLoadStatus::InvalidSection)
        return Fail(check, "raw section payload larger than virtual section rejected");
    ++check;
    auto wrappedImage = validFile;
    Put32(&wrappedImage, 0x104U, 0xFFFFF000U);
    if (XbeLoader::Load(wrappedImage).status != XbeLoadStatus::InvalidHeader)
        return Fail(check, "32-bit guest image address wrap rejected");
    ++check;
    auto tooManySections = validFile;
    Put32(&tooManySections, 0x11CU, 97U);
    if (XbeLoader::Load(tooManySections).status != XbeLoadStatus::InvalidHeader)
        return Fail(check, "section count above configured maximum rejected");
    ++check;

    std::cout << "PASS | Stage 4A XBE loader: " << (check - 1U)
              << " focused checks; synthetic XBE mapped and executed by interpreter.\n";
    return 0;
}
