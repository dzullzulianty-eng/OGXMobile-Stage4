#include "emulator/cpu/x86/X86Interpreter.h"
#include "emulator/cpu/x86/X87Fpu.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <string>

using namespace ogx::cpu::x86;

namespace {
int failures = 0;
int assertions = 0;

void Check(bool condition, const std::string& message) {
    ++assertions;
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

void Load(GuestMemory& memory, uint32_t address, std::initializer_list<uint8_t> bytes) {
    Check(memory.WriteBytes(address, bytes.begin(), bytes.size()), "guest instruction bytes installed");
}

void WriteFloatBits(GuestMemory& memory, uint32_t address, uint32_t bits) {
    Check(memory.Write32(address, bits), "float bit pattern written");
}

void WriteFloat(GuestMemory& memory, uint32_t address, float value) {
    WriteFloatBits(memory, address, std::bit_cast<uint32_t>(value));
}

void WriteDouble(GuestMemory& memory, uint32_t address, double value) {
    const uint64_t bits = std::bit_cast<uint64_t>(value);
    std::array<uint8_t, 8> bytes{};
    for (unsigned i = 0; i < 8U; ++i) bytes[i] = static_cast<uint8_t>(bits >> (i * 8U));
    Check(memory.WriteBytes(address, bytes.data(), bytes.size()), "double bit pattern written");
}

StepResult Step(GuestMemory& memory, CpuState& state, StepStatus expected,
                const std::string& label) {
    X86Interpreter interpreter;
    const StepResult result = interpreter.Step(state, memory);
    Check(result.status == expected, label + " returns expected status (" + result.message + ")");
    return result;
}

CpuState NewState(uint32_t entry = 0x1000U) {
    CpuState state;
    state.Reset(entry, 0x5FF0U);
    return state;
}

void InstallPrecisionProgram(GuestMemory& memory, uint16_t controlWord, float operand) {
    Load(memory, 0x1000U, {
        0xD9U, 0x2DU, 0x00U, 0x20U, 0x00U, 0x00U, // FLDCW [2000]
        0xD9U, 0xE8U,                             // FLD1
        0xD8U, 0x05U, 0x04U, 0x20U, 0x00U, 0x00U, // FADD m32 [2004]
        0xD9U, 0x1DU, 0x08U, 0x20U, 0x00U, 0x00U, // FSTP m32 [2008]
        0xF4U
    });
    Check(memory.Write16(0x2000U, controlWord), "x87 control word written");
    WriteFloat(memory, 0x2004U, operand);
}

void TestPrecisionControlNearestSingle() {
    GuestMemory memory(0x1000U, 0x5000U);
    InstallPrecisionProgram(memory, 0x007FU, std::ldexp(1.0F, -24)); // PC=24, RC=nearest
    CpuState state = NewState();
    Step(memory, state, StepStatus::Executed, "FLDCW PC=24 nearest");
    Step(memory, state, StepStatus::Executed, "FLD1 for 24-bit precision");
    Step(memory, state, StepStatus::Executed, "FADD halfway value at 24-bit precision");
    Check(state.x87.registers[state.x87.top] == 1.0L,
          "nearest-even at PC=24 resolves halfway sum to even 1.0");
    Check((state.x87.statusWord & (1U << 5U)) != 0U,
          "inexact PC=24 arithmetic raises sticky precision flag");
    Step(memory, state, StepStatus::Executed, "FSTP result under PC=24");
    uint32_t stored = 0U;
    Check(memory.Read32(0x2008U, &stored) && stored == std::bit_cast<uint32_t>(1.0F),
          "nearest-even single-precision store writes 1.0");
    Step(memory, state, StepStatus::Halted, "HLT after precision test");
}

void TestRoundingTowardPositiveInfinity() {
    GuestMemory memory(0x1000U, 0x5000U);
    InstallPrecisionProgram(memory, 0x087FU, std::ldexp(1.0F, -24)); // PC=24, RC=up
    CpuState state = NewState();
    Step(memory, state, StepStatus::Executed, "FLDCW PC=24 round-up");
    Step(memory, state, StepStatus::Executed, "FLD1 for round-up");
    Step(memory, state, StepStatus::Executed, "FADD round-up halfway");
    const long double expected = 1.0L + std::ldexp(1.0L, -23);
    Check(state.x87.registers[state.x87.top] == expected,
          "round-toward-positive-infinity selects next 24-bit significand");
    Check((state.x87.statusWord & (1U << 5U)) != 0U
            && (state.x87.statusWord & (1U << 9U)) != 0U,
          "inexact upward rounding sets PE and C1");
}

void TestRoundingTowardNegativeInfinity() {
    GuestMemory memory(0x1000U, 0x5000U);
    Load(memory, 0x1000U, {
        0xD9U, 0x2DU, 0x00U, 0x20U, 0x00U, 0x00U, // FLDCW [2000]
        0xD9U, 0x05U, 0x04U, 0x20U, 0x00U, 0x00U, // FLD m32 [-1]
        0xD8U, 0x05U, 0x08U, 0x20U, 0x00U, 0x00U, // FADD m32 [-2^-24]
        0xF4U
    });
    Check(memory.Write16(0x2000U, 0x047FU), "PC=24 round-down control word written");
    WriteFloat(memory, 0x2004U, -1.0F);
    WriteFloat(memory, 0x2008U, -std::ldexp(1.0F, -24));
    CpuState state = NewState();
    Step(memory, state, StepStatus::Executed, "FLDCW round-down");
    Step(memory, state, StepStatus::Executed, "FLD negative one");
    Step(memory, state, StepStatus::Executed, "FADD negative halfway operand");
    const long double expected = -1.0L - std::ldexp(1.0L, -23);
    Check(state.x87.registers[state.x87.top] == expected,
          "round-toward-negative-infinity increases negative magnitude");
}


void TestRoundingTowardZero() {
    GuestMemory positiveMemory(0x1000U, 0x5000U);
    InstallPrecisionProgram(positiveMemory, 0x0C7FU, 3.0F * std::ldexp(1.0F, -25)); // PC=24, chop
    CpuState positive = NewState();
    Step(positiveMemory, positive, StepStatus::Executed, "FLDCW PC=24 chop positive");
    Step(positiveMemory, positive, StepStatus::Executed, "FLD1 before positive chop");
    Step(positiveMemory, positive, StepStatus::Executed, "FADD positive 0.75 ULP with chop");
    Check(positive.x87.registers[positive.x87.top] == 1.0L,
          "round-toward-zero truncates positive significand toward zero");

    GuestMemory negativeMemory(0x1000U, 0x5000U);
    Load(negativeMemory, 0x1000U, {
        0xD9U, 0x2DU, 0x00U, 0x20U, 0x00U, 0x00U, // FLDCW [2000]
        0xD9U, 0x05U, 0x04U, 0x20U, 0x00U, 0x00U, // FLD m32 [-1]
        0xD8U, 0x05U, 0x08U, 0x20U, 0x00U, 0x00U // FADD m32 [-0.75 ULP]
    });
    Check(negativeMemory.Write16(0x2000U, 0x0C7FU), "PC=24 chop negative control word written");
    WriteFloat(negativeMemory, 0x2004U, -1.0F);
    WriteFloat(negativeMemory, 0x2008U, -3.0F * std::ldexp(1.0F, -25));
    CpuState negative = NewState();
    Step(negativeMemory, negative, StepStatus::Executed, "FLDCW negative chop");
    Step(negativeMemory, negative, StepStatus::Executed, "FLD negative one before chop");
    Step(negativeMemory, negative, StepStatus::Executed, "FADD negative 0.75 ULP with chop");
    Check(negative.x87.registers[negative.x87.top] == -1.0L,
          "round-toward-zero truncates negative significand toward zero");
}

void TestStoreUsesRoundingControl() {
    GuestMemory memory(0x1000U, 0x5000U);
    Load(memory, 0x1000U, {
        0xD9U, 0x2DU, 0x00U, 0x20U, 0x00U, 0x00U, // FLDCW PC=64, round up
        0xDDU, 0x05U, 0x08U, 0x20U, 0x00U, 0x00U, // FLD m64 [2008]
        0xD9U, 0x1DU, 0x10U, 0x20U, 0x00U, 0x00U, // FSTP m32 [2010]
        0xF4U
    });
    Check(memory.Write16(0x2000U, 0x0B7FU), "PC=64 round-up control word written");
    WriteDouble(memory, 0x2008U, 1.0 + std::ldexp(1.0, -25));
    CpuState state = NewState();
    Step(memory, state, StepStatus::Executed, "FLDCW store-rounding mode");
    Step(memory, state, StepStatus::Executed, "FLD m64 before directed m32 store");
    Step(memory, state, StepStatus::Executed, "FSTP m32 directed round up");
    uint32_t stored = 0U;
    Check(memory.Read32(0x2010U, &stored)
            && stored == std::bit_cast<uint32_t>(1.0F) + 1U,
          "m32 store uses x87 round-toward-positive-infinity control");
    Check((state.x87.statusWord & (1U << 5U)) != 0U,
          "inexact directed m32 store sets precision flag");
}

void TestPrecisionControlDouble() {
    GuestMemory memory(0x1000U, 0x5000U);
    InstallPrecisionProgram(memory, 0x027FU, std::ldexp(1.0F, -53)); // PC=53, nearest
    CpuState state = NewState();
    Step(memory, state, StepStatus::Executed, "FLDCW PC=53");
    Step(memory, state, StepStatus::Executed, "FLD1 PC=53");
    Step(memory, state, StepStatus::Executed, "FADD halfway at PC=53");
    if (std::numeric_limits<long double>::digits >= 54) {
        Check(state.x87.registers[state.x87.top] == 1.0L,
              "PC=53 nearest-even handles a halfway value");
        Check((state.x87.statusWord & (1U << 5U)) != 0U,
              "PC=53 halfway arithmetic records precision loss");
    } else {
        Check(std::string(X87PrecisionModelSummary()).find("host long-double significand") != std::string::npos,
              "host reports precision ceiling when it cannot represent PC=53 intermediate");
    }
}

void TestDenormalOperandMaskedAndUnmasked() {
    GuestMemory maskedMemory(0x1000U, 0x3000U);
    Load(maskedMemory, 0x1000U, {0xD9U, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U, 0xF4U});
    WriteFloatBits(maskedMemory, 0x2000U, 0x00000001U); // smallest positive binary32 subnormal
    CpuState masked = NewState();
    Step(maskedMemory, masked, StepStatus::Executed, "FLD masked denormal operand");
    Check((masked.x87.statusWord & (1U << 1U)) != 0U,
          "subnormal m32 operand raises sticky denormal-operand flag");
    Check(!masked.x87.pendingUnmaskedException && masked.x87.top == 7U,
          "masked denormal is loaded and does not block execution");

    GuestMemory unmaskedMemory(0x1000U, 0x3000U);
    Load(unmaskedMemory, 0x1000U, {
        0xD9U, 0x2DU, 0x02U, 0x20U, 0x00U, 0x00U, // FLDCW [2002]
        0xD9U, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U, // FLD m32 denormal
        0x9BU                                  // FWAIT
    });
    Check(unmaskedMemory.Write16(0x2002U, 0x037DU), "DE mask cleared in control word");
    WriteFloatBits(unmaskedMemory, 0x2000U, 0x00000001U);
    CpuState unmasked = NewState();
    Step(unmaskedMemory, unmasked, StepStatus::Executed, "FLDCW unmask DE");
    Step(unmaskedMemory, unmasked, StepStatus::Executed, "FLD denormal creates deferred DE");
    Check(unmasked.x87.pendingUnmaskedException && unmasked.x87.top == 0U,
          "unmasked denormal suppresses FLD stack update and marks pending exception");
    const uint32_t waitAddress = unmasked.eip;
    const StepResult wait = Step(unmaskedMemory, unmasked, StepStatus::FpuExceptionPending,
                                 "FWAIT reports deferred denormal exception");
    Check(wait.instructionLength == 0U && unmasked.eip == waitAddress,
          "FWAIT fault leaves EIP on the waiting instruction for exception dispatch");
}

void TestNoWaitInstructionsAndFwaitResume() {
    GuestMemory memory(0x1000U, 0x2000U);
    Load(memory, 0x1000U, {
        0xDFU, 0xE0U, // FNSTSW AX (no-wait)
        0xDBU, 0xE2U, // FNCLEX (no-wait)
        0x9BU,        // FWAIT after clear
        0xF4U
    });
    CpuState state = NewState();
    state.x87.statusWord = static_cast<uint16_t>((1U << 1U) | (1U << 7U));
    state.x87.controlWord = 0x037DU;
    state.x87.pendingUnmaskedException = true;
    Step(memory, state, StepStatus::Executed, "FNSTSW AX permitted while exception pending");
    Check((state.Reg(Gpr::Eax) & 0x00FFU) == 0x82U,
          "FNSTSW AX exposes DE and ES status bits during pending exception");
    Step(memory, state, StepStatus::Executed, "FNCLEX permitted while exception pending");
    Check(!state.x87.pendingUnmaskedException && (state.x87.statusWord & 0x00FFU) == 0U,
          "FNCLEX clears sticky exception state and pending #MF");
    Step(memory, state, StepStatus::Executed, "FWAIT after FNCLEX");
    Step(memory, state, StepStatus::Halted, "HLT after FWAIT");
}

void TestUnmaskingPreviouslyStickyException() {
    GuestMemory memory(0x1000U, 0x2000U);
    Load(memory, 0x1000U, {
        0xD9U, 0x2DU, 0x00U, 0x20U, 0x00U, 0x00U, // FLDCW [2000]
        0x9BU                                      // FWAIT
    });
    Check(memory.Write16(0x2000U, 0x037DU), "control word that unmasks DE written");
    CpuState state = NewState();
    state.x87.statusWord = static_cast<uint16_t>(1U << 1U); // sticky masked DE from prior operation
    Step(memory, state, StepStatus::Executed, "FLDCW unmasks pre-existing DE");
    Check(state.x87.pendingUnmaskedException && (state.x87.statusWord & 0x80U) != 0U,
          "FLDCW recomputes summary and pending state from sticky flags");
    Step(memory, state, StepStatus::FpuExceptionPending, "FWAIT observes exception unmasked by FLDCW");
}

void TestStoreOverflowAndUnderflowStatus() {
    GuestMemory overflowMemory(0x1000U, 0x4000U);
    Load(overflowMemory, 0x1000U, {
        0xDDU, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U, // FLD m64 [2000]
        0xD9U, 0x1DU, 0x08U, 0x20U, 0x00U, 0x00U, // FSTP m32 [2008]
        0xF4U
    });
    WriteDouble(overflowMemory, 0x2000U, 1.0e40);
    CpuState overflow = NewState();
    Step(overflowMemory, overflow, StepStatus::Executed, "FLD m64 for m32 overflow");
    Step(overflowMemory, overflow, StepStatus::Executed, "FSTP m32 overflow");
    uint32_t stored = 0U;
    Check(overflowMemory.Read32(0x2008U, &stored)
            && std::isinf(std::bit_cast<float>(stored)),
          "masked m32 store overflow writes infinity under nearest rounding");
    Check((overflow.x87.statusWord & ((1U << 3U) | (1U << 5U)))
            == ((1U << 3U) | (1U << 5U)),
          "m32 store overflow raises OE and PE sticky flags");

    GuestMemory underflowMemory(0x1000U, 0x4000U);
    Load(underflowMemory, 0x1000U, {
        0xDDU, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U, // FLD m64 [2000]
        0xD9U, 0x1DU, 0x08U, 0x20U, 0x00U, 0x00U, // FSTP m32 [2008]
        0xF4U
    });
    WriteDouble(underflowMemory, 0x2000U, 1.0e-50);
    CpuState underflow = NewState();
    Step(underflowMemory, underflow, StepStatus::Executed, "FLD m64 for m32 underflow");
    Step(underflowMemory, underflow, StepStatus::Executed, "FSTP m32 underflow");
    Check(underflowMemory.Read32(0x2008U, &stored) && stored == 0U,
          "masked tiny m32 store rounds to positive zero under nearest rounding");
    Check((underflow.x87.statusWord & ((1U << 4U) | (1U << 5U)))
            == ((1U << 4U) | (1U << 5U)),
          "inexact m32 store underflow raises UE and PE sticky flags");
}


void TestUnmaskedPrecisionBlocksDestinationAndNextWait() {
    GuestMemory memory(0x1000U, 0x5000U);
    InstallPrecisionProgram(memory, 0x005FU, std::ldexp(1.0F, -24)); // PC=24; PE unmasked
    CpuState state = NewState();
    Step(memory, state, StepStatus::Executed, "FLDCW with PE unmasked");
    Step(memory, state, StepStatus::Executed, "FLD1 before unmasked precision test");
    Step(memory, state, StepStatus::Executed, "FADD raises deferred unmasked PE");
    Check(state.x87.registers[state.x87.top] == 1.0L,
          "unmasked precision exception suppresses destination register update");
    Check(state.x87.pendingUnmaskedException
            && (state.x87.statusWord & ((1U << 5U) | (1U << 7U))) == ((1U << 5U) | (1U << 7U)),
          "unmasked PE records sticky precision flag, ES and pending state");
    const uint32_t blockedAddress = state.eip;
    Step(memory, state, StepStatus::FpuExceptionPending,
         "waiting FSTP blocked by pending precision exception");
    Check(state.eip == blockedAddress,
          "waiting x87 instruction retains EIP while #MF is pending");
}

void TestUnmaskedStoreOverflowSuppressesWriteAndPop() {
    GuestMemory memory(0x1000U, 0x5000U);
    Load(memory, 0x1000U, {
        0xD9U, 0x2DU, 0x00U, 0x20U, 0x00U, 0x00U, // FLDCW [2000]
        0xDDU, 0x05U, 0x08U, 0x20U, 0x00U, 0x00U, // FLD m64 [2008]
        0xD9U, 0x1DU, 0x10U, 0x20U, 0x00U, 0x00U, // FSTP m32 [2010]
        0x9BU
    });
    Check(memory.Write16(0x2000U, 0x0377U), "OE unmasked in x87 control word");
    WriteDouble(memory, 0x2008U, 1.0e40);
    WriteFloat(memory, 0x2010U, 123.5F);
    const uint32_t originalOutput = std::bit_cast<uint32_t>(123.5F);
    CpuState state = NewState();
    Step(memory, state, StepStatus::Executed, "FLDCW unmask OE");
    Step(memory, state, StepStatus::Executed, "FLD m64 large finite operand");
    Step(memory, state, StepStatus::Executed, "FSTP m32 with unmasked overflow");
    uint32_t output = 0U;
    Check(memory.Read32(0x2010U, &output) && output == originalOutput,
          "unmasked store overflow leaves guest memory unchanged");
    Check(state.x87.top == 7U && state.x87.tags[7] != X87Tag::Empty,
          "unmasked FSTP overflow suppresses stack pop");
    Check(state.x87.pendingUnmaskedException
            && (state.x87.statusWord & (1U << 3U)) != 0U,
          "unmasked m32 conversion overflow leaves OE pending");
    Step(memory, state, StepStatus::FpuExceptionPending, "FWAIT reports pending store overflow");
}

void TestFwaitWithoutPendingException() {
    GuestMemory memory(0x1000U, 0x100U);
    Load(memory, 0x1000U, {0x9BU, 0xF4U});
    CpuState state = NewState();
    Step(memory, state, StepStatus::Executed, "FWAIT succeeds without pending exception");
    Check(state.eip == 0x1001U && !state.x87.pendingUnmaskedException,
          "successful FWAIT advances EIP by one byte");
    Step(memory, state, StepStatus::Halted, "HLT after successful FWAIT");
}

void TestPrecisionSummaryAndNoWaitClassifier() {
    Check(std::string(X87PrecisionModelSummary()).find("24/53/64") != std::string::npos,
          "precision model reports requested 24/53/64 control modes");
    Check(X87InstructionIsNoWait(0xD9U, 0x3DU, false), "FNSTCW m16 is classified as no-wait");
    Check(X87InstructionIsNoWait(0xDDU, 0x3DU, false), "FNSTSW m16 is classified as no-wait");
    Check(X87InstructionIsNoWait(0xDFU, 0xE0U, true), "FNSTSW AX is classified as no-wait");
    Check(X87InstructionIsNoWait(0xDBU, 0xE2U, true), "FNCLEX is classified as no-wait");
    Check(X87InstructionIsNoWait(0xDBU, 0xE3U, true), "FNINIT is classified as no-wait");
    Check(!X87InstructionIsNoWait(0xD9U, 0xE8U, true), "FLD1 remains a waiting x87 instruction");
    Check(!X87InstructionIsNoWait(0xD8U, 0xC1U, true), "FADD remains a waiting x87 instruction");
}

} // namespace

int main() {
    TestPrecisionControlNearestSingle();
    TestRoundingTowardPositiveInfinity();
    TestRoundingTowardNegativeInfinity();
    TestRoundingTowardZero();
    TestStoreUsesRoundingControl();
    TestPrecisionControlDouble();
    TestDenormalOperandMaskedAndUnmasked();
    TestNoWaitInstructionsAndFwaitResume();
    TestUnmaskingPreviouslyStickyException();
    TestStoreOverflowAndUnderflowStatus();
    TestUnmaskedPrecisionBlocksDestinationAndNextWait();
    TestUnmaskedStoreOverflowSuppressesWriteAndPop();
    TestFwaitWithoutPendingException();
    TestPrecisionSummaryAndNoWaitClassifier();
    std::cout << assertions << " Stage 3F x87 precision/exception assertions, "
              << failures << " failures.\n";
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
