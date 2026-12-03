#pragma once

#include "../cpu/x86/CpuState.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ogx::xbox {

enum class GuestThreadState : uint8_t { Runnable, Blocked, Terminated };

struct GuestThreadInfo {
    uint32_t id = 0U;
    uint32_t stackBase = 0U;
    uint32_t stackBytes = 0U;
    GuestThreadState state = GuestThreadState::Runnable;
    uint64_t instructionsExecuted = 0U;
    uint32_t waitObjectAddress = 0U;
    uint32_t exitStatus = 0U;
};

/** Deterministic cooperative scheduler for saved x86 guest CPU contexts.
 *  The maximum thread count is clamped to 1..32 and reserved at construction
 *  so CpuState pointers remain stable while bounded thread creation runs inside
 *  a kernel HLE dispatch. Xbox thread/dispatcher compatibility remains partial.
 */
class GuestThreadScheduler final {
public:
    explicit GuestThreadScheduler(size_t maximumThreads = 8U);

    void Reset() noexcept;
    bool InitializeMain(const ogx::cpu::x86::CpuState& cpu,
                        uint32_t stackBase, uint32_t stackBytes) noexcept;
    bool RegisterRunnable(const ogx::cpu::x86::CpuState& cpu,
                          uint32_t stackBase, uint32_t stackBytes,
                          uint32_t* threadId) noexcept;
    ogx::cpu::x86::CpuState* CurrentCpu() noexcept;
    const ogx::cpu::x86::CpuState* CurrentCpu() const noexcept;
    const GuestThreadInfo* CurrentInfo() const noexcept;
    bool Yield() noexcept;
    bool BlockCurrent(uint32_t waitObjectAddress = 0U) noexcept;
    bool Unblock(uint32_t threadId) noexcept;
    bool UnblockWithResult(uint32_t threadId, uint32_t result) noexcept;
    bool TerminateCurrent(uint32_t exitStatus = 0U) noexcept;
    bool TerminateThread(uint32_t threadId, uint32_t exitStatus = 0U) noexcept;
    uint32_t CurrentThreadId() const noexcept;
    void AccountInstructions(uint64_t count) noexcept;
    bool HasRunnable() const noexcept;
    size_t RunnableCount() const noexcept;
    size_t ThreadCount() const noexcept { return threads_.size(); }
    size_t ActiveThreadCount() const noexcept;
    size_t MaximumThreads() const noexcept { return maximumThreads_; }
    std::vector<GuestThreadInfo> Snapshot() const;

private:
    struct ThreadContext {
        GuestThreadInfo info;
        ogx::cpu::x86::CpuState cpu;
    };
    bool SelectNextRunnable(size_t startAfter) noexcept;

    size_t maximumThreads_ = 8U;
    size_t currentIndex_ = static_cast<size_t>(-1);
    uint32_t nextThreadId_ = 1U;
    std::vector<ThreadContext> threads_;
};

}  // namespace ogx::xbox
