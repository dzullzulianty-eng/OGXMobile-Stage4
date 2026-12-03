#include "Arm64Jit.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(__aarch64__)
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace ogx::cpu::x86 {
namespace {

constexpr uint32_t kGprOffset = static_cast<uint32_t>(offsetof(CpuState, gpr));
constexpr uint32_t kEipOffset = static_cast<uint32_t>(offsetof(CpuState, eip));
static_assert((kGprOffset % 4U) == 0U);
static_assert((kEipOffset % 4U) == 0U);

bool EvenParity(uint8_t value) noexcept {
    value ^= static_cast<uint8_t>(value >> 4U);
    value &= 0x0FU;
    return ((0x6996U >> value) & 1U) == 0U;
}

void SetSzp(CpuState& state, uint32_t result) noexcept {
    state.eflags &= ~(flag::Zero | flag::Sign | flag::Parity);
    if (result == 0U) state.eflags |= flag::Zero;
    if ((result & 0x80000000U) != 0U) state.eflags |= flag::Sign;
    if (EvenParity(static_cast<uint8_t>(result & 0xFFU))) state.eflags |= flag::Parity;
    state.eflags |= flag::Reserved;
}

extern "C" void OGX_UpdateAddSubFlags(CpuState* state, uint32_t lhs,
                                       uint32_t rhs, uint32_t result,
                                       uint32_t operation) noexcept {
    if (state == nullptr) return;
    state->eflags &= ~(flag::Carry | flag::Overflow | flag::AuxiliaryCarry);
    if (operation == 1U) {
        const uint64_t wide = static_cast<uint64_t>(lhs) + static_cast<uint64_t>(rhs);
        if ((wide >> 32U) != 0U) state->eflags |= flag::Carry;
        if (((~(lhs ^ rhs) & (lhs ^ result)) & 0x80000000U) != 0U)
            state->eflags |= flag::Overflow;
    } else {
        if (lhs < rhs) state->eflags |= flag::Carry;
        if ((((lhs ^ rhs) & (lhs ^ result)) & 0x80000000U) != 0U)
            state->eflags |= flag::Overflow;
    }
    if (((lhs ^ rhs ^ result) & 0x10U) != 0U)
        state->eflags |= flag::AuxiliaryCarry;
    SetSzp(*state, result);
}

extern "C" void OGX_UpdateLogicFlags(CpuState* state, uint32_t result) noexcept {
    if (state == nullptr) return;
    state->eflags &= ~(flag::Carry | flag::Overflow);
    SetSzp(*state, result);
}

bool EvaluateCondition(const CpuState& state, uint8_t condition) noexcept {
    const bool cf = state.TestFlag(flag::Carry);
    const bool pf = state.TestFlag(flag::Parity);
    const bool zf = state.TestFlag(flag::Zero);
    const bool sf = state.TestFlag(flag::Sign);
    const bool of = state.TestFlag(flag::Overflow);
    switch (condition & 0x0FU) {
        case 0x0U: return of;
        case 0x1U: return !of;
        case 0x2U: return cf;
        case 0x3U: return !cf;
        case 0x4U: return zf;
        case 0x5U: return !zf;
        case 0x6U: return cf || zf;
        case 0x7U: return !cf && !zf;
        case 0x8U: return sf;
        case 0x9U: return !sf;
        case 0xAU: return pf;
        case 0xBU: return !pf;
        case 0xCU: return sf != of;
        case 0xDU: return sf == of;
        case 0xEU: return zf || (sf != of);
        case 0xFU: return !zf && (sf == of);
        default: return false;
    }
}

extern "C" uint32_t OGX_ResolveJcc(const CpuState* state, uint32_t condition,
                                    uint32_t target, uint32_t fallthrough) noexcept {
    if (state == nullptr) return fallthrough;
    return EvaluateCondition(*state, static_cast<uint8_t>(condition)) ? target : fallthrough;
}

// The decoder verifies the absolute address is inside GuestMemory before these
// helpers are emitted. Memory bounds are fixed for the lifetime of GuestMemory.
extern "C" uint32_t OGX_ReadGuest32(const GuestMemory* memory, uint32_t address) noexcept {
    uint32_t value = 0U;
    if (memory != nullptr) (void)memory->Read32(address, &value);
    return value;
}

extern "C" void OGX_WriteGuest32(GuestMemory* memory, uint32_t address,
                                  uint32_t value) noexcept {
    if (memory != nullptr) (void)memory->Write32(address, value);
}

// Small AArch64 instruction encoder. All emitted instructions are 32-bit words.
class A64Emitter {
public:
    explicit A64Emitter(std::vector<uint32_t>* words) : words_(words) {}

    void Emit(uint32_t instruction) { words_->push_back(instruction); }

    void MovImm32(uint8_t destination, uint32_t value) {
        Emit(0x52800000U | ((value & 0xFFFFU) << 5U) | destination); // MOVZ Wd
        const uint32_t high = (value >> 16U) & 0xFFFFU;
        if (high != 0U) Emit(0x72A00000U | (high << 5U) | destination); // MOVK Wd, LSL #16
    }

    void MovImm64(uint8_t destination, uint64_t value) {
        Emit(0xD2800000U | (static_cast<uint32_t>(value & 0xFFFFU) << 5U)
                | destination); // MOVZ Xd, LSL #0
        for (uint32_t half = 1U; half < 4U; ++half) {
            const uint32_t part = static_cast<uint32_t>((value >> (half * 16U)) & 0xFFFFU);
            if (part == 0U) continue;
            Emit(0xF2800000U | (half << 21U) | (part << 5U) | destination);
        }
    }

    void MovX(uint8_t destination, uint8_t source) {
        Emit(0xAA0003E0U | (static_cast<uint32_t>(source) << 16U)
                | (31U << 5U) | destination); // ORR Xd, XZR, Xm
    }

    void MovW(uint8_t destination, uint8_t source) {
        Emit(0x2A0003E0U | (static_cast<uint32_t>(source) << 16U)
                | (31U << 5U) | destination); // ORR Wd, WZR, Wm
    }

    void LoadW(uint8_t destination, uint8_t base, uint32_t byteOffset) {
        Emit(0xB9400000U | ((byteOffset / 4U) << 10U)
                | (static_cast<uint32_t>(base) << 5U) | destination);
    }

    void StoreW(uint8_t source, uint8_t base, uint32_t byteOffset) {
        Emit(0xB9000000U | ((byteOffset / 4U) << 10U)
                | (static_cast<uint32_t>(base) << 5U) | source);
    }

    void AddW(uint8_t destination, uint8_t lhs, uint8_t rhs) {
        Emit(0x0B000000U | (static_cast<uint32_t>(rhs) << 16U)
                | (static_cast<uint32_t>(lhs) << 5U) | destination);
    }

    void SubW(uint8_t destination, uint8_t lhs, uint8_t rhs) {
        Emit(0x4B000000U | (static_cast<uint32_t>(rhs) << 16U)
                | (static_cast<uint32_t>(lhs) << 5U) | destination);
    }

    void AndW(uint8_t destination, uint8_t lhs, uint8_t rhs) {
        Emit(0x0A000000U | (static_cast<uint32_t>(rhs) << 16U)
                | (static_cast<uint32_t>(lhs) << 5U) | destination);
    }

    void OrrW(uint8_t destination, uint8_t lhs, uint8_t rhs) {
        Emit(0x2A000000U | (static_cast<uint32_t>(rhs) << 16U)
                | (static_cast<uint32_t>(lhs) << 5U) | destination);
    }

    void EorW(uint8_t destination, uint8_t lhs, uint8_t rhs) {
        Emit(0x4A000000U | (static_cast<uint32_t>(rhs) << 16U)
                | (static_cast<uint32_t>(lhs) << 5U) | destination);
    }

    void CallAbsolute(uintptr_t address) {
        MovImm64(16U, static_cast<uint64_t>(address));
        Emit(0xD63F0000U | (16U << 5U)); // BLR X16
    }

private:
    std::vector<uint32_t>* words_;
};

bool ReadByte(const GuestMemory& memory, uint32_t address, uint8_t* value) {
    return memory.Read8(address, value);
}

bool ReadU32(const GuestMemory& memory, uint32_t address, uint32_t* value) {
    return memory.Read32(address, value);
}

uint32_t AddSignedDisplacement(uint32_t base, int32_t displacement) noexcept {
    return base + static_cast<uint32_t>(displacement);
}

bool IsTerminal(const JitOp& operation) noexcept {
    return operation.code == JitOpCode::MovAbsMemReg32
            || operation.code == JitOpCode::JccRel8
            || operation.code == JitOpCode::JccRel32
            || operation.code == JitOpCode::JmpRel8
            || operation.code == JitOpCode::JmpRel32;
}

bool DecodeAluOpcode(uint8_t opcode, JitAluOperation* alu, bool* destinationIsReg) {
    if (alu == nullptr || destinationIsReg == nullptr) return false;
    switch (opcode) {
        case 0x01U: case 0x03U: *alu = JitAluOperation::Add; break;
        case 0x29U: case 0x2BU: *alu = JitAluOperation::Sub; break;
        case 0x21U: case 0x23U: *alu = JitAluOperation::And; break;
        case 0x09U: case 0x0BU: *alu = JitAluOperation::Or; break;
        case 0x31U: case 0x33U: *alu = JitAluOperation::Xor; break;
        case 0x39U: case 0x3BU: *alu = JitAluOperation::Compare; break;
        case 0x85U: *alu = JitAluOperation::Test; break;
        default: return false;
    }
    *destinationIsReg = opcode == 0x03U || opcode == 0x2BU
            || opcode == 0x23U || opcode == 0x0BU
            || opcode == 0x33U || opcode == 0x3BU;
    return true;
}

struct ExecutableBlock {
    using Function = uint32_t (*)(CpuState*, GuestMemory*);

    void* mapping = nullptr;
    size_t mappingBytes = 0U;
    size_t codeBytes = 0U;
    uint32_t instructionCount = 0U;
    uint32_t guestEnd = 0U;
    Function function = nullptr;

    ~ExecutableBlock() {
#if defined(__aarch64__)
        if (mapping != nullptr && mappingBytes != 0U) (void)munmap(mapping, mappingBytes);
#endif
    }
};

#if defined(__aarch64__)
bool MakeExecutable(const std::vector<uint32_t>& words, ExecutableBlock* block) {
    if (block == nullptr || words.empty()) return false;
    const long pageSizeValue = sysconf(_SC_PAGESIZE);
    if (pageSizeValue <= 0) return false;
    const size_t pageSize = static_cast<size_t>(pageSizeValue);
    if (words.size() > std::numeric_limits<size_t>::max() / sizeof(uint32_t)) return false;
    const size_t codeBytes = words.size() * sizeof(uint32_t);
    if (codeBytes > std::numeric_limits<size_t>::max() - (pageSize - 1U)) return false;
    const size_t mappingBytes = ((codeBytes + pageSize - 1U) / pageSize) * pageSize;
    void* mapping = mmap(nullptr, mappingBytes, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED) return false;
    std::memcpy(mapping, words.data(), codeBytes);
    auto* begin = static_cast<char*>(mapping);
    __builtin___clear_cache(begin, begin + codeBytes);
    // W^X: the mapping is never writable and executable at the same time.
    if (mprotect(mapping, mappingBytes, PROT_READ | PROT_EXEC) != 0) {
        (void)munmap(mapping, mappingBytes);
        return false;
    }

    static_assert(sizeof(ExecutableBlock::Function) == sizeof(mapping),
                  "AArch64 POSIX function/data pointers must have matching size");
    ExecutableBlock::Function function = nullptr;
    std::memcpy(&function, &mapping, sizeof(function));
    block->mapping = mapping;
    block->mappingBytes = mappingBytes;
    block->codeBytes = codeBytes;
    block->function = function;
    return true;
}
#endif

void EmitAlu(A64Emitter& emitter, uint8_t destination, uint8_t source,
             JitAluOperation operation, bool immediate, uint32_t immediateValue) {
    const uint32_t destinationOffset = kGprOffset + (static_cast<uint32_t>(destination) * 4U);
    emitter.LoadW(1U, 19U, destinationOffset); // lhs
    if (immediate) emitter.MovImm32(2U, immediateValue);
    else {
        const uint32_t sourceOffset = kGprOffset + (static_cast<uint32_t>(source) * 4U);
        emitter.LoadW(2U, 19U, sourceOffset);
    }

    switch (operation) {
        case JitAluOperation::Add:
            emitter.AddW(3U, 1U, 2U);
            emitter.StoreW(3U, 19U, destinationOffset);
            emitter.MovX(0U, 19U);
            emitter.MovImm32(4U, 1U);
            emitter.CallAbsolute(reinterpret_cast<uintptr_t>(&OGX_UpdateAddSubFlags));
            break;
        case JitAluOperation::Sub:
        case JitAluOperation::Compare:
            emitter.SubW(3U, 1U, 2U);
            if (operation == JitAluOperation::Sub)
                emitter.StoreW(3U, 19U, destinationOffset);
            emitter.MovX(0U, 19U);
            emitter.MovImm32(4U, 2U);
            emitter.CallAbsolute(reinterpret_cast<uintptr_t>(&OGX_UpdateAddSubFlags));
            break;
        case JitAluOperation::And:
        case JitAluOperation::Test:
            emitter.AndW(3U, 1U, 2U);
            if (operation == JitAluOperation::And)
                emitter.StoreW(3U, 19U, destinationOffset);
            emitter.MovX(0U, 19U);
            emitter.MovW(1U, 3U);
            emitter.CallAbsolute(reinterpret_cast<uintptr_t>(&OGX_UpdateLogicFlags));
            break;
        case JitAluOperation::Or:
            emitter.OrrW(3U, 1U, 2U);
            emitter.StoreW(3U, 19U, destinationOffset);
            emitter.MovX(0U, 19U);
            emitter.MovW(1U, 3U);
            emitter.CallAbsolute(reinterpret_cast<uintptr_t>(&OGX_UpdateLogicFlags));
            break;
        case JitAluOperation::Xor:
            emitter.EorW(3U, 1U, 2U);
            emitter.StoreW(3U, 19U, destinationOffset);
            emitter.MovX(0U, 19U);
            emitter.MovW(1U, 3U);
            emitter.CallAbsolute(reinterpret_cast<uintptr_t>(&OGX_UpdateLogicFlags));
            break;
    }
}

}  // namespace

struct Arm64Jit::Impl {
    struct Entry {
        std::unique_ptr<ExecutableBlock> block;
        uint64_t lastUse = 0U;
        uint64_t memoryGeneration = 0U;
    };

    explicit Impl(JitConfig requested) : config(requested) {
        config.maximumBlockInstructions = std::clamp(config.maximumBlockInstructions, 1U, 64U);
        config.maximumCachedBlocks = std::clamp<size_t>(config.maximumCachedBlocks, 1U, 128U);
        config.maximumCacheBytes = std::clamp<size_t>(config.maximumCacheBytes,
                                                       4096U, 2U * 1024U * 1024U);
    }

    void Clear() {
        cache.clear();
        cachedBytes = 0U;
        generationKnown = false;
        runtimeUnavailable = false;
    }

    void EnsureGeneration(const GuestMemory& memory) {
        const uint64_t current = memory.Generation();
        if (!generationKnown || current != memoryGeneration) {
            cache.clear();
            cachedBytes = 0U;
            memoryGeneration = current;
            generationKnown = true;
        }
    }

    void EvictUntilFits(size_t bytes) {
        while (!cache.empty()
                && (cache.size() >= config.maximumCachedBlocks
                    || cachedBytes > config.maximumCacheBytes
                            - std::min(bytes, config.maximumCacheBytes))) {
            auto oldest = cache.begin();
            for (auto iterator = cache.begin(); iterator != cache.end(); ++iterator) {
                if (iterator->second.lastUse < oldest->second.lastUse) oldest = iterator;
            }
            if (oldest->second.block)
                cachedBytes -= std::min(cachedBytes, oldest->second.block->mappingBytes);
            cache.erase(oldest);
        }
    }

    JitConfig config;
    std::unordered_map<uint32_t, Entry> cache;
    size_t cachedBytes = 0U;
    uint64_t memoryGeneration = 0U;
    uint64_t useCounter = 0U;
    bool generationKnown = false;
    bool runtimeUnavailable = false;
};

Arm64Jit::Arm64Jit(JitConfig config) : impl_(std::make_unique<Impl>(config)) {}
Arm64Jit::~Arm64Jit() = default;
Arm64Jit::Arm64Jit(Arm64Jit&&) noexcept = default;
Arm64Jit& Arm64Jit::operator=(Arm64Jit&&) noexcept = default;

bool Arm64Jit::DecodeBlock(const GuestMemory& memory, uint32_t guestStart,
                           uint32_t maximumInstructions, DecodedBlock* output) {
    if (output == nullptr || maximumInstructions == 0U) return false;
    DecodedBlock decoded{};
    decoded.guestStart = guestStart;
    uint32_t cursor = guestStart;

    for (uint32_t index = 0U; index < maximumInstructions; ++index) {
        const uint32_t instructionStart = cursor;
        uint8_t opcode = 0U;
        if (!ReadByte(memory, cursor, &opcode)) break;
        ++cursor;
        JitOp operation{};
        operation.guestAddress = instructionStart;

        if (opcode == 0x90U) {
            operation.code = JitOpCode::Nop;
            operation.length = 1U;
        } else if (opcode >= 0xB8U && opcode <= 0xBFU) {
            uint32_t immediate = 0U;
            if (!ReadU32(memory, cursor, &immediate)) { cursor = instructionStart; break; }
            cursor += 4U;
            operation.code = JitOpCode::MovRegImm32;
            operation.reg = static_cast<uint8_t>(opcode - 0xB8U);
            operation.immediate = immediate;
            operation.length = 5U;
        } else if (opcode == 0x05U || opcode == 0x2DU) {
            uint32_t immediate = 0U;
            if (!ReadU32(memory, cursor, &immediate)) { cursor = instructionStart; break; }
            cursor += 4U;
            operation.code = JitOpCode::AluRegImm32;
            operation.reg = 0U; // EAX accumulator form
            operation.alu = opcode == 0x05U ? JitAluOperation::Add : JitAluOperation::Sub;
            operation.immediate = immediate;
            operation.length = 5U;
        } else if (opcode == 0xA1U || opcode == 0xA3U) {
            uint32_t address = 0U;
            if (!ReadU32(memory, cursor, &address) || !memory.Contains(address, 4U)) {
                cursor = instructionStart;
                break;
            }
            cursor += 4U;
            operation.immediate = address;
            operation.reg = 0U; // EAX for moffs32 A1/A3
            operation.code = opcode == 0xA1U
                    ? JitOpCode::MovRegAbsMem32 : JitOpCode::MovAbsMemReg32;
            operation.length = 5U;
        } else if (opcode == 0x8BU || opcode == 0x89U) {
            uint8_t modRm = 0U;
            if (!ReadByte(memory, cursor, &modRm)) { cursor = instructionStart; break; }
            ++cursor;
            const uint8_t mod = static_cast<uint8_t>(modRm >> 6U);
            const uint8_t reg = static_cast<uint8_t>((modRm >> 3U) & 7U);
            const uint8_t rm = static_cast<uint8_t>(modRm & 7U);
            if (mod == 3U) {
                operation.code = JitOpCode::MovRegReg32;
                operation.reg = opcode == 0x8BU ? reg : rm;
                operation.sourceReg = opcode == 0x8BU ? rm : reg;
                operation.length = 2U;
            } else if (mod == 0U && rm == 5U) {
                uint32_t address = 0U;
                if (!ReadU32(memory, cursor, &address) || !memory.Contains(address, 4U)) {
                    cursor = instructionStart;
                    break;
                }
                cursor += 4U;
                operation.immediate = address;
                operation.reg = reg;
                operation.code = opcode == 0x8BU
                        ? JitOpCode::MovRegAbsMem32 : JitOpCode::MovAbsMemReg32;
                operation.length = 6U;
            } else {
                cursor = instructionStart;
                break;
            }
        } else if (opcode == 0x81U || opcode == 0x83U) {
            uint8_t modRm = 0U;
            if (!ReadByte(memory, cursor, &modRm) || (modRm & 0xC0U) != 0xC0U) {
                cursor = instructionStart;
                break;
            }
            const uint8_t group = static_cast<uint8_t>((modRm >> 3U) & 7U);
            const uint8_t destination = static_cast<uint8_t>(modRm & 7U);
            switch (group) {
                case 0U: operation.alu = JitAluOperation::Add; break;
                case 1U: operation.alu = JitAluOperation::Or; break;
                case 4U: operation.alu = JitAluOperation::And; break;
                case 5U: operation.alu = JitAluOperation::Sub; break;
                case 6U: operation.alu = JitAluOperation::Xor; break;
                case 7U: operation.alu = JitAluOperation::Compare; break;
                default: cursor = instructionStart; goto decode_done;
            }
            ++cursor;
            if (opcode == 0x81U) {
                if (!ReadU32(memory, cursor, &operation.immediate)) {
                    cursor = instructionStart;
                    break;
                }
                cursor += 4U;
                operation.length = 6U;
            } else {
                uint8_t raw = 0U;
                if (!ReadByte(memory, cursor, &raw)) { cursor = instructionStart; break; }
                ++cursor;
                operation.immediate = static_cast<uint32_t>(static_cast<int32_t>(
                        static_cast<int8_t>(raw)));
                operation.length = 3U;
            }
            operation.code = JitOpCode::AluRegImm32;
            operation.reg = destination;
        } else if (opcode == 0x01U || opcode == 0x03U || opcode == 0x09U
                || opcode == 0x0BU || opcode == 0x21U || opcode == 0x23U
                || opcode == 0x29U || opcode == 0x2BU || opcode == 0x31U
                || opcode == 0x33U || opcode == 0x39U || opcode == 0x3BU
                || opcode == 0x85U) {
            uint8_t modRm = 0U;
            if (!ReadByte(memory, cursor, &modRm) || (modRm & 0xC0U) != 0xC0U) {
                cursor = instructionStart;
                break;
            }
            ++cursor;
            bool destinationIsReg = false;
            if (!DecodeAluOpcode(opcode, &operation.alu, &destinationIsReg)) {
                cursor = instructionStart;
                break;
            }
            const uint8_t reg = static_cast<uint8_t>((modRm >> 3U) & 7U);
            const uint8_t rm = static_cast<uint8_t>(modRm & 7U);
            operation.code = JitOpCode::AluRegReg32;
            operation.reg = destinationIsReg ? reg : rm;
            operation.sourceReg = destinationIsReg ? rm : reg;
            if (operation.alu == JitAluOperation::Test) {
                operation.reg = rm;
                operation.sourceReg = reg;
            }
            operation.length = 2U;
        } else if (opcode >= 0x70U && opcode <= 0x7FU) {
            uint8_t raw = 0U;
            if (!ReadByte(memory, cursor, &raw)) { cursor = instructionStart; break; }
            ++cursor;
            operation.code = JitOpCode::JccRel8;
            operation.condition = static_cast<uint8_t>(opcode & 0x0FU);
            operation.immediate = AddSignedDisplacement(cursor, static_cast<int8_t>(raw));
            operation.length = 2U;
        } else if (opcode == 0xEBU) {
            uint8_t raw = 0U;
            if (!ReadByte(memory, cursor, &raw)) { cursor = instructionStart; break; }
            ++cursor;
            operation.code = JitOpCode::JmpRel8;
            operation.immediate = AddSignedDisplacement(cursor, static_cast<int8_t>(raw));
            operation.length = 2U;
        } else if (opcode == 0xE9U) {
            uint32_t raw = 0U;
            if (!ReadU32(memory, cursor, &raw)) { cursor = instructionStart; break; }
            cursor += 4U;
            operation.code = JitOpCode::JmpRel32;
            operation.immediate = AddSignedDisplacement(cursor, static_cast<int32_t>(raw));
            operation.length = 5U;
        } else if (opcode == 0x0FU) {
            uint8_t second = 0U;
            uint32_t raw = 0U;
            if (!ReadByte(memory, cursor, &second) || second < 0x80U || second > 0x8FU) {
                cursor = instructionStart;
                break;
            }
            ++cursor;
            if (!ReadU32(memory, cursor, &raw)) { cursor = instructionStart; break; }
            cursor += 4U;
            operation.code = JitOpCode::JccRel32;
            operation.condition = static_cast<uint8_t>(second & 0x0FU);
            operation.immediate = AddSignedDisplacement(cursor, static_cast<int32_t>(raw));
            operation.length = 6U;
        } else {
            cursor = instructionStart;
            break;
        }

        decoded.operations.push_back(operation);
        if (IsTerminal(operation)) break;
    }

decode_done:
    if (decoded.operations.empty()) return false;
    decoded.guestEnd = cursor;
    *output = std::move(decoded);
    return true;
}

bool Arm64Jit::EmitAArch64(const DecodedBlock& block,
                          std::vector<uint32_t>* outputWords) {
    if (outputWords == nullptr || block.operations.empty() || block.operations.size() > 64U)
        return false;
    outputWords->clear();
    A64Emitter emitter(outputWords);

    // Standard AArch64 frame; X19 retains CpuState*, X20 retains GuestMemory*.
    emitter.Emit(0xA9BF7BFDU); // STP X29, X30, [SP, #-16]!
    emitter.Emit(0x910003FDU); // MOV X29, SP
    emitter.Emit(0xA9BF53F3U); // STP X19, X20, [SP, #-16]!
    emitter.MovX(19U, 0U);
    emitter.MovX(20U, 1U);

    for (const JitOp& operation : block.operations) {
        switch (operation.code) {
            case JitOpCode::Nop:
                emitter.Emit(0xD503201FU); // NOP
                break;
            case JitOpCode::MovRegImm32:
                if (operation.reg > 7U) return false;
                emitter.MovImm32(1U, operation.immediate);
                emitter.StoreW(1U, 19U, kGprOffset + (static_cast<uint32_t>(operation.reg) * 4U));
                break;
            case JitOpCode::MovRegReg32:
                if (operation.reg > 7U || operation.sourceReg > 7U) return false;
                emitter.LoadW(1U, 19U, kGprOffset + (static_cast<uint32_t>(operation.sourceReg) * 4U));
                emitter.StoreW(1U, 19U, kGprOffset + (static_cast<uint32_t>(operation.reg) * 4U));
                break;
            case JitOpCode::MovRegAbsMem32:
                if (operation.reg > 7U) return false;
                emitter.MovX(0U, 20U);
                emitter.MovImm32(1U, operation.immediate);
                emitter.CallAbsolute(reinterpret_cast<uintptr_t>(&OGX_ReadGuest32));
                emitter.StoreW(0U, 19U, kGprOffset + (static_cast<uint32_t>(operation.reg) * 4U));
                break;
            case JitOpCode::MovAbsMemReg32:
                if (operation.reg > 7U) return false;
                emitter.MovX(0U, 20U);
                emitter.MovImm32(1U, operation.immediate);
                emitter.LoadW(2U, 19U, kGprOffset + (static_cast<uint32_t>(operation.reg) * 4U));
                emitter.CallAbsolute(reinterpret_cast<uintptr_t>(&OGX_WriteGuest32));
                emitter.MovImm32(1U, block.guestEnd);
                emitter.StoreW(1U, 19U, kEipOffset);
                break;
            case JitOpCode::AluRegReg32:
                if (operation.reg > 7U || operation.sourceReg > 7U) return false;
                EmitAlu(emitter, operation.reg, operation.sourceReg,
                        operation.alu, false, 0U);
                break;
            case JitOpCode::AluRegImm32:
                if (operation.reg > 7U) return false;
                EmitAlu(emitter, operation.reg, 0U, operation.alu,
                        true, operation.immediate);
                break;
            case JitOpCode::JccRel8:
            case JitOpCode::JccRel32:
                emitter.MovX(0U, 19U);
                emitter.MovImm32(1U, operation.condition);
                emitter.MovImm32(2U, operation.immediate);
                emitter.MovImm32(3U, block.guestEnd);
                emitter.CallAbsolute(reinterpret_cast<uintptr_t>(&OGX_ResolveJcc));
                emitter.StoreW(0U, 19U, kEipOffset);
                break;
            case JitOpCode::JmpRel8:
            case JitOpCode::JmpRel32:
                emitter.MovImm32(1U, operation.immediate);
                emitter.StoreW(1U, 19U, kEipOffset);
                break;
            default:
                return false;
        }
    }

    if (!IsTerminal(block.operations.back())) {
        emitter.MovImm32(1U, block.guestEnd);
        emitter.StoreW(1U, 19U, kEipOffset);
    }
    emitter.MovImm32(0U, static_cast<uint32_t>(block.operations.size()));
    emitter.Emit(0xA8C153F3U); // LDP X19, X20, [SP], #16
    emitter.Emit(0xA8C17BFDU); // LDP X29, X30, [SP], #16
    emitter.Emit(0xD65F03C0U); // RET
    return !outputWords->empty();
}

bool Arm64Jit::RuntimeArchitectureSupported() noexcept {
#if defined(__aarch64__)
    return true;
#else
    return false;
#endif
}

JitResult Arm64Jit::TryExecute(CpuState& state, GuestMemory& memory,
                               uint32_t instructionBudget) {
    if (!impl_ || !impl_->config.enabled || instructionBudget == 0U || state.halted)
        return {JitStatus::Unavailable, 0U};
#if !defined(__aarch64__)
    (void)state;
    (void)memory;
    return {JitStatus::Unavailable, 0U};
#else
    if (impl_->runtimeUnavailable) return {JitStatus::Unavailable, 0U};
    impl_->EnsureGeneration(memory);

    const uint32_t maximumInstructions = std::min(impl_->config.maximumBlockInstructions,
                                                   instructionBudget);
    auto found = impl_->cache.find(state.eip);
    if (found == impl_->cache.end() || !found->second.block
            || found->second.memoryGeneration != memory.Generation()
            || found->second.block->instructionCount > instructionBudget) {
        if (found != impl_->cache.end()) {
            if (found->second.block)
                impl_->cachedBytes -= std::min(impl_->cachedBytes, found->second.block->mappingBytes);
            impl_->cache.erase(found);
            found = impl_->cache.end();
        }
        DecodedBlock decoded{};
        if (!DecodeBlock(memory, state.eip, maximumInstructions, &decoded))
            return {JitStatus::NoBlock, 0U};
        std::vector<uint32_t> words;
        if (!EmitAArch64(decoded, &words)) return {JitStatus::CompileFailed, 0U};
        auto block = std::make_unique<ExecutableBlock>();
        if (!MakeExecutable(words, block.get())) {
            impl_->runtimeUnavailable = true;
            return {JitStatus::Unavailable, 0U};
        }
        block->instructionCount = static_cast<uint32_t>(decoded.operations.size());
        block->guestEnd = decoded.guestEnd;
        if (block->mappingBytes > impl_->config.maximumCacheBytes)
            return {JitStatus::Unavailable, 0U};
        impl_->EvictUntilFits(block->mappingBytes);
        Impl::Entry entry{};
        entry.block = std::move(block);
        entry.lastUse = ++impl_->useCounter;
        entry.memoryGeneration = memory.Generation();
        impl_->cachedBytes += entry.block->mappingBytes;
        found = impl_->cache.insert_or_assign(state.eip, std::move(entry)).first;
    }

    found->second.lastUse = ++impl_->useCounter;
    const uint32_t executed = found->second.block->function(&state, &memory);
    if (executed == 0U || executed > instructionBudget)
        return {JitStatus::CompileFailed, 0U};
    return {JitStatus::Executed, executed};
#endif
}

void Arm64Jit::Clear() {
    if (impl_) impl_->Clear();
}

CpuExecutionEngine::CpuExecutionEngine(JitConfig config) : jit_(config) {}

RunResult CpuExecutionEngine::Run(CpuState& state, GuestMemory& memory,
                                  uint32_t instructionBudget) {
    RunResult result{};
    result.finalEip = state.eip;
    if (instructionBudget == 0U) {
        result.budgetExhausted = true;
        return result;
    }

    while (result.instructionsExecuted < instructionBudget) {
        const uint32_t remaining = instructionBudget - result.instructionsExecuted;
        const JitResult translated = jit_.TryExecute(state, memory, remaining);
        if (translated.status == JitStatus::Executed && translated.instructionsExecuted > 0U) {
            result.instructionsExecuted += translated.instructionsExecuted;
            result.jitInstructionsExecuted += translated.instructionsExecuted;
            result.finalEip = state.eip;
            continue;
        }

        const StepResult step = interpreter_.Step(state, memory);
        result.status = step.status;
        result.finalEip = state.eip;
        if (step.status == StepStatus::Executed) {
            ++result.instructionsExecuted;
            ++result.interpreterInstructionsExecuted;
            continue;
        }
        if (step.status == StepStatus::Halted) {
            ++result.instructionsExecuted;
            ++result.interpreterInstructionsExecuted;
            result.status = StepStatus::Halted;
            break;
        }
        break;
    }

    if (result.instructionsExecuted >= instructionBudget
            && result.status == StepStatus::Executed) result.budgetExhausted = true;
    result.finalEip = state.eip;
    return result;
}

void CpuExecutionEngine::ClearJitCache() { jit_.Clear(); }

}  // namespace ogx::cpu::x86
