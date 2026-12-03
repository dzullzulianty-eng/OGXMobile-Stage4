#include "emulator/cpu/x86/FxState.h"
#include "emulator/cpu/x86/X86Interpreter.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <initializer_list>

using namespace ogx::cpu::x86;

namespace {

int Fail(int code, const char* message) {
    std::cerr << "Stage 3N failure " << code << ": " << message << '\n';
    return code;
}

bool WriteCode(GuestMemory& memory, uint32_t address,
               std::initializer_list<uint8_t> bytes) {
    return memory.WriteBytes(address, bytes.begin(), bytes.size());
}

void MakeNormal80(std::array<uint8_t, 10>* image, uint8_t low) {
    image->fill(0U);
    (*image)[0] = low;
    (*image)[7] = 0x80U;
    (*image)[8] = 0xFFU;
    (*image)[9] = 0x3FU; // +1.x normal extended value
}

uint32_t Read32(const GuestMemory& memory, uint32_t address) {
    uint32_t value = 0U;
    (void) memory.Read32(address, &value);
    return value;
}

}  // namespace

int main() {
    unsigned check = 1U;
    GuestMemory memory(0x1000U, 0x3000U);
    X86Interpreter interpreter;
    CpuState state;
    state.Reset(0x1000U, 0x3FF0U);

    // FXSAVE is not gated by CR4.OSFXSR. The emulator selects a deterministic
    // implementation that saves the XMM/MXCSR slots even when OSFXSR is clear.
    if (!WriteCode(memory, 0x1000U, {0x0FU, 0xAEU, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U}))
        return Fail(check++, "install FXSAVE instruction");
    auto result = interpreter.Step(state, memory);
    if (result.status != StepStatus::Executed || state.eip != 0x1007U)
        return Fail(check++, "FXSAVE executes with CR4.OSFXSR=0 in the selected CPU profile");

    // CPL0 may enable only the modeled Pentium III CR4 SIMD bits.
    state.Reg(Gpr::Eax) = kCr4Osfxsr | kCr4Osxmmexcpt;
    if (!WriteCode(memory, 0x1010U, {0x0FU, 0x22U, 0xE0U}))
        return Fail(check++, "install MOV CR4,EAX");
    state.eip = 0x1010U;
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::Executed
            || state.cr4 != (kCr4Osfxsr | kCr4Osxmmexcpt))
        return Fail(check++, "MOV CR4,EAX enables OSFXSR and OSXMMEXCPT");
    if (!WriteCode(memory, 0x1020U, {0x0FU, 0x20U, 0xE0U}))
        return Fail(check++, "install MOV EAX,CR4");
    state.Reg(Gpr::Eax) = 0U;
    state.eip = 0x1020U;
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::Executed
            || state.Reg(Gpr::Eax) != (kCr4Osfxsr | kCr4Osxmmexcpt))
        return Fail(check++, "MOV EAX,CR4 reads modeled control register");

    // Check privilege and reserved-bit behavior.
    state.currentPrivilegeLevel = 3U;
    state.Reg(Gpr::Eax) = 0U;
    state.eip = 0x1010U;
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::GeneralProtectionFault || state.cr4 != 0x600U)
        return Fail(check++, "MOV CR4 at CPL3 raises #GP without modifying CR4");
    state.currentPrivilegeLevel = 0U;
    state.Reg(Gpr::Eax) = 1U;
    state.eip = 0x1010U;
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::GeneralProtectionFault || state.cr4 != 0x600U)
        return Fail(check++, "unmodeled CR4 bits raise #GP transactionally");
    state.Reg(Gpr::Eax) = 0x400U;
    state.eip = 0x1010U;
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::Executed || state.cr4 != kCr4Osxmmexcpt)
        return Fail(check++, "OSXMMEXCPT is independently writable without OSFXSR");
    if (!WriteCode(memory, 0x1030U, {0x0FU, 0xAEU, 0x15U, 0x00U, 0x21U, 0x00U, 0x00U}))
        return Fail(check++, "install LDMXCSR without OSFXSR");
    state.eip = 0x1030U;
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::InvalidOpcode || state.eip != 0x1030U)
        return Fail(check++, "LDMXCSR still requires CR4.OSFXSR=1");
    state.Reg(Gpr::Eax) = kCr4Osfxsr | kCr4Osxmmexcpt;
    state.eip = 0x1040U;
    if (!WriteCode(memory, 0x1040U, {0x0FU, 0x22U, 0xE0U}))
        return Fail(check++, "install CR4 re-enable instruction");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::Executed || state.cr4 != 0x600U)
        return Fail(check++, "CR4 OSFXSR can be re-enabled independently");

    // Seed the architectural state with distinct physical x87 payloads. TOP=3
    // means the serialized ST0 slot must begin with physical register R3.
    state.x87.Reset();
    state.x87.top = 3U;
    state.x87.controlWord = 0x027EU;
    state.x87.statusWord = static_cast<uint16_t>(0x00A5U | (3U << 11U));
    state.x87.lastInstructionPointer = 0x12345678U;
    state.x87.lastInstructionSelector = 0x001BU;
    state.x87.lastOpcode = 0x0123U;
    state.x87.lastDataPointer = 0x87654321U;
    state.x87.lastDataSelector = 0x0023U;
    for (unsigned physical = 0U; physical < 8U; ++physical) {
        MakeNormal80(&state.x87.binary80Registers[physical], static_cast<uint8_t>(physical + 1U));
        state.x87.tags[physical] = X87Tag::Valid;
    }
    state.x87.binary80Registers[1].fill(0U);
    state.x87.tags[1] = X87Tag::Zero;
    state.x87.binary80Registers[2].fill(0U);
    state.x87.binary80Registers[2][7] = 0x80U;
    state.x87.binary80Registers[2][8] = 0xFFU;
    state.x87.binary80Registers[2][9] = 0x7FU; // +infinity
    state.x87.tags[2] = X87Tag::Special;
    state.x87.tags[3] = X87Tag::Empty;
    state.x87.tagWord = 0U;
    for (unsigned physical = 0U; physical < 8U; ++physical)
        state.x87.tagWord |= static_cast<uint16_t>(static_cast<uint16_t>(state.x87.tags[physical]) << (physical * 2U));
    state.mxcsr = 0x00003F81U;
    for (unsigned reg = 0U; reg < 8U; ++reg)
        for (unsigned byte = 0U; byte < 16U; ++byte)
            state.xmm[reg][byte] = static_cast<uint8_t>(reg * 17U + byte);

    // Fill the whole 512-byte region; the processor must leave 464..511 intact.
    // With OSFXSR clear, this implementation still saves/restores XMM/MXCSR
    // consistently; Intel documents that this portion is implementation-dependent.
    state.cr4 = kCr4Osxmmexcpt;
    std::array<uint8_t, 512> initialArea{};
    initialArea.fill(0xA5U);
    if (!memory.WriteBytes(0x2000U, initialArea.data(), initialArea.size()))
        return Fail(check++, "initialize aligned FXSAVE image");
    if (!WriteCode(memory, 0x1100U, {0x0FU, 0xAEU, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U}))
        return Fail(check++, "install aligned FXSAVE");
    state.eip = 0x1100U;
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::Executed || state.eip != 0x1107U)
        return Fail(check++, "aligned FXSAVE writes state image");
    for (unsigned offset = 464U; offset < 512U; ++offset) {
        uint8_t byte = 0U;
        if (!memory.Read8(0x2000U + offset, &byte) || byte != 0xA5U)
            return Fail(check++, "FXSAVE preserves software-reserved bytes 464..511");
    }
    if (Read32(memory, 0x2018U) != state.mxcsr
            || Read32(memory, 0x201CU) != kMxcsrStage3NSupportedMask)
        return Fail(check++, "FXSAVE writes MXCSR and deterministic MXCSR_MASK");
    uint8_t ftw = 0U;
    if (!memory.Read8(0x2004U, &ftw) || ftw != 0xF7U)
        return Fail(check++, "FXSAVE abridged FTW uses physical-register order");
    std::array<uint8_t, 10> st0{};
    if (!memory.ReadBytes(0x2020U, st0.data(), st0.size())
            || st0 != state.x87.binary80Registers[3])
        return Fail(check++, "FXSAVE ST0 data slot uses logical TOP-relative ordering");

    // Corrupt all architectural state, then FXRSTOR must reconstruct it.
    state.x87.Reset();
    for (auto& reg : state.xmm) reg.fill(0U);
    state.mxcsr = 0x00001F80U;
    if (!WriteCode(memory, 0x1120U, {0x0FU, 0xAEU, 0x0DU, 0x00U, 0x20U, 0x00U, 0x00U}))
        return Fail(check++, "install FXRSTOR");
    state.eip = 0x1120U;
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::Executed || state.eip != 0x1127U
            || state.mxcsr != 0x00003F81U || state.x87.top != 3U
            || state.x87.controlWord != 0x027EU
            || state.x87.statusWord != static_cast<uint16_t>(0x00A5U | (3U << 11U)))
        return Fail(check++, "FXRSTOR restores x87 control/status/TOP and MXCSR");
    if (!state.x87.pendingUnmaskedException)
        return Fail(check++, "FXRSTOR reconstructs the x87 pending-exception summary from ES and control/status state");
    if (state.x87.lastInstructionPointer != 0x12345678U
            || state.x87.lastInstructionSelector != 0x001BU
            || state.x87.lastOpcode != 0x0123U
            || state.x87.lastDataPointer != 0x87654321U
            || state.x87.lastDataSelector != 0x0023U)
        return Fail(check++, "FXRSTOR restores x87 instruction/data pointers");
    for (unsigned physical = 0U; physical < 8U; ++physical) {
        const X87Tag expectedTag = physical == 1U ? X87Tag::Zero
                : physical == 2U ? X87Tag::Special
                : physical == 3U ? X87Tag::Empty : X87Tag::Valid;
        if (state.x87.tags[physical] != expectedTag)
            return Fail(check++, "FXRSTOR reconstructs full tag classifications from abridged FTW and values");
    }
    std::array<uint8_t, 464> savedImage{};
    if (!memory.ReadBytes(0x2000U, savedImage.data(), savedImage.size()))
        return Fail(check++, "read saved image for payload comparison");
    for (unsigned logical = 0U; logical < 8U; ++logical) {
        const unsigned physical = (3U + logical) & 7U;
        if (std::memcmp(state.x87.binary80Registers[physical].data(),
                        savedImage.data() + 32U + logical * 16U, 10U) != 0)
            return Fail(check++, "FXRSTOR round-trips all physical x87 register payloads with nonzero TOP");
    }
    for (unsigned reg = 0U; reg < 8U; ++reg) {
        for (unsigned byte = 0U; byte < 16U; ++byte) {
            if (state.xmm[reg][byte] != static_cast<uint8_t>(reg * 17U + byte))
                return Fail(check++, "FXRSTOR restores all 8 XMM registers");
        }
    }
    if (state.x87.tagWord != 0xE4U)
        return Fail(check++, "FXRSTOR rebuilds the full x87 tag word");

    // A pending CPU event is external to the FXSAVE image and must survive a
    // direct state restore instead of being silently discarded.
    FxSaveArea savedStateImage{};
    if (!memory.ReadBytes(0x2000U, savedStateImage.data(), savedStateImage.size()))
        return Fail(check++, "read complete image for pending-event preservation test");
    state.pendingException = true;
    state.pendingExceptionVector = kDeviceNotAvailableExceptionVector;
    state.pendingExceptionEip = 0xABCDEF00U;
    if (RestoreFxState(state, savedStateImage) != FxRestoreStatus::Restored
            || !state.pendingException
            || state.pendingExceptionVector != kDeviceNotAvailableExceptionVector
            || state.pendingExceptionEip != 0xABCDEF00U)
        return Fail(check++, "FXRSTOR preserves the external pending CPU event queue");
    state.pendingException = false;
    state.pendingExceptionVector = 0U;
    state.pendingExceptionEip = 0U;

    // A misaligned FXSAVE area raises #GP, not a generic memory fault.
    if (!WriteCode(memory, 0x1140U, {0x0FU, 0xAEU, 0x05U, 0x04U, 0x20U, 0x00U, 0x00U}))
        return Fail(check++, "install misaligned FXSAVE");
    state.eip = 0x1140U;
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::GeneralProtectionFault || state.eip != 0x1140U)
        return Fail(check++, "misaligned FXSAVE raises precise #GP");

    // An invalid MXCSR image causes #GP and leaves x87/XMM/MXCSR untouched.
    if (!memory.Write32(0x2018U, 0xFFFFFFFFU))
        return Fail(check++, "corrupt saved MXCSR");
    state.xmm[0].fill(0x5AU);
    state.mxcsr = 0x00001F80U;
    const auto oldXmm = state.xmm[0];
    if (!WriteCode(memory, 0x1160U, {0x0FU, 0xAEU, 0x0DU, 0x00U, 0x20U, 0x00U, 0x00U}))
        return Fail(check++, "install invalid-MXCSR FXRSTOR");
    state.eip = 0x1160U;
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::GeneralProtectionFault || state.eip != 0x1160U
            || state.xmm[0] != oldXmm || state.mxcsr != 0x00001F80U)
        return Fail(check++, "invalid MXCSR FXRSTOR is transactional");

    // Unmasked SSE exceptions queue a precise vector 19 event when OSXMMEXCPT
    // is enabled; no destination or EIP update is committed.
    state.Reset(0x1200U, 0x3FF0U);
    state.cr4 = kCr4Osfxsr | kCr4Osxmmexcpt;
    state.mxcsr = 0x00001D80U; // unmask divide-by-zero
    state.xmm[0] = {0x00U,0x00U,0x80U,0x3FU, 0U,0U,0U,0U, 0U,0U,0U,0U, 0U,0U,0U,0U};
    state.xmm[1].fill(0U);
    if (!WriteCode(memory, 0x1200U, {0xF3U, 0x0FU, 0x5EU, 0xC1U}))
        return Fail(check++, "install unmasked DIVSS");
    const auto previousDestination = state.xmm[0];
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::SimdExceptionPending || !state.pendingException
            || state.pendingExceptionVector != kSimdFloatingPointExceptionVector
            || state.pendingExceptionEip != 0x1200U || state.eip != 0x1200U
            || state.xmm[0] != previousDestination || (state.mxcsr & (1U << 2U)) == 0U)
        return Fail(check++, "unmasked SSE exception queues precise #XM vector 19");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::SimdExceptionPending)
        return Fail(check++, "pending guest exception blocks subsequent instruction execution");

    // Without OSXMMEXCPT, an unmasked SIMD FP exception is reported as #UD
    // rather than falsely queuing #XM.
    state.Reset(0x1240U, 0x3FF0U);
    state.cr4 = kCr4Osfxsr;
    state.mxcsr = 0x00001D80U;
    state.xmm[0] = {0x00U,0x00U,0x80U,0x3FU, 0U,0U,0U,0U, 0U,0U,0U,0U, 0U,0U,0U,0U};
    state.xmm[1].fill(0U);
    if (!WriteCode(memory, 0x1240U, {0xF3U, 0x0FU, 0x5EU, 0xC1U}))
        return Fail(check++, "install unmasked DIVSS without OSXMMEXCPT");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::InvalidOpcode || state.pendingException
            || state.eip != 0x1240U)
        return Fail(check++, "OSXMMEXCPT=0 reports #UD for unmasked SIMD FP exception");

    // CR0.EM/TS handling for save/restore and SSE is modeled independently of
    // the not-yet-complete MOV CR0 and general exception-delivery machinery.
    state.Reset(0x1260U, 0x3FF0U);
    state.cr0Ts = true;
    if (!WriteCode(memory, 0x1260U, {0x0FU, 0xAEU, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U}))
        return Fail(check++, "install FXSAVE with CR0.TS set");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::DeviceNotAvailable || !state.pendingException
            || state.pendingExceptionVector != kDeviceNotAvailableExceptionVector
            || state.eip != 0x1260U)
        return Fail(check++, "FXSAVE with CR0.TS=1 queues precise #NM vector 7");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::DeviceNotAvailable)
        return Fail(check++, "pending #NM blocks further instruction execution");

    state.Reset(0x1280U, 0x3FF0U);
    state.cr0Em = true;
    if (!WriteCode(memory, 0x1280U, {0x0FU, 0xAEU, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U}))
        return Fail(check++, "install FXSAVE with CR0.EM set");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::DeviceNotAvailable || !state.pendingException
            || state.pendingExceptionVector != kDeviceNotAvailableExceptionVector)
        return Fail(check++, "FXSAVE with CR0.EM=1 queues #NM vector 7");

    state.Reset(0x12A0U, 0x3FF0U);
    state.cr0Em = true;
    state.cr4 = kCr4Osfxsr | kCr4Osxmmexcpt;
    if (!WriteCode(memory, 0x12A0U, {0x0FU, 0x10U, 0xC0U}))
        return Fail(check++, "install MOVUPS with CR0.EM set");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::InvalidOpcode || state.pendingException
            || state.eip != 0x12A0U)
        return Fail(check++, "SSE with CR0.EM=1 raises #UD");

    state.Reset(0x12C0U, 0x3FF0U);
    state.cr0Ts = true;
    state.cr4 = kCr4Osfxsr | kCr4Osxmmexcpt;
    if (!WriteCode(memory, 0x12C0U, {0x0FU, 0x10U, 0xC0U}))
        return Fail(check++, "install MOVUPS with CR0.TS set");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::DeviceNotAvailable || !state.pendingException
            || state.pendingExceptionVector != kDeviceNotAvailableExceptionVector)
        return Fail(check++, "SSE with CR0.TS=1 queues #NM vector 7");

    // x87 instructions use #NM for either CR0.EM or CR0.TS. This differs from
    // ordinary SSE and MMX, where EM=1 produces #UD.
    state.Reset(0x12E0U, 0x3FF0U);
    state.cr0Em = true;
    if (!WriteCode(memory, 0x12E0U, {0xD9U, 0xE8U}))
        return Fail(check++, "install FLD1 with CR0.EM set");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::DeviceNotAvailable || !state.pendingException
            || state.pendingExceptionVector != kDeviceNotAvailableExceptionVector)
        return Fail(check++, "x87 floating-point instruction with CR0.EM=1 queues #NM");

    state.Reset(0x1300U, 0x3FF0U);
    state.cr0Ts = true;
    if (!WriteCode(memory, 0x1300U, {0xD9U, 0xE8U}))
        return Fail(check++, "install FLD1 with CR0.TS set");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::DeviceNotAvailable || !state.pendingException)
        return Fail(check++, "x87 floating-point instruction with CR0.TS=1 queues #NM");

    // MMX cannot use CR0.EM software emulation; it raises #UD. TS with EM
    // clear raises #NM before MMX state is modified.
    state.Reset(0x1320U, 0x3FF0U);
    state.cr0Em = true;
    if (!WriteCode(memory, 0x1320U, {0x0FU, 0xEFU, 0xC0U}))
        return Fail(check++, "install PXOR with CR0.EM set");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::InvalidOpcode || state.pendingException
            || state.eip != 0x1320U)
        return Fail(check++, "MMX instruction with CR0.EM=1 raises #UD");

    state.Reset(0x1340U, 0x3FF0U);
    state.cr0Ts = true;
    if (!WriteCode(memory, 0x1340U, {0x0FU, 0xEFU, 0xC0U}))
        return Fail(check++, "install PXOR with CR0.TS set");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::DeviceNotAvailable || !state.pendingException
            || state.pendingExceptionVector != kDeviceNotAvailableExceptionVector)
        return Fail(check++, "MMX instruction with CR0.TS=1 queues #NM");

    // FWAIT only observes TS when MP=1 and EM=0. It executes when MP=0 or EM=1.
    state.Reset(0x1360U, 0x3FF0U);
    state.cr0Ts = true;
    state.cr0Mp = true;
    if (!WriteCode(memory, 0x1360U, {0x9BU}))
        return Fail(check++, "install FWAIT with CR0.MP/TS set");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::DeviceNotAvailable || !state.pendingException)
        return Fail(check++, "FWAIT with MP=1, TS=1, EM=0 queues #NM");

    state.Reset(0x1380U, 0x3FF0U);
    state.cr0Ts = true;
    state.cr0Mp = false;
    if (!WriteCode(memory, 0x1380U, {0x9BU}))
        return Fail(check++, "install FWAIT with CR0.MP clear");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::Executed || state.pendingException || state.eip != 0x1381U)
        return Fail(check++, "FWAIT with MP=0 ignores TS");

    state.Reset(0x13A0U, 0x3FF0U);
    state.cr0Em = true;
    state.cr0Ts = true;
    state.cr0Mp = true;
    if (!WriteCode(memory, 0x13A0U, {0x9BU}))
        return Fail(check++, "install FWAIT with CR0.EM set");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::Executed || state.pendingException || state.eip != 0x13A1U)
        return Fail(check++, "FWAIT with EM=1 ignores TS/MP #NM rule");

    state.Reset(0x13C0U, 0x3FF0U);
    state.cr0Ts = true;
    if (!WriteCode(memory, 0x13C0U, {0x0FU, 0xAEU, 0x0DU, 0x00U, 0x20U, 0x00U, 0x00U}))
        return Fail(check++, "install FXRSTOR with CR0.TS set");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::DeviceNotAvailable || !state.pendingException
            || state.pendingExceptionVector != kDeviceNotAvailableExceptionVector)
        return Fail(check++, "FXRSTOR with CR0.TS=1 queues #NM vector 7");

    state.Reset(0x13E0U, 0x3FF0U);
    if (!WriteCode(memory, 0x13E0U, {0xF0U, 0x0FU, 0xAEU, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U}))
        return Fail(check++, "install LOCK-prefixed FXSAVE");
    result = interpreter.Step(state, memory);
    if (result.status != StepStatus::InvalidOpcode || state.eip != 0x13E0U)
        return Fail(check++, "LOCK prefix on FXSAVE raises #UD without changing EIP");

    std::cout << "Stage 3N PASS | focused CR0/CR4/FX-state checks: FXSAVE/FXRSTOR image, alignment, x87 FTW/TOP, XMM/MXCSR, transactional restore, x87/MMX/SSE availability, MP/TS FWAIT rule, independent OSFXSR/OSXMMEXCPT, deferred #NM/#XM vectors (68 fail-fast checks).\n";
    return 0;
}
