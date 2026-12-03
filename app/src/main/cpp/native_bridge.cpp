#include <jni.h>
#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <vulkan/vulkan.h>

#include "graphics/RendererTypes.h"
#include "emulator/cpu/x86/X86Interpreter.h"
#include "emulator/cpu/x86/X87Fpu.h"
#include "emulator/cpu/x86/Arm64Jit.h"
#include "emulator/xbox/XbeLoader.h"
#include "emulator/xbox/KernelHle.h"
#include "emulator/xbox/XbeExecutionSession.h"
#include "emulator/xbox/DiscImage.h"
#include "emulator/xbox/GuestMemoryAllocator.h"
#include "emulator/xbox/GuestThreadScheduler.h"
#include "emulator/xbox/KernelDispatcher.h"
#include "emulator/xbox/GuestPaging.h"

#include <algorithm>
#include <array>
#include <bit>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cmath>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr const char* kLogTag = "OGXNativeBridge";

jstring ToJavaString(JNIEnv* env, const std::string& value) {
    return env->NewStringUTF(value.c_str());
}

struct RenderSession {
    std::atomic<bool> stopRequested{false};
    std::thread worker;
    std::mutex statusMutex;
    std::string status = "STARTING | Preparing native renderer…";
};

std::mutex gSessionMutex;
std::shared_ptr<RenderSession> gSession;
std::mutex gLastStatusMutex;
std::string gLastStatus = "IDLE | No active render test.";

void SetLastStatus(const std::string& value) {
    std::lock_guard<std::mutex> lock(gLastStatusMutex);
    gLastStatus = value;
}

void SetSessionStatus(const std::shared_ptr<RenderSession>& session, const std::string& value) {
    {
        std::lock_guard<std::mutex> lock(session->statusMutex);
        session->status = value;
    }
    SetLastStatus(value);
    __android_log_print(ANDROID_LOG_INFO, kLogTag, "%s", value.c_str());
}

bool LoadSpirvAsset(AAssetManager* manager,
                    const char* assetName,
                    std::vector<uint32_t>* output,
                    std::string* error) {
    if (manager == nullptr) {
        *error = "Android AssetManager is unavailable.";
        return false;
    }

    AAsset* asset = AAssetManager_open(manager, assetName, AASSET_MODE_BUFFER);
    if (asset == nullptr) {
        *error = std::string("Shader asset not found: ") + assetName;
        return false;
    }

    const off_t length = AAsset_getLength(asset);
    if (length <= 0 || (length % static_cast<off_t>(sizeof(uint32_t))) != 0) {
        AAsset_close(asset);
        *error = std::string("Invalid SPIR-V file length: ") + assetName;
        return false;
    }

    output->resize(static_cast<size_t>(length) / sizeof(uint32_t));
    const int64_t bytesRead = AAsset_read(asset, output->data(), static_cast<size_t>(length));
    AAsset_close(asset);
    if (bytesRead != length) {
        output->clear();
        *error = std::string("Failed to read complete SPIR-V file: ") + assetName;
        return false;
    }
    if (output->empty() || output->front() != 0x07230203U) {
        output->clear();
        *error = std::string("SPIR-V magic validation failed: ") + assetName;
        return false;
    }
    return true;
}

void StopCurrentSession() {
    std::shared_ptr<RenderSession> oldSession;
    {
        std::lock_guard<std::mutex> lock(gSessionMutex);
        oldSession = gSession;
        if (oldSession) oldSession->stopRequested.store(true, std::memory_order_release);
    }
    if (oldSession && oldSession->worker.joinable()) {
        oldSession->worker.join();
    }
    {
        std::lock_guard<std::mutex> lock(gSessionMutex);
        if (gSession == oldSession) gSession.reset();
    }
    SetLastStatus("STOPPED | Renderer session closed.");
}

}  // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeGetBuildInfo(JNIEnv* env, jclass) {
    return ToJavaString(env,
        "OGX Native Bridge | C++20 | ARM64 build target | Stage 4E\n"
        "Graphics diagnostics, x86-32 interpreter/JIT foundation, x87/MMX/SSE1 and context-state work; bounded XBE loader and read-only XDVDFS ISO/XISO, limited dispatcher/thread HLE, cooperative guest scheduling, explicit non-PAE page-table and same-CPL exception models. Full Xbox ABI, transparent CPU paging, NV2A/Direct3D translation, MCPX audio and retail-game play are not implemented.");
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeGetCpuCoreInfo(JNIEnv* env, jclass) {
    return ToJavaString(env, std::string(ogx::cpu::x86::X86Interpreter::FeatureSummary())
            + "\n" + ogx::cpu::x86::X87FeatureSummary()
            + "\n" + ogx::cpu::x86::X87PrecisionModelSummary());
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeRunCpuCoreSelfTest(JNIEnv* env, jclass) {
    using ogx::cpu::x86::CpuState;
    using ogx::cpu::x86::GuestMemory;
    using ogx::cpu::x86::Gpr;
    using ogx::cpu::x86::StepStatus;
    using ogx::cpu::x86::X86Interpreter;

    try {
        GuestMemory memory(0x1000U, 0x200U);
        constexpr std::array<uint8_t, 11> program = {
            0xB8U, 0x07U, 0x00U, 0x00U, 0x00U,  // mov eax, 7
            0x05U, 0x05U, 0x00U, 0x00U, 0x00U,  // add eax, 5
            0xF4U                                // hlt
        };
        if (!memory.WriteBytes(0x1000U, program.data(), program.size())) {
            return ToJavaString(env, "FAIL | Could not install x86 self-test program into guest memory.");
        }
        CpuState state;
        state.Reset(0x1000U, 0x11F0U);
        X86Interpreter interpreter;
        const auto mov = interpreter.Step(state, memory);
        const auto add = interpreter.Step(state, memory);
        const auto hlt = interpreter.Step(state, memory);
        const bool passed = mov.status == StepStatus::Executed
                && add.status == StepStatus::Executed
                && hlt.status == StepStatus::Halted
                && state.halted
                && state.Reg(Gpr::Eax) == 12U
                && state.eip == 0x100BU;
        return ToJavaString(env, passed
                ? "PASS | Native x86 interpreter executed MOV EAX,7; ADD EAX,5; HLT. EAX=12."
                : "FAIL | Native x86 interpreter micro-program returned an unexpected state.");
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | x86 self-test exception: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown x86 interpreter self-test failure.");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeRunCpuExtendedSelfTest(JNIEnv* env, jclass) {
    using ogx::cpu::x86::CpuState;
    using ogx::cpu::x86::GuestMemory;
    using ogx::cpu::x86::Gpr;
    using ogx::cpu::x86::StepStatus;
    using ogx::cpu::x86::X86Interpreter;

    try {
        GuestMemory memory(0x1000U, 0x400U);
        // MOV EAX,7; MOV EBX,5; SHL EAX,1; MUL EBX;
        // MOV EBX,10; DIV EBX; HLT. Expected EAX=7, EDX=0.
        constexpr std::array<uint8_t, 23> program = {
            0xB8U, 0x07U, 0x00U, 0x00U, 0x00U,
            0xBBU, 0x05U, 0x00U, 0x00U, 0x00U,
            0xC1U, 0xE0U, 0x01U,
            0xF7U, 0xE3U,
            0xBBU, 0x0AU, 0x00U, 0x00U, 0x00U,
            0xF7U, 0xF3U,
            0xF4U
        };
        if (!memory.WriteBytes(0x1000U, program.data(), program.size())) {
            return ToJavaString(env, "FAIL | Could not install extended x86 program into guest memory.");
        }

        CpuState state;
        state.Reset(0x1000U, 0x13F0U);
        X86Interpreter interpreter;
        StepStatus lastStatus = StepStatus::Executed;
        unsigned executed = 0;
        for (; executed < 16U; ++executed) {
            const auto step = interpreter.Step(state, memory);
            lastStatus = step.status;
            if (step.status == StepStatus::Halted) break;
            if (step.status != StepStatus::Executed) {
                return ToJavaString(env, std::string("FAIL | Extended x86 guest program stopped: ") + step.message);
            }
        }
        const bool passed = lastStatus == StepStatus::Halted
                && state.halted
                && state.Reg(Gpr::Eax) == 7U
                && state.Reg(Gpr::Edx) == 0U
                && state.eip == 0x1017U;
        return ToJavaString(env, passed
                ? "PASS | SHL + MUL + DIV executed in the native x86 interpreter. EAX=7, EDX=0."
                : "FAIL | Extended x86 program returned an unexpected CPU state.");
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | Extended x86 self-test exception: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown extended x86 interpreter self-test failure.");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeRunStage3JSelfTest(JNIEnv* env, jclass) {
    using ogx::cpu::x86::CpuExecutionEngine;
    using ogx::cpu::x86::CpuState;
    using ogx::cpu::x86::GuestMemory;
    using ogx::cpu::x86::Gpr;
    using ogx::cpu::x86::StepStatus;

    try {
        GuestMemory memory(0x1000U, 0x400U);
        constexpr std::array<uint8_t, 19> program = {
            0xB8U, 0x07U, 0x00U, 0x00U, 0x00U,  // MOV EAX,7
            0x05U, 0x05U, 0x00U, 0x00U, 0x00U,  // ADD EAX,5
            0x2DU, 0x02U, 0x00U, 0x00U, 0x00U,  // SUB EAX,2
            0x31U, 0xC9U,                      // XOR ECX,ECX
            0x90U,                             // NOP
            0xF4U                              // HLT: interpreter fallback boundary
        };
        if (!memory.WriteBytes(0x1000U, program.data(), program.size()))
            return ToJavaString(env, "FAIL | Could not install Stage 3J guest micro-program.");

        CpuState state;
        state.Reset(0x1000U, 0x13F0U);
        CpuExecutionEngine engine;
        const auto run = engine.Run(state, memory, 16U);
        const bool passed = run.status == StepStatus::Halted
                && state.halted
                && run.instructionsExecuted == 6U
                && run.jitInstructionsExecuted + run.interpreterInstructionsExecuted == 6U
                && state.Reg(Gpr::Eax) == 10U
                && state.Reg(Gpr::Ecx) == 0U
                && state.eip == 0x1013U;
        if (!passed)
            return ToJavaString(env, "FAIL | Stage 3J execution-engine state mismatch. Check the ARM64 JIT and interpreter fallback.");

        const std::string backend = run.jitInstructionsExecuted > 0U
                ? "ARM64 native JIT executed " + std::to_string(run.jitInstructionsExecuted)
                        + " instructions; interpreter handled "
                        + std::to_string(run.interpreterInstructionsExecuted) + " boundary instruction(s)."
                : "Interpreter fallback executed all "
                        + std::to_string(run.interpreterInstructionsExecuted)
                        + " instructions. Native JIT was unavailable, declined the block, or is not enabled on this ABI.";
        return ToJavaString(env, "PASS | " + backend
                + " EAX=10, ECX=0. This validates only the Stage 3J micro-program, not Xbox game compatibility.");
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | Stage 3J self-test exception: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown Stage 3J self-test failure.");
    }
}


extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeRunStage3KSelfTest(JNIEnv* env, jclass) {
    using ogx::cpu::x86::CpuExecutionEngine;
    using ogx::cpu::x86::CpuState;
    using ogx::cpu::x86::GuestMemory;
    using ogx::cpu::x86::Gpr;
    using ogx::cpu::x86::StepStatus;

    try {
        GuestMemory memory(0x4000U, 0x2000U);
        constexpr std::array<uint8_t, 31> program = {
            0xB8U, 0x05U, 0x00U, 0x00U, 0x00U, // MOV EAX,5
            0xBBU, 0x03U, 0x00U, 0x00U, 0x00U, // MOV EBX,3
            0x01U, 0xD8U,                     // ADD EAX,EBX -> 8
            0x83U, 0xE8U, 0x03U,              // SUB EAX,3 -> 5
            0x83U, 0xF8U, 0x05U,              // CMP EAX,5 -> ZF=1
            0x75U, 0x02U,                     // JNZ +2 (not taken)
            0xA3U, 0x00U, 0x50U, 0x00U, 0x00U, // MOV [0x5000],EAX
            0xA1U, 0x00U, 0x50U, 0x00U, 0x00U, // MOV EAX,[0x5000]
            0xF4U                              // HLT (interpreter boundary)
        };
        if (!memory.WriteBytes(0x4000U, program.data(), program.size()))
            return ToJavaString(env, "FAIL | Could not install Stage 3K CPU micro-program.");

        CpuState state{};
        state.Reset(0x4000U, 0x5FF0U);
        CpuExecutionEngine engine{};
        const auto run = engine.Run(state, memory, 16U);
        uint32_t storedValue = 0U;
        if (!memory.Read32(0x5000U, &storedValue))
            return ToJavaString(env, "FAIL | Stage 3K guest memory read-back failed.");

        const bool passed = run.status == StepStatus::Halted && state.halted
                && run.instructionsExecuted == 9U
                && state.Reg(Gpr::Eax) == 5U
                && state.Reg(Gpr::Ebx) == 3U
                && storedValue == 5U
                && state.eip == 0x401FU;
        if (!passed)
            return ToJavaString(env, "FAIL | Stage 3K register, flags/branch, memory or EIP state mismatch.");

        const std::string backend = run.jitInstructionsExecuted > 0U
                ? "ARM64 JIT executed " + std::to_string(run.jitInstructionsExecuted)
                        + " instructions; interpreter handled "
                        + std::to_string(run.interpreterInstructionsExecuted)
                        + " instruction(s), including HLT."
                : "Interpreter fallback executed all "
                        + std::to_string(run.interpreterInstructionsExecuted)
                        + " instructions; native JIT was unavailable, declined a block or is not enabled on this ABI.";
        return ToJavaString(env, "PASS | " + backend
                + " EAX=5, EBX=3, [0x5000]=5. This is a CPU micro-test, not Xbox game compatibility.");
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | Stage 3K self-test exception: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown Stage 3K self-test failure.");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeRunStage3LSimdSelfTest(JNIEnv* env, jclass) {
    using ogx::cpu::x86::CpuState;
    using ogx::cpu::x86::GuestMemory;
    using ogx::cpu::x86::Gpr;
    using ogx::cpu::x86::StepStatus;
    using ogx::cpu::x86::X86Interpreter;

    try {
        GuestMemory memory(0x1000U, 0x3000U);
        constexpr std::array<uint8_t, 26> program = {
            0x0FU,0x6FU,0x06U,             // MOVQ mm0,[esi]
            0x0FU,0x6FU,0x4EU,0x08U,      // MOVQ mm1,[esi+8]
            0x0FU,0xEFU,0xC1U,             // PXOR mm0,mm1
            0x0FU,0x7FU,0x46U,0x10U,      // MOVQ [esi+16],mm0
            0x0FU,0x77U,                    // EMMS
            0x0FU,0x10U,0x06U,             // MOVUPS xmm0,[esi]
            0x0FU,0x28U,0x4EU,0x10U,      // MOVAPS xmm1,[esi+16]
            0x0FU,0x57U,0xC1U             // XORPS xmm0,xmm1
        };
        if (!memory.WriteBytes(0x1000U, program.data(), program.size()))
            return ToJavaString(env, "FAIL | Could not write Stage 3L SIMD micro-program.");
        std::array<uint8_t, 48> data{};
        for (unsigned index = 0U; index < 16U; ++index) {
            data[index] = static_cast<uint8_t>(0x20U + index);
            data[index + 16U] = static_cast<uint8_t>(0x80U + index);
        }
        if (!memory.WriteBytes(0x2000U, data.data(), data.size()))
            return ToJavaString(env, "FAIL | Could not initialize Stage 3L SIMD input.");

        CpuState state{};
        state.Reset(0x1000U, 0x3FF0U);
        state.cr4 = ogx::cpu::x86::kCr4Osfxsr | ogx::cpu::x86::kCr4Osxmmexcpt;
        state.Reg(Gpr::Esi) = 0x2000U;
        X86Interpreter interpreter;
        for (unsigned index = 0U; index < 8U; ++index) {
            const auto step = interpreter.Step(state, memory);
            if (step.status != StepStatus::Executed)
                return ToJavaString(env, "FAIL | Stage 3L SIMD instruction returned a non-executed status.");
        }

        std::array<uint8_t, 8> expectedMmx{};
        for (unsigned index = 0U; index < expectedMmx.size(); ++index)
            expectedMmx[index] = static_cast<uint8_t>(data[index] ^ data[index + 8U]);
        std::array<uint8_t, 8> storedMmx{};
        if (!memory.ReadBytes(0x2010U, storedMmx.data(), storedMmx.size())
                || storedMmx != expectedMmx || state.x87.tagWord != 0xFFFFU)
            return ToJavaString(env, "FAIL | MMX MOVQ/PXOR/EMMS result mismatch.");

        std::array<uint8_t, 16> mmxStoredBlock{};
        if (!memory.ReadBytes(0x2010U, mmxStoredBlock.data(), mmxStoredBlock.size()))
            return ToJavaString(env, "FAIL | Could not read back MMX result block.");
        std::array<uint8_t, 16> expectedXmm{};
        for (unsigned index = 0U; index < expectedXmm.size(); ++index)
            expectedXmm[index] = static_cast<uint8_t>(data[index] ^ mmxStoredBlock[index]);
        if (state.xmm[0] != expectedXmm)
            return ToJavaString(env, "FAIL | SSE MOVUPS/MOVAPS/XORPS result mismatch.");

        return ToJavaString(env,
                "PASS | Stage 3L MMX MOVQ/PXOR/EMMS and SSE1 MOVUPS/MOVAPS/XORPS executed. This is a SIMD CPU micro-test, not Xbox game compatibility.");
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | Stage 3L SIMD self-test exception: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown Stage 3L SIMD self-test failure.");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeRunStage3MSseFloatSelfTest(JNIEnv* env, jclass) {
    using ogx::cpu::x86::CpuState;
    using ogx::cpu::x86::GuestMemory;
    using ogx::cpu::x86::Gpr;
    using ogx::cpu::x86::StepStatus;
    using ogx::cpu::x86::X86Interpreter;

    try {
        GuestMemory memory(0x1000U, 0x2000U);
        constexpr std::array<uint8_t, 7> program = {
            0x0FU, 0x58U, 0xC1U,             // ADDPS xmm0,xmm1
            0xF3U, 0x0FU, 0x5EU, 0xD3U       // DIVSS xmm2,xmm3
        };
        if (!memory.WriteBytes(0x1000U, program.data(), program.size()))
            return ToJavaString(env, "FAIL | Could not write Stage 3M SSE micro-program.");

        CpuState state{};
        state.Reset(0x1000U, 0x2FF0U);
        state.cr4 = ogx::cpu::x86::kCr4Osfxsr | ogx::cpu::x86::kCr4Osxmmexcpt;
        const auto writeLane = [](std::array<uint8_t, 16>* xmm, unsigned lane, uint32_t value) {
            for (unsigned byte = 0U; byte < 4U; ++byte)
                (*xmm)[lane * 4U + byte] = static_cast<uint8_t>(value >> (byte * 8U));
        };
        const auto readLane = [](const std::array<uint8_t, 16>& xmm, unsigned lane) {
            const unsigned offset = lane * 4U;
            return static_cast<uint32_t>(xmm[offset])
                    | (static_cast<uint32_t>(xmm[offset + 1U]) << 8U)
                    | (static_cast<uint32_t>(xmm[offset + 2U]) << 16U)
                    | (static_cast<uint32_t>(xmm[offset + 3U]) << 24U);
        };
        writeLane(&state.xmm[0], 0U, 0x3F800000U);
        writeLane(&state.xmm[0], 1U, 0x40000000U);
        writeLane(&state.xmm[0], 2U, 0x40400000U);
        writeLane(&state.xmm[0], 3U, 0x40800000U);
        writeLane(&state.xmm[1], 0U, 0x40A00000U);
        writeLane(&state.xmm[1], 1U, 0x40C00000U);
        writeLane(&state.xmm[1], 2U, 0x40E00000U);
        writeLane(&state.xmm[1], 3U, 0x41000000U);
        writeLane(&state.xmm[2], 0U, 0x3F800000U);
        writeLane(&state.xmm[3], 0U, 0x00000000U);

        X86Interpreter interpreter;
        const auto add = interpreter.Step(state, memory);
        const auto divide = interpreter.Step(state, memory);
        const bool passed = add.status == StepStatus::Executed
                && divide.status == StepStatus::Executed
                && readLane(state.xmm[0], 0U) == 0x40C00000U
                && readLane(state.xmm[0], 1U) == 0x41000000U
                && readLane(state.xmm[0], 2U) == 0x41200000U
                && readLane(state.xmm[0], 3U) == 0x41400000U
                && readLane(state.xmm[2], 0U) == 0x7F800000U
                && (state.mxcsr & (1U << 2U)) != 0U;
        return ToJavaString(env, passed
                ? "PASS | Stage 3M ADDPS packed lanes and masked DIVSS divide-by-zero executed; MXCSR ZE sticky flag verified. Diagnostic only, not Xbox game compatibility."
                : "FAIL | Stage 3M SSE arithmetic or MXCSR result mismatch.");
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | Stage 3M SSE self-test exception: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown Stage 3M SSE self-test failure.");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeRunStage3NSimdStateSelfTest(JNIEnv* env, jclass) {
    using ogx::cpu::x86::CpuState;
    using ogx::cpu::x86::GuestMemory;
    using ogx::cpu::x86::Gpr;
    using ogx::cpu::x86::StepStatus;
    using ogx::cpu::x86::X86Interpreter;

    try {
        GuestMemory memory(0x1000U, 0x3000U);
        constexpr std::array<uint8_t, 7> saveCode = {
            0x0FU, 0xAEU, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U // FXSAVE [0x2000]
        };
        constexpr std::array<uint8_t, 7> restoreCode = {
            0x0FU, 0xAEU, 0x0DU, 0x00U, 0x20U, 0x00U, 0x00U // FXRSTOR [0x2000]
        };
        if (!memory.WriteBytes(0x1000U, saveCode.data(), saveCode.size())
                || !memory.WriteBytes(0x1010U, restoreCode.data(), restoreCode.size()))
            return ToJavaString(env, "FAIL | Could not install Stage 3N FXSAVE/FXRSTOR program.");

        CpuState state;
        state.Reset(0x1000U, 0x3FF0U);
        state.cr4 = ogx::cpu::x86::kCr4Osfxsr | ogx::cpu::x86::kCr4Osxmmexcpt;
        state.x87.top = 2U;
        state.x87.controlWord = 0x027FU;
        state.x87.statusWord = static_cast<uint16_t>(0x0041U | (2U << 11U));
        state.x87.binary80Registers[2] = {0U,0U,0U,0U,0U,0U,0U,0x80U,0xFFU,0x3FU};
        state.x87.tags[2] = ogx::cpu::x86::X87Tag::Valid;
        state.x87.tagWord = 0xFFCFU;
        state.x87.lastInstructionPointer = 0x12345678U;
        state.x87.lastInstructionSelector = 0x001BU;
        state.x87.lastOpcode = 0x0123U;
        state.x87.lastDataPointer = 0x87654321U;
        state.x87.lastDataSelector = 0x0023U;
        state.mxcsr = 0x00003F80U;
        for (unsigned reg = 0U; reg < 8U; ++reg)
            for (unsigned byte = 0U; byte < 16U; ++byte)
                state.xmm[reg][byte] = static_cast<uint8_t>(reg + byte * 3U);

        X86Interpreter interpreter;
        const auto saved = interpreter.Step(state, memory);
        if (saved.status != StepStatus::Executed)
            return ToJavaString(env, std::string("FAIL | FXSAVE self-test: ") + saved.message);

        state.x87.Reset();
        for (auto& xmm : state.xmm) xmm.fill(0U);
        state.mxcsr = 0x00001F80U;
        state.eip = 0x1010U;
        const auto restored = interpreter.Step(state, memory);
        bool xmmOk = true;
        for (unsigned reg = 0U; reg < 8U; ++reg)
            for (unsigned byte = 0U; byte < 16U; ++byte)
                xmmOk = xmmOk && state.xmm[reg][byte] == static_cast<uint8_t>(reg + byte * 3U);
        const bool passed = restored.status == StepStatus::Executed
                && state.x87.top == 2U
                && state.x87.controlWord == 0x027FU
                && state.x87.lastInstructionPointer == 0x12345678U
                && state.x87.lastDataPointer == 0x87654321U
                && state.mxcsr == 0x00003F80U
                && xmmOk;
        return ToJavaString(env, passed
                ? "PASS | Stage 3N FXSAVE/FXRSTOR restored x87, XMM0-7 and MXCSR. Diagnostic only; this is not Xbox game compatibility."
                : "FAIL | Stage 3N FXSAVE/FXRSTOR round-trip mismatch.");
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | Stage 3N native self-test exception: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown Stage 3N SIMD-state self-test failure.");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeRunStage4AXbeSelfTest(JNIEnv* env, jclass) {
    using ogx::cpu::x86::CpuState;
    using ogx::cpu::x86::Gpr;
    using ogx::cpu::x86::StepStatus;
    using ogx::cpu::x86::X86Interpreter;
    using ogx::xbox::XbeLoader;

    try {
        constexpr uint32_t base = 0x00010000U;
        constexpr uint32_t entryKeyRetail = 0xA8FC57ABU;
        std::vector<uint8_t> file(0x480U, 0U);
        auto write32 = [&file](size_t offset, uint32_t value) {
            file[offset] = static_cast<uint8_t>(value & 0xFFU);
            file[offset + 1U] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
            file[offset + 2U] = static_cast<uint8_t>((value >> 16U) & 0xFFU);
            file[offset + 3U] = static_cast<uint8_t>((value >> 24U) & 0xFFU);
        };
        file[0] = 'X'; file[1] = 'B'; file[2] = 'E'; file[3] = 'H';
        write32(0x104U, base);
        write32(0x108U, 0x400U);
        write32(0x10CU, 0x2000U);
        write32(0x110U, 0x178U);
        write32(0x11CU, 1U);
        write32(0x120U, base + 0x200U);
        write32(0x128U, (base + 0x1010U) ^ entryKeyRetail);
        write32(0x200U, 0x06U);          // preload | executable
        write32(0x204U, base + 0x1000U);
        write32(0x208U, 0x100U);
        write32(0x20CU, 0x400U);
        write32(0x210U, 22U);
        write32(0x214U, base + 0x280U);
        constexpr char sectionName[] = ".text";
        std::memcpy(file.data() + 0x280U, sectionName, sizeof(sectionName));
        std::fill(file.begin() + 0x400U, file.begin() + 0x410U, 0x90U);
        constexpr std::array<uint8_t, 6> code{0xB8U, 0x2AU, 0x00U, 0x00U, 0x00U, 0xF4U};
        std::copy(code.begin(), code.end(), file.begin() + 0x410U);

        auto loaded = XbeLoader::Load(file);
        if (!loaded.IsSuccess())
            return ToJavaString(env, std::string("FAIL | Stage 4A XBE loader: ") + loaded.message);
        CpuState cpu;
        cpu.Reset(loaded.metadata.entryPoint,
                  base + loaded.metadata.sizeOfImage - 0x10U);
        X86Interpreter interpreter;
        const auto first = interpreter.Step(cpu, *loaded.memory);
        const auto second = interpreter.Step(cpu, *loaded.memory);
        const bool passed = loaded.metadata.entryPoint == base + 0x1010U
                && loaded.sections.size() == 1U
                && loaded.IsExecutable(base + 0x1010U, 6U)
                && first.status == StepStatus::Executed
                && cpu.Reg(Gpr::Eax) == 42U
                && second.status == StepStatus::Halted;
        return ToJavaString(env, passed
                ? "PASS | Stage 4A parsed a synthetic XBE, mapped its executable section and ran MOV EAX,42; HLT through the x86 interpreter. No kernel, GPU or retail-game boot is implied."
                : "FAIL | Stage 4A XBE-to-interpreter diagnostic returned an unexpected state.");
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | Stage 4A XBE self-test exception: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown Stage 4A XBE self-test failure.");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeRunStage4BKernelHleSelfTest(JNIEnv* env, jclass) {
    using ogx::cpu::x86::CpuState;
    using ogx::cpu::x86::Gpr;
    using ogx::cpu::x86::GuestMemory;
    using ogx::cpu::x86::StepStatus;
    using ogx::cpu::x86::X86Interpreter;
    using ogx::xbox::KernelHle;
    using ogx::xbox::KernelHleStatus;
    using ogx::xbox::XbeLoadResult;
    using ogx::xbox::XbeLoadStatus;

    try {
        constexpr uint32_t base = 0x00010000U;
        constexpr uint32_t thunk = base + 0x100U;
        constexpr uint32_t returnAddress = base + 0x20U;
        constexpr uint32_t stack = base + 0x2FF0U;
        XbeLoadResult image;
        image.status = XbeLoadStatus::Success;
        image.metadata.baseAddress = base;
        image.metadata.sizeOfImage = 0x3000U;
        image.metadata.kernelThunkAddress = thunk;
        image.memory = std::make_unique<GuestMemory>(base, 0x3000U);
        if (!image.memory->Write32(thunk, 0x80000067U)
                || !image.memory->Write32(thunk + 4U, 0U)) {
            return ToJavaString(env, "FAIL | Stage 4B fixture memory initialization failed.");
        }

        KernelHle kernel;
        const auto installed = kernel.Install(image);
        if (!installed.IsSuccess() || installed.importCount != 1U
                || installed.implementedFunctionCount != 1U) {
            return ToJavaString(env, std::string("FAIL | Stage 4B install: ") + installed.message);
        }
        uint32_t trap = 0U;
        if (!image.memory->Read32(thunk, &trap))
            return ToJavaString(env, "FAIL | Stage 4B thunk patch could not be read back.");

        CpuState cpu;
        cpu.Reset(returnAddress, stack);
        cpu.eip = trap;
        image.memory->Write32(stack, returnAddress);
        X86Interpreter interpreter;
        const auto dispatched = interpreter.Step(cpu, *image.memory, &kernel);
        const bool passed = dispatched.status == StepStatus::KernelCallExecuted
                && cpu.eip == returnAddress && cpu.Reg(Gpr::Esp) == stack
                && cpu.Reg(Gpr::Eax) == 0U;
        return ToJavaString(env, passed
                ? "PASS | Stage 4B resolved an XBE ordinal, patched its thunk to an HLE trap and dispatched KeGetCurrentIrql through the x86 interpreter. Limited kernel services only; no retail game boot implied."
                : "FAIL | Stage 4B kernel HLE dispatch returned an unexpected CPU state.");
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | Stage 4B native self-test exception: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown Stage 4B kernel HLE self-test failure.");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeRunStage4BXbeSessionSelfTest(JNIEnv* env, jclass) {
    using ogx::xbox::XbeExecutionSession;
    using ogx::xbox::XbeSessionStatus;
    using ogx::xbox::XbeLoader;

    try {
        constexpr uint32_t base = 0x00010000U;
        constexpr uint32_t textVa = base + 0x1000U;
        constexpr uint32_t dataVa = base + 0x2000U;
        constexpr uint32_t thunkVa = dataVa + 0x40U;
        constexpr uint32_t retailEntryXor = 0xA8FC57ABU;
        constexpr uint32_t retailThunkXor = 0x5B6D40B6U;
        std::vector<uint8_t> file(0x700U, 0U);
        file[0] = 'X'; file[1] = 'B'; file[2] = 'E'; file[3] = 'H';
        auto put32 = [&file](size_t offset, uint32_t value) {
            file[offset] = static_cast<uint8_t>(value & 0xFFU);
            file[offset + 1U] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
            file[offset + 2U] = static_cast<uint8_t>((value >> 16U) & 0xFFU);
            file[offset + 3U] = static_cast<uint8_t>((value >> 24U) & 0xFFU);
        };
        auto putAscii = [&file](size_t offset, const char* value) {
            size_t index = 0U;
            while (value[index] != '\0') {
                file[offset + index] = static_cast<uint8_t>(value[index]);
                ++index;
            }
            file[offset + index] = 0U;
        };
        put32(0x104U, base);
        put32(0x108U, 0x500U);
        put32(0x10CU, 0x4000U);
        put32(0x110U, 0x178U);
        put32(0x11CU, 2U);
        put32(0x120U, base + 0x200U);
        put32(0x128U, textVa ^ retailEntryXor);
        put32(0x158U, thunkVa ^ retailThunkXor);
        // .text section (read/execute) and .data section (write).
        put32(0x200U, 0x06U);
        put32(0x204U, textVa);
        put32(0x208U, 0x100U);
        put32(0x20CU, 0x500U);
        put32(0x210U, 0x100U);
        put32(0x214U, base + 0x280U);
        put32(0x238U, 0x01U);
        put32(0x23CU, dataVa);
        put32(0x240U, 0x200U);
        put32(0x244U, 0x600U);
        put32(0x248U, 0x100U);
        put32(0x24CU, base + 0x288U);
        putAscii(0x280U, ".text");
        putAscii(0x288U, ".data");
        // CALL DWORD PTR [kernel thunk slot 0]; HLT after HLE returns.
        file[0x500U] = 0xFFU;
        file[0x501U] = 0x15U;
        put32(0x502U, thunkVa);
        file[0x506U] = 0xF4U;
        put32(0x640U, 0x80000067U); // KeGetCurrentIrql
        put32(0x644U, 0x8000009CU); // KeTickCount data export
        put32(0x648U, 0U);

        auto image = XbeLoader::Load(file);
        XbeExecutionSession session;
        const auto prepared = session.Prepare(std::move(image));
        if (!prepared.IsReady()) {
            return ToJavaString(env, std::string("FAIL | Stage 4B XBE session prepare: ")
                    + prepared.message);
        }
        const auto run = session.RunSlice(8U);
        const bool passed = run.status == XbeSessionStatus::Halted
                && run.instructionsExecuted == 3U
                && session.Cpu().Reg(ogx::cpu::x86::Gpr::Eax) == 0U
                && session.Cpu().Reg(ogx::cpu::x86::Gpr::Esp) == prepared.stackTop;
        return ToJavaString(env, passed
                ? "PASS | Synthetic XBE was parsed and mapped, kernel thunks were resolved, a bounded guest stack was reserved, and the x86 interpreter ran the XBE entry point through CALL -> KeGetCurrentIrql HLE -> return -> HLT. This is an end-to-end diagnostic, not a retail-game boot."
                : std::string("FAIL | Stage 4B XBE session stopped: ") + run.message);
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | Stage 4B XBE session exception: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown Stage 4B XBE session failure.");
    }
}

namespace {

std::shared_ptr<ogx::xbox::FileDescriptorImage> OpenDiscFd(jint fd, std::string* error) {
    return ogx::xbox::FileDescriptorImage::Create(static_cast<int>(fd), error);
}

std::string InspectDiscImageFd(jint fd) {
    std::string error;
    auto source = OpenDiscFd(fd, &error);
    if (source == nullptr) return "FAIL | " + error;

    auto mounted = ogx::xbox::XdvdfsVolume::Mount(source);
    if (!mounted.IsSuccess()) {
        return std::string("FAIL | XDVDFS mount failed [")
                + ogx::xbox::DiscImageStatusName(mounted.status) + "]: " + mounted.message;
    }

    const auto& info = mounted.volume->Info();
    std::vector<ogx::xbox::DiscDirectoryEntry> root;
    if (!mounted.volume->ListDirectory("", &root, &error))
        return "FAIL | XDVDFS mounted, but root directory parsing failed: " + error;

    std::ostringstream report;
    report << "PASS | READ-ONLY ORIGINAL XBOX DISC MOUNT\n"
           << "Layout: " << mounted.volume->LayoutName() << "\n"
           << "Image size: " << info.imageBytes << " bytes\n"
           << "Partition offset: 0x" << std::hex << info.partitionOffset << std::dec << "\n"
           << "Volume descriptor: 0x" << std::hex << info.descriptorOffset << std::dec << "\n"
           << "Root directory: sector " << info.rootDirectorySector << ", "
           << info.rootDirectoryBytes << " bytes\n"
           << "Root entries: " << root.size() << "\n";

    const size_t visible = std::min<size_t>(root.size(), 32U);
    for (size_t index = 0U; index < visible; ++index) {
        const auto& item = root[index];
        report << (item.isDirectory ? "[DIR]  " : "[FILE] ")
               << item.name;
        if (!item.isDirectory) report << "  (" << item.sizeBytes << " bytes)";
        report << "\n";
    }
    if (root.size() > visible) report << "… and " << (root.size() - visible) << " more entries\n";

    ogx::xbox::DiscDirectoryEntry defaultXbe;
    if (!mounted.volume->FindFile("default.xbe", &defaultXbe, &error)) {
        report << "DEFAULT_XBE=NO\n"
               << "No root default.xbe was found: " << error << "\n"
               << "The image is mounted, but this app cannot launch it yet.";
        return report.str();
    }

    report << "DEFAULT_XBE=YES\n"
           << "default.xbe: " << defaultXbe.sizeBytes << " bytes\n";
    constexpr uint32_t kMaximumXbeFromDiscBytes = 32U * 1024U * 1024U;
    if (defaultXbe.sizeBytes == 0U || defaultXbe.sizeBytes > kMaximumXbeFromDiscBytes) {
        report << "XBE inspection skipped: file is empty or larger than the 32 MiB memory safety limit.\n";
        return report.str();
    }
    std::vector<uint8_t> xbe(defaultXbe.sizeBytes);
    size_t bytesRead = 0U;
    if (!mounted.volume->ReadFile(defaultXbe, 0U, xbe.data(), xbe.size(), &bytesRead)
            || bytesRead != xbe.size()) {
        report << "XBE read failed: could not read the complete default.xbe payload.\n";
        return report.str();
    }
    const auto loaded = ogx::xbox::XbeLoader::Load(xbe);
    if (!loaded.IsSuccess()) {
        report << "XBE parse failed [" << ogx::xbox::XbeLoadStatusName(loaded.status)
               << "]: " << loaded.message << "\n";
        return report.str();
    }
    report << "XBE validation: PASS\n"
           << "Title ID: 0x" << std::hex << loaded.metadata.certificateTitleId << std::dec << "\n"
           << "Title: ";
    if (loaded.metadata.certificateTitle.empty()) report << "(not provided)";
    else {
        for (char16_t character : loaded.metadata.certificateTitle)
            report << (character >= 0x20U && character <= 0x7EU
                    ? static_cast<char>(character) : '?');
    }
    report << "\nEntry point: 0x" << std::hex << loaded.metadata.entryPoint << std::dec << "\n"
           << "Executable sections: " << loaded.sections.size() << "\n"
           << "This proves image/filesystem/XBE parsing only; GPU, audio and full kernel execution are not available.";
    return report.str();
}

std::string TryDiscXbeBootstrapFd(jint fd) {
    std::string error;
    auto source = OpenDiscFd(fd, &error);
    if (source == nullptr) return "FAIL | " + error;
    auto mounted = ogx::xbox::XdvdfsVolume::Mount(source);
    if (!mounted.IsSuccess()) return "FAIL | XDVDFS mount failed: " + mounted.message;

    ogx::xbox::DiscDirectoryEntry defaultXbe;
    if (!mounted.volume->FindFile("default.xbe", &defaultXbe, &error))
        return "FAIL | default.xbe is not available at the disc root: " + error;
    constexpr uint32_t kMaximumXbeFromDiscBytes = 32U * 1024U * 1024U;
    if (defaultXbe.sizeBytes == 0U || defaultXbe.sizeBytes > kMaximumXbeFromDiscBytes)
        return "FAIL | default.xbe is empty or exceeds the 32 MiB bootstrap safety limit.";

    std::vector<uint8_t> xbe(defaultXbe.sizeBytes);
    size_t bytesRead = 0U;
    if (!mounted.volume->ReadFile(defaultXbe, 0U, xbe.data(), xbe.size(), &bytesRead)
            || bytesRead != xbe.size())
        return "FAIL | Could not read the complete default.xbe from the mounted disc.";

    auto loaded = ogx::xbox::XbeLoader::Load(xbe);
    if (!loaded.IsSuccess())
        return std::string("FAIL | XBE loader rejected default.xbe [")
                + ogx::xbox::XbeLoadStatusName(loaded.status) + "]: " + loaded.message;

    ogx::xbox::XbeExecutionSession session;
    const auto prepared = session.Prepare(std::move(loaded));
    if (!prepared.IsReady()) return "FAIL | XBE execution bootstrap could not prepare: " + prepared.message;
    constexpr size_t kBootstrapInstructionBudget = 4096U;
    const auto run = session.RunSlice(kBootstrapInstructionBudget);
    std::ostringstream report;
    report << "XBE BOOTSTRAP RESULT: " << ogx::xbox::XbeExecutionSession::StatusName(run.status) << "\n"
           << "Instructions executed: " << run.instructionsExecuted << "\n"
           << "Guest EIP: 0x" << std::hex << run.eip << std::dec << "\n"
           << "CPU status: " << static_cast<unsigned>(run.cpuStatus) << "\n"
           << run.message << "\n"
           << "This is a bounded interpreter diagnostic, not gameplay. Retail XBE startup, complete kernel HLE, NV2A graphics, MCPX audio, controller/input and title-specific services are still missing.";
    return report.str();
}

}  // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeInspectDiscImage(JNIEnv* env, jclass, jint fileDescriptor) {
    try {
        return ToJavaString(env, InspectDiscImageFd(fileDescriptor));
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | Disc inspection error: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown disc inspection error.");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeTryDiscXbeBootstrap(JNIEnv* env, jclass, jint fileDescriptor) {
    try {
        return ToJavaString(env, TryDiscXbeBootstrapFd(fileDescriptor));
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | XBE bootstrap error: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown XBE bootstrap error.");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeInspectXbe(JNIEnv* env, jclass, jbyteArray input) {
    if (input == nullptr)
        return ToJavaString(env, "FAIL | No XBE bytes were provided.");
    const jsize length = env->GetArrayLength(input);
    constexpr jsize kMaximumInputBytes = 32 * 1024 * 1024;
    if (length <= 0 || length > kMaximumInputBytes)
        return ToJavaString(env, "FAIL | XBE file is empty or exceeds the 32 MiB Android input limit.");

    jboolean isCopy = JNI_FALSE;
    jbyte* bytes = env->GetByteArrayElements(input, &isCopy);
    if (bytes == nullptr)
        return ToJavaString(env, "FAIL | Could not access XBE byte array.");
    std::string report;
    try {
        const auto* data = reinterpret_cast<const uint8_t*>(bytes);
        auto loaded = ogx::xbox::XbeLoader::Load(
                std::span<const uint8_t>(data, static_cast<size_t>(length)));
        if (!loaded.IsSuccess()) {
            report = std::string("FAIL | ") + ogx::xbox::XbeLoadStatusName(loaded.status)
                    + " | " + loaded.message;
        } else {
            report = "PASS | XBE parsed and mapped successfully (temporary diagnostic load).\n";
            report += std::string("Build: ") + ogx::xbox::XbeBuildFlavorName(loaded.metadata.buildFlavor) + "\n";
            report += "Entry point: 0x";
            char address[16]{};
            std::snprintf(address, sizeof(address), "%08X", loaded.metadata.entryPoint);
            report += address;
            report += "\nSections: " + std::to_string(loaded.sections.size());
            report += "\nImage size: " + std::to_string(loaded.metadata.sizeOfImage / (1024U * 1024U)) + " MiB";
            if (!loaded.metadata.certificateTitle.empty()) {
                report += "\nTitle ID: 0x";
                std::snprintf(address, sizeof(address), "%08X", loaded.metadata.certificateTitleId);
                report += address;
                report += "\nTitle: ";
                for (char16_t character : loaded.metadata.certificateTitle)
                    report.push_back(character >= 0x20U && character <= 0x7EU
                            ? static_cast<char>(character) : '?');
            }
            for (const auto& section : loaded.sections) {
                report += "\n- ";
                report += section.name.empty() ? "<unnamed>" : section.name;
                report += " VA=0x";
                std::snprintf(address, sizeof(address), "%08X", section.virtualAddress);
                report += address;
                report += section.IsExecutable() ? " EXEC" : "";
                report += section.IsWritable() ? " WRITE" : "";
            }
            report += "\nKernel thunk VA: 0x";
            std::snprintf(address, sizeof(address), "%08X", loaded.metadata.kernelThunkAddress);
            report += address;
            ogx::xbox::KernelHle kernel;
            const auto kernelInstall = kernel.Install(loaded);
            if (kernelInstall.IsSuccess()) {
                report += "\nKernel import resolution: PASS";
                report += "\nImports: " + std::to_string(kernelInstall.importCount);
                report += "\nFunction imports: " + std::to_string(kernelInstall.functionCount);
                report += " (implemented " + std::to_string(kernelInstall.implementedFunctionCount);
                report += ", guarded unsupported " + std::to_string(kernelInstall.stubbedFunctionCount) + ")";
                report += "\nData imports: " + std::to_string(kernelInstall.dataCount);
                report += "\nMapped kernel data page: ";
                report += kernelInstall.dataBaseAddress == 0U ? "not needed" : "yes";
                for (const auto& import : kernel.Imports()) {
                    report += "\n  #" + std::to_string(import.ordinal) + " ";
                    report += import.name;
                    report += import.kind == ogx::xbox::KernelImportKind::Data ? " [DATA]" : " [FUNCTION]";
                    report += import.implemented ? " [implemented]" : " [unsupported trap]";
                }
            } else {
                report += "\nKernel import resolution: STOP | ";
                report += ogx::xbox::KernelHle::StatusName(kernelInstall.status);
                report += " | ";
                report += kernelInstall.message;
            }
            report += "\n\nThis is a temporary validation and thunk-resolution pass. The guest CPU is not started; XBE TLS/startup, unimplemented kernel services, paging/IDT, GPU, audio and game boot remain unavailable.";
        }
    } catch (const std::exception& error) {
        report = std::string("FAIL | XBE inspection exception: ") + error.what();
    } catch (...) {
        report = "FAIL | Unknown XBE inspection failure.";
    }
    env->ReleaseByteArrayElements(input, bytes, JNI_ABORT);
    return ToJavaString(env, report);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeGetVulkanDeviceInfo(JNIEnv* env, jclass) {
    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "OGX Mobile Capability Query";
    appInfo.apiVersion = VK_API_VERSION_1_0;

    const char* extensions[] = {
        VK_KHR_SURFACE_EXTENSION_NAME,
        VK_KHR_ANDROID_SURFACE_EXTENSION_NAME
    };
    VkInstanceCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    createInfo.pApplicationInfo = &appInfo;
    createInfo.enabledExtensionCount = 2;
    createInfo.ppEnabledExtensionNames = extensions;

    VkInstance instance = VK_NULL_HANDLE;
    VkResult createResult = vkCreateInstance(&createInfo, nullptr, &instance);
    if (createResult != VK_SUCCESS) {
        return ToJavaString(env, std::string("Vulkan loader detected, but vkCreateInstance failed: ")
                + std::to_string(static_cast<int>(createResult)));
    }

    uint32_t count = 0;
    VkResult result = vkEnumeratePhysicalDevices(instance, &count, nullptr);
    if (result != VK_SUCCESS || count == 0) {
        vkDestroyInstance(instance, nullptr);
        return ToJavaString(env, result == VK_SUCCESS
                ? "Vulkan instance created, but no physical device was enumerated."
                : "Vulkan physical device enumeration failed.");
    }

    std::vector<VkPhysicalDevice> devices(count);
    result = vkEnumeratePhysicalDevices(instance, &count, devices.data());
    if (result != VK_SUCCESS) {
        vkDestroyInstance(instance, nullptr);
        return ToJavaString(env, "Vulkan device list query failed.");
    }

    std::string report = "Vulkan physical devices: " + std::to_string(count);
    for (uint32_t i = 0; i < count; ++i) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(devices[i], &properties);
        report += "\n" + std::to_string(i + 1) + ". " + properties.deviceName
                + " | API " + std::to_string(VK_VERSION_MAJOR(properties.apiVersion))
                + "." + std::to_string(VK_VERSION_MINOR(properties.apiVersion));
    }
    vkDestroyInstance(instance, nullptr);
    return ToJavaString(env, report);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeRunCpuStringSelfTest(JNIEnv* env, jclass) {
    using ogx::cpu::x86::CpuState;
    using ogx::cpu::x86::GuestMemory;
    using ogx::cpu::x86::Gpr;
    using ogx::cpu::x86::Segment;
    using ogx::cpu::x86::StepStatus;
    using ogx::cpu::x86::X86Interpreter;

    try {
        GuestMemory memory(0x1000U, 0x3000U);
        // REP MOVSB copies three bytes from DS:ESI to ES:EDI, then HLT.
        constexpr std::array<uint8_t, 3> program = {0xF3U, 0xA4U, 0xF4U};
        constexpr std::array<uint8_t, 3> source = {0x12U, 0x34U, 0x56U};
        if (!memory.WriteBytes(0x1000U, program.data(), program.size())
                || !memory.WriteBytes(0x1200U, source.data(), source.size())) {
            return ToJavaString(env, "FAIL | Could not install string instruction self-test program/data.");
        }

        CpuState state;
        state.Reset(0x1000U, 0x3FF0U);
        state.segmentBases[static_cast<size_t>(Segment::Ds)] = 0x1000U;
        state.segmentBases[static_cast<size_t>(Segment::Es)] = 0x1000U;
        state.Reg(Gpr::Esi) = 0x200U;
        state.Reg(Gpr::Edi) = 0x400U;
        state.Reg(Gpr::Ecx) = 3U;

        X86Interpreter interpreter;
        const auto rep = interpreter.Step(state, memory);
        const auto hlt = interpreter.Step(state, memory);
        std::array<uint8_t, 3> destination{};
        const bool readDestination = memory.ReadBytes(0x1400U, destination.data(), destination.size());
        const bool passed = rep.status == StepStatus::Executed
                && hlt.status == StepStatus::Halted
                && state.halted
                && state.Reg(Gpr::Ecx) == 0U
                && state.Reg(Gpr::Esi) == 0x203U
                && state.Reg(Gpr::Edi) == 0x403U
                && readDestination
                && destination == source;
        return ToJavaString(env, passed
                ? "PASS | REP MOVSB copied 3 bytes through the native x86 interpreter; ECX=0."
                : "FAIL | REP MOVSB self-test returned an unexpected CPU or memory state.");
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | x86 string self-test exception: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown x86 string self-test failure.");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeRunCpuBitOpsSelfTest(JNIEnv* env, jclass) {
    using ogx::cpu::x86::CpuState;
    using ogx::cpu::x86::GuestMemory;
    using ogx::cpu::x86::Gpr;
    using ogx::cpu::x86::StepStatus;
    using ogx::cpu::x86::X86Interpreter;

    try {
        GuestMemory memory(0x1000U, 0x1000U);
        // MOV EAX,80h; MOV ECX,7; BTS EAX,ECX; BSF EBX,EAX; BSWAP EAX; HLT.
        constexpr std::array<uint8_t, 19> program = {
            0xB8U, 0x80U, 0x00U, 0x00U, 0x00U,
            0xB9U, 0x07U, 0x00U, 0x00U, 0x00U,
            0x0FU, 0xABU, 0xC8U,
            0x0FU, 0xBCU, 0xD8U,
            0x0FU, 0xC8U,
            0xF4U
        };
        if (!memory.WriteBytes(0x1000U, program.data(), program.size())) {
            return ToJavaString(env, "FAIL | Could not install Stage 3D bit-operation guest program.");
        }

        CpuState state;
        state.Reset(0x1000U, 0x1FF0U);
        X86Interpreter interpreter;
        StepStatus lastStatus = StepStatus::Executed;
        unsigned executed = 0U;
        for (; executed < 8U; ++executed) {
            const auto step = interpreter.Step(state, memory);
            lastStatus = step.status;
            if (step.status == StepStatus::Halted) break;
            if (step.status != StepStatus::Executed) {
                return ToJavaString(env, std::string("FAIL | Stage 3D guest program stopped: ") + step.message);
            }
        }
        const bool passed = lastStatus == StepStatus::Halted && state.halted
                && state.Reg(Gpr::Eax) == 0x80000000U
                && state.Reg(Gpr::Ebx) == 7U
                && state.TestFlag(ogx::cpu::x86::flag::Carry)
                && state.eip == 0x1013U;
        return ToJavaString(env, passed
                ? "PASS | BTS + BSF + BSWAP executed in native x86 interpreter. EAX=80000000h, EBX=7."
                : "FAIL | Stage 3D bit-operation program returned an unexpected CPU state.");
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | Stage 3D CPU self-test exception: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown Stage 3D CPU self-test failure.");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeRunCpuX87SelfTest(JNIEnv* env, jclass) {
    using ogx::cpu::x86::CpuState;
    using ogx::cpu::x86::GuestMemory;
    using ogx::cpu::x86::StepStatus;
    using ogx::cpu::x86::X86Interpreter;

    try {
        GuestMemory memory(0x1000U, 0x3000U);
        // FLD dword [2000h]; FADD dword [2004h]; FSTP dword [2008h]; HLT.
        constexpr std::array<uint8_t, 19> program = {
            0xD9U, 0x05U, 0x00U, 0x20U, 0x00U, 0x00U,
            0xD8U, 0x05U, 0x04U, 0x20U, 0x00U, 0x00U,
            0xD9U, 0x1DU, 0x08U, 0x20U, 0x00U, 0x00U,
            0xF4U
        };
        const uint32_t twoPointFive = std::bit_cast<uint32_t>(2.5F);
        const uint32_t onePointTwoFive = std::bit_cast<uint32_t>(1.25F);
        if (!memory.WriteBytes(0x1000U, program.data(), program.size())
                || !memory.Write32(0x2000U, twoPointFive)
                || !memory.Write32(0x2004U, onePointTwoFive)) {
            return ToJavaString(env, "FAIL | Could not install x87 self-test program or operands.");
        }

        CpuState state;
        state.Reset(0x1000U, 0x3FF0U);
        X86Interpreter interpreter;
        StepStatus last = StepStatus::Executed;
        for (unsigned i = 0; i < 4U; ++i) {
            const auto result = interpreter.Step(state, memory);
            last = result.status;
            if (result.status != StepStatus::Executed && result.status != StepStatus::Halted) {
                return ToJavaString(env, std::string("FAIL | x87 guest test stopped: ") + result.message);
            }
        }
        uint32_t storedBits = 0U;
        const bool readResult = memory.Read32(0x2008U, &storedBits);
        const uint32_t expectedBits = std::bit_cast<uint32_t>(3.75F);
        const bool passed = last == StepStatus::Halted && state.halted && readResult
                && storedBits == expectedBits && state.x87.top == 0U
                && state.x87.tagWord == 0xFFFFU;
        return ToJavaString(env, passed
                ? "PASS | x87 FLD + FADD + FSTP executed natively. 2.5 + 1.25 = 3.75; stack balanced."
                : "FAIL | x87 guest program returned an unexpected result or stack state.");
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | x87 self-test exception: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown x87 self-test failure.");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeRunCpuX87PrecisionSelfTest(JNIEnv* env, jclass) {
    using ogx::cpu::x86::CpuState;
    using ogx::cpu::x86::GuestMemory;
    using ogx::cpu::x86::StepStatus;
    using ogx::cpu::x86::X86Interpreter;

    try {
        GuestMemory memory(0x1000U, 0x3000U);
        // FLDCW PC=24/nearest; FLD1; FADD m32 [2004] with exact half-ULP;
        // FSTP m32 [2008]; HLT. Nearest-even must retain 1.0 and set PE.
        constexpr std::array<uint8_t, 21> program = {
            0xD9U, 0x2DU, 0x00U, 0x20U, 0x00U, 0x00U,
            0xD9U, 0xE8U,
            0xD8U, 0x05U, 0x04U, 0x20U, 0x00U, 0x00U,
            0xD9U, 0x1DU, 0x08U, 0x20U, 0x00U, 0x00U,
            0xF4U
        };
        const uint32_t halfwayUlp = std::bit_cast<uint32_t>(std::ldexp(1.0F, -24));
        if (!memory.WriteBytes(0x1000U, program.data(), program.size())
                || !memory.Write16(0x2000U, 0x007FU)
                || !memory.Write32(0x2004U, halfwayUlp)) {
            return ToJavaString(env, "FAIL | Could not install x87 precision test program or operands.");
        }

        CpuState state;
        state.Reset(0x1000U, 0x3FF0U);
        X86Interpreter interpreter;
        StepStatus last = StepStatus::Executed;
        for (unsigned i = 0; i < 5U; ++i) {
            const auto result = interpreter.Step(state, memory);
            last = result.status;
            if (result.status != StepStatus::Executed && result.status != StepStatus::Halted) {
                return ToJavaString(env, std::string("FAIL | x87 precision guest program stopped: ") + result.message);
            }
        }
        uint32_t storedBits = 0U;
        const bool readResult = memory.Read32(0x2008U, &storedBits);
        const bool passed = last == StepStatus::Halted && state.halted && readResult
                && storedBits == std::bit_cast<uint32_t>(1.0F)
                && (state.x87.statusWord & (1U << 5U)) != 0U
                && state.x87.top == 0U;
        return ToJavaString(env, passed
                ? std::string("PASS | x87 PC=24, round-nearest-even produced 1.0 from a halfway sum and set PE. ")
                        + ogx::cpu::x86::X87PrecisionModelSummary()
                : "FAIL | x87 precision guest program returned unexpected result, status or stack state.");
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | x87 precision self-test exception: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown x87 precision self-test failure.");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeRunStage4DGuestMemorySchedulerSelfTest(JNIEnv* env, jclass) {
    using ogx::cpu::x86::CpuState;
    using ogx::cpu::x86::Gpr;
    using ogx::cpu::x86::GuestAccessNone;
    using ogx::cpu::x86::GuestAccessReadWrite;
    using ogx::xbox::GuestAllocation;
    using ogx::xbox::GuestMemoryAllocator;
    using ogx::xbox::GuestThreadScheduler;

    try {
        ogx::cpu::x86::GuestMemory memory(0x10000U, 0x1000U);
        if (!memory.SetDefaultAccess(GuestAccessNone))
            return ToJavaString(env, "FAIL | Could not establish inaccessible guest-memory baseline.");
        GuestMemoryAllocator allocator(memory, 0x11000U, 0x8000U, 16U);
        GuestAllocation allocation;
        if (!allocator.IsValid() || !allocator.Allocate(0x1000U, 0x1000U, &allocation)
                || (allocation.address & 0xFFFU) != 0U
                || !memory.CheckAccess(allocation.address, allocation.reservedBytes, GuestAccessReadWrite)
                || memory.CheckAccess(allocation.address, 1U, ogx::cpu::x86::GuestAccessExecute)
                || !memory.Write32(allocation.address, 0x4F475844U)) {
            return ToJavaString(env, "FAIL | Guest pool allocation did not provide bounded RW/NX memory.");
        }
        if (!allocator.Free(allocation.address)
                || memory.CheckAccess(allocation.address, 1U, ogx::cpu::x86::GuestAccessRead)) {
            return ToJavaString(env, "FAIL | Freed guest page remained accessible or could not be released.");
        }

        GuestThreadScheduler scheduler(4U);
        CpuState mainCpu;
        mainCpu.Reset(0x1000U, 0x8FF0U);
        mainCpu.Reg(Gpr::Eax) = 0x1111U;
        if (!scheduler.InitializeMain(mainCpu, 0x8000U, 0x1000U))
            return ToJavaString(env, "FAIL | Could not initialize the guest main-thread context.");
        CpuState workerCpu;
        workerCpu.Reset(0x2000U, 0x9FF0U);
        workerCpu.Reg(Gpr::Ebx) = 0x2222U;
        uint32_t workerId = 0U;
        if (!scheduler.RegisterRunnable(workerCpu, 0x9000U, 0x1000U, &workerId)
                || !scheduler.Yield() || scheduler.CurrentInfo() == nullptr
                || scheduler.CurrentInfo()->id != workerId
                || scheduler.CurrentCpu()->Reg(Gpr::Ebx) != 0x2222U) {
            return ToJavaString(env, "FAIL | Cooperative guest context switch did not restore worker registers.");
        }
        scheduler.AccountInstructions(5U);
        const auto snapshot = scheduler.Snapshot();
        if (snapshot.size() != 2U || snapshot[1].instructionsExecuted != 5U
                || !scheduler.Yield() || scheduler.CurrentInfo()->id != 1U
                || scheduler.CurrentCpu()->Reg(Gpr::Eax) != 0x1111U) {
            return ToJavaString(env, "FAIL | Guest context snapshot or round-robin accounting mismatch.");
        }
        return ToJavaString(env,
                "PASS | Stage 4D historical smoke test: guest page permissions, RW/NX allocation, free-page revocation and cooperative CPU-context scheduling passed. Stage 4E adds separate dispatcher/thread/paging diagnostics; this JNI entry point tests Stage 4D only.");
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | Stage 4D self-test exception: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown Stage 4D guest-memory/scheduler self-test failure.");
    }
}


extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeRunStage4ESystemSelfTest(JNIEnv* env, jclass) {
    using ogx::cpu::x86::CpuState;
    using ogx::cpu::x86::Gpr;
    using ogx::cpu::x86::GuestAccessNone;
    using ogx::xbox::DispatcherObjectKind;
    using ogx::xbox::DispatcherWaitResult;
    using ogx::xbox::GuestAllocation;
    using ogx::xbox::GuestMemoryAllocator;
    using ogx::xbox::GuestPaging;
    using ogx::xbox::GuestPagingAccess;
    using ogx::xbox::GuestPagingContext;
    using ogx::xbox::GuestPagingStatus;
    using ogx::xbox::GuestThreadScheduler;
    using ogx::xbox::GuestVirtualAddressAllocator;
    using ogx::xbox::KernelDispatcher;

    try {
        ogx::cpu::x86::GuestMemory memory(0x10000U, 0x1000U);
        if (!memory.SetDefaultAccess(GuestAccessNone))
            return ToJavaString(env, "FAIL | Could not establish a protected guest-memory baseline.");
        GuestMemoryAllocator allocator(memory, 0x11000U, 0x80000U, 64U);
        if (!allocator.IsValid())
            return ToJavaString(env, "FAIL | Could not initialize bounded Stage 4E guest allocator.");

        GuestPaging paging(memory, allocator);
        uint32_t cr3 = 0U;
        if (!paging.CreateAddressSpace(&cr3) || !paging.ValidateCr3(cr3))
            return ToJavaString(env, "FAIL | Guest page-directory/CR3 creation failed.");
        GuestVirtualAddressAllocator virtualAllocator(memory, allocator, paging,
                cr3, 0x70000000U, 0x10000U);
        uint32_t linear = 0U, physical = 0U;
        if (!virtualAllocator.IsValid() || !virtualAllocator.Allocate(5000U, false, true, &linear)
                || paging.Translate(GuestPagingContext{cr3, 3U, true, true, false},
                    linear + 0x25U, GuestPagingAccess::Read, &physical) != GuestPagingStatus::Success
                || (physical & 0xFFFU) != 0x25U
                || paging.Translate(GuestPagingContext{cr3, 3U, true, true, false},
                    linear, GuestPagingAccess::Write, &physical) != GuestPagingStatus::ProtectionViolation
                || !virtualAllocator.Free(linear))
            return ToJavaString(env, "FAIL | 32-bit page walk, user/write protection or virtual free failed.");

        GuestAllocation mainStack, workerStack, eventStorage;
        if (!allocator.Allocate(0x4000U, 0x1000U, &mainStack)
                || !allocator.Allocate(0x4000U, 0x1000U, &workerStack)
                || !allocator.Allocate(32U, 16U, &eventStorage))
            return ToJavaString(env, "FAIL | Guest thread stacks/event object allocation failed.");
        CpuState mainCpu;
        mainCpu.Reset(0x1000U, mainStack.address + mainStack.reservedBytes - 0x10U);
        CpuState workerCpu;
        workerCpu.Reset(0x2000U, workerStack.address + workerStack.reservedBytes - 0x10U);
        GuestThreadScheduler scheduler(4U);
        uint32_t workerId = 0U;
        if (!scheduler.InitializeMain(mainCpu, mainStack.address, mainStack.reservedBytes)
                || !scheduler.RegisterRunnable(workerCpu, workerStack.address,
                    workerStack.reservedBytes, &workerId))
            return ToJavaString(env, "FAIL | Could not create guest thread contexts.");

        KernelDispatcher dispatcher(16U, 8U);
        if (!dispatcher.InitializeEvent(memory, eventStorage.address,
                DispatcherObjectKind::SynchronizationEvent, false)
                || dispatcher.WaitForSingleObject(memory, scheduler, eventStorage.address)
                    != DispatcherWaitResult::Blocked
                || scheduler.CurrentThreadId() != workerId)
            return ToJavaString(env, "FAIL | Dispatcher wait did not block the main guest thread.");
        int32_t previous = -1;
        if (!dispatcher.SetEvent(memory, scheduler, eventStorage.address, &previous)
                || previous != 0 || scheduler.Snapshot()[0].state != ogx::xbox::GuestThreadState::Runnable
                || scheduler.Snapshot()[0].waitObjectAddress != 0U
                || scheduler.Snapshot()[0].instructionsExecuted != 0U)
            return ToJavaString(env, "FAIL | Event signal did not wake the main guest thread.");

        return ToJavaString(env,
                "PASS | Stage 4E Android-native smoke test: bounded guest allocator, CR3/page-table walk, user write-protection, synchronization-event wait/wake and saved guest-thread context passed. This is a native diagnostic, not retail Xbox gameplay.");
    } catch (const std::exception& error) {
        return ToJavaString(env, std::string("FAIL | Stage 4E native self-test exception: ") + error.what());
    } catch (...) {
        return ToJavaString(env, "FAIL | Unknown Stage 4E native self-test failure.");
    }
}

extern "C" JNIEXPORT jint JNICALL
Java_com_ogx_mobile_NativeBridge_nativeSelfTest(JNIEnv*, jclass) {
    return sizeof(void*) == 8 ? 1 : 0;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeStartRenderer(
        JNIEnv* env, jclass, jobject surface, jobject javaAssetManager,
        jstring backendString, jint fpsLimit, jint internalWidth, jint internalHeight,
        jstring cacheDirectoryString, jboolean dynamicResolutionEnabled,
        jlong gpuMemoryBudgetBytes) {
    StopCurrentSession();

    if (surface == nullptr) return ToJavaString(env, "ERROR | Android Surface is null.");
    ANativeWindow* window = ANativeWindow_fromSurface(env, surface);
    if (window == nullptr) return ToJavaString(env, "ERROR | Could not acquire Android native window.");

    const char* backendChars = backendString != nullptr
            ? env->GetStringUTFChars(backendString, nullptr) : nullptr;
    std::string backend = backendChars != nullptr ? backendChars : "AUTO";
    if (backendChars != nullptr) env->ReleaseStringUTFChars(backendString, backendChars);

    const char* cacheChars = cacheDirectoryString != nullptr
            ? env->GetStringUTFChars(cacheDirectoryString, nullptr) : nullptr;
    const std::string cacheBaseDirectory = cacheChars != nullptr ? cacheChars : "";
    if (cacheChars != nullptr) env->ReleaseStringUTFChars(cacheDirectoryString, cacheChars);

    std::vector<uint32_t> vertexSpirv;
    std::vector<uint32_t> fragmentSpirv;
    std::string shaderError;
    AAssetManager* assetManager = javaAssetManager != nullptr
            ? AAssetManager_fromJava(env, javaAssetManager) : nullptr;
    const bool vertexLoaded = LoadSpirvAsset(assetManager,
            "shaders/triangle.vert.spv", &vertexSpirv, &shaderError);
    if (!vertexLoaded) {
        __android_log_print(ANDROID_LOG_WARN, kLogTag, "%s", shaderError.c_str());
    }
    std::string fragmentError;
    const bool fragmentLoaded = LoadSpirvAsset(assetManager,
            "shaders/triangle.frag.spv", &fragmentSpirv, &fragmentError);
    if (!fragmentLoaded) {
        __android_log_print(ANDROID_LOG_WARN, kLogTag, "%s", fragmentError.c_str());
    }
    if (!vertexLoaded || !fragmentLoaded) {
        vertexSpirv.clear();
        fragmentSpirv.clear();
        if (backend == "VULKAN") {
            ANativeWindow_release(window);
            return ToJavaString(env, "ERROR | Vulkan SPIR-V assets unavailable. Check Android Gradle shader compilation.");
        }
    }

    auto session = std::make_shared<RenderSession>();
    {
        std::lock_guard<std::mutex> lock(gSessionMutex);
        gSession = session;
    }
    SetSessionStatus(session, "STARTING | Requested backend: " + backend);

    ogx::graphics::RendererConfig config;
    config.fpsLimit = fpsLimit >= 15 && fpsLimit <= 120 ? fpsLimit : 30;
    config.internalWidth = internalWidth >= 320 && internalWidth <= 3840 ? internalWidth : 924;
    config.internalHeight = internalHeight >= 180 && internalHeight <= 2160 ? internalHeight : 520;
    config.enableFramePacing = true;
    config.dynamicResolutionEnabled = dynamicResolutionEnabled == JNI_TRUE;
    constexpr jlong kMinimumGpuBudget = 8LL * 1024LL * 1024LL;
    constexpr jlong kMaximumGpuBudget = 256LL * 1024LL * 1024LL;
    const jlong requestedBudget = gpuMemoryBudgetBytes > 0 ? gpuMemoryBudgetBytes
            : 64LL * 1024LL * 1024LL;
    config.gpuMemoryBudgetBytes = static_cast<size_t>(std::clamp(
            requestedBudget, kMinimumGpuBudget, kMaximumGpuBudget));
    config.cacheDirectory = cacheBaseDirectory;

    try {
        session->worker = std::thread([session, window, backend, config,
                vertex = std::move(vertexSpirv), fragment = std::move(fragmentSpirv)]() mutable {
        const auto shouldStop = [session]() {
            return session->stopRequested.load(std::memory_order_acquire);
        };
        std::string latestRendererStatus;
        const auto status = [session, &latestRendererStatus](const std::string& value) {
            latestRendererStatus = value;
            SetSessionStatus(session, value);
        };

        bool completed = false;
        bool usedVulkan = false;
        if (backend == "OPENGL ES" || backend == "OPENGL_ES" || backend == "GLES") {
            ogx::graphics::OpenGLESRenderer renderer;
            completed = renderer.Run(window, config, vertex, fragment, shouldStop, status);
        } else {
            ogx::graphics::VulkanRenderer renderer;
            usedVulkan = true;
            completed = renderer.Run(window, config, vertex, fragment, shouldStop, status);
            if (!completed && !shouldStop() && backend != "VULKAN") {
                status("Vulkan unavailable on this surface/driver. Trying OpenGL ES 3.x fallback…");
                ogx::graphics::OpenGLESRenderer fallback;
                completed = fallback.Run(window, config, vertex, fragment, shouldStop, status);
                usedVulkan = false;
            }
        }

        if (shouldStop()) {
            status("STOPPED | Native renderer shut down cleanly.");
        } else if (!completed) {
            const std::string detail = latestRendererStatus.empty()
                    ? (usedVulkan ? "Vulkan renderer failed." : "OpenGL ES renderer failed.")
                    : latestRendererStatus;
            status("ERROR | " + detail);
        }
        ANativeWindow_release(window);
        });
    } catch (const std::exception& error) {
        ANativeWindow_release(window);
        {
            std::lock_guard<std::mutex> lock(gSessionMutex);
            if (gSession == session) gSession.reset();
        }
        const std::string message = std::string("ERROR | Could not create renderer thread: ") + error.what();
        SetLastStatus(message);
        return ToJavaString(env, message);
    }

    return ToJavaString(env, "STARTED | Native render worker launched.");
}

extern "C" JNIEXPORT void JNICALL
Java_com_ogx_mobile_NativeBridge_nativeStopRenderer(JNIEnv*, jclass) {
    StopCurrentSession();
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ogx_mobile_NativeBridge_nativeGetRendererStatus(JNIEnv* env, jclass) {
    std::shared_ptr<RenderSession> session;
    {
        std::lock_guard<std::mutex> lock(gSessionMutex);
        session = gSession;
    }
    if (session) {
        std::lock_guard<std::mutex> lock(session->statusMutex);
        return ToJavaString(env, session->status);
    }
    std::lock_guard<std::mutex> lock(gLastStatusMutex);
    return ToJavaString(env, gLastStatus);
}
