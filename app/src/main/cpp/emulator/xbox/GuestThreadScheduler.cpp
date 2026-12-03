#include "GuestThreadScheduler.h"

#include <algorithm>
#include <limits>

namespace ogx::xbox {

GuestThreadScheduler::GuestThreadScheduler(size_t maximumThreads)
    : maximumThreads_(std::clamp<size_t>(maximumThreads, 1U, 32U)) {
    // CPU contexts are handed to the interpreter by pointer/reference. Reserve
    // the complete bounded thread capacity up front so registering a child
    // thread from inside a kernel HLE call cannot reallocate the vector and
    // invalidate the active CpuState reference.
    threads_.reserve(maximumThreads_);
}

void GuestThreadScheduler::Reset() noexcept {
    threads_.clear();
    currentIndex_ = static_cast<size_t>(-1);
    nextThreadId_ = 1U;
}

bool GuestThreadScheduler::InitializeMain(const ogx::cpu::x86::CpuState& cpu,
        uint32_t stackBase, uint32_t stackBytes) noexcept {
    threads_.clear();
    currentIndex_ = static_cast<size_t>(-1);
    nextThreadId_ = 1U;
    uint64_t stackEnd = static_cast<uint64_t>(stackBase) + stackBytes;
    if (stackBase == 0U || stackBytes < 4096U || stackEnd > (1ULL << 32U)
            || cpu.Reg(ogx::cpu::x86::Gpr::Esp) < stackBase
            || cpu.Reg(ogx::cpu::x86::Gpr::Esp) > stackEnd) return false;
    try {
        ThreadContext mainThread;
        mainThread.info.id = nextThreadId_++;
        mainThread.info.stackBase = stackBase;
        mainThread.info.stackBytes = stackBytes;
        mainThread.info.state = GuestThreadState::Runnable;
        mainThread.cpu = cpu;
        threads_.push_back(std::move(mainThread));
        currentIndex_ = 0U;
        return true;
    } catch (...) {
        threads_.clear();
        return false;
    }
}

bool GuestThreadScheduler::RegisterRunnable(const ogx::cpu::x86::CpuState& cpu,
        uint32_t stackBase, uint32_t stackBytes, uint32_t* threadId) noexcept {
    if (threadId == nullptr || ActiveThreadCount() >= maximumThreads_) return false;
    const uint64_t stackEnd = static_cast<uint64_t>(stackBase) + stackBytes;
    if (stackBase == 0U || stackBytes < 4096U || stackEnd > (1ULL << 32U)
            || cpu.Reg(ogx::cpu::x86::Gpr::Esp) < stackBase
            || cpu.Reg(ogx::cpu::x86::Gpr::Esp) > stackEnd
            || nextThreadId_ == 0U || nextThreadId_ == std::numeric_limits<uint32_t>::max()) return false;
    try {
        ThreadContext context;
        context.info.id = nextThreadId_++;
        context.info.stackBase = stackBase;
        context.info.stackBytes = stackBytes;
        context.info.state = GuestThreadState::Runnable;
        context.cpu = cpu;
        const auto reusable = std::find_if(threads_.begin(), threads_.end(),
                [](const ThreadContext& thread) {
                    return thread.info.state == GuestThreadState::Terminated;
                });
        if (reusable != threads_.end()) {
            // Reuse only a terminated slot. The active interpreter context is
            // always Runnable or Blocked, so its CpuState address remains stable.
            *reusable = std::move(context);
            *threadId = reusable->info.id;
            if (currentIndex_ >= threads_.size())
                currentIndex_ = static_cast<size_t>(reusable - threads_.begin());
            return true;
        }
        if (threads_.size() >= maximumThreads_) return false;
        threads_.push_back(std::move(context));
        *threadId = threads_.back().info.id;
        if (currentIndex_ == static_cast<size_t>(-1)) currentIndex_ = threads_.size() - 1U;
        return true;
    } catch (...) {
        return false;
    }
}

ogx::cpu::x86::CpuState* GuestThreadScheduler::CurrentCpu() noexcept {
    if (currentIndex_ >= threads_.size()
            || threads_[currentIndex_].info.state != GuestThreadState::Runnable) return nullptr;
    return &threads_[currentIndex_].cpu;
}

const ogx::cpu::x86::CpuState* GuestThreadScheduler::CurrentCpu() const noexcept {
    if (currentIndex_ >= threads_.size()
            || threads_[currentIndex_].info.state != GuestThreadState::Runnable) return nullptr;
    return &threads_[currentIndex_].cpu;
}

const GuestThreadInfo* GuestThreadScheduler::CurrentInfo() const noexcept {
    if (currentIndex_ >= threads_.size()
            || threads_[currentIndex_].info.state != GuestThreadState::Runnable) return nullptr;
    return &threads_[currentIndex_].info;
}

bool GuestThreadScheduler::SelectNextRunnable(size_t startAfter) noexcept {
    if (threads_.empty()) { currentIndex_ = static_cast<size_t>(-1); return false; }
    for (size_t step = 1U; step <= threads_.size(); ++step) {
        const size_t index = (startAfter + step) % threads_.size();
        if (threads_[index].info.state == GuestThreadState::Runnable) {
            currentIndex_ = index;
            return true;
        }
    }
    currentIndex_ = static_cast<size_t>(-1);
    return false;
}

bool GuestThreadScheduler::Yield() noexcept {
    if (currentIndex_ >= threads_.size()) return SelectNextRunnable(threads_.size() - 1U);
    return SelectNextRunnable(currentIndex_);
}

bool GuestThreadScheduler::BlockCurrent(uint32_t waitObjectAddress) noexcept {
    if (currentIndex_ >= threads_.size()) return false;
    const size_t blocked = currentIndex_;
    threads_[blocked].info.waitObjectAddress = waitObjectAddress;
    threads_[blocked].info.state = GuestThreadState::Blocked;
    (void)SelectNextRunnable(blocked);
    return true;
}

bool GuestThreadScheduler::Unblock(uint32_t threadId) noexcept {
    return UnblockWithResult(threadId, 0U);
}

bool GuestThreadScheduler::UnblockWithResult(uint32_t threadId, uint32_t result) noexcept {
    const auto found = std::find_if(threads_.begin(), threads_.end(),
            [threadId](const ThreadContext& thread) { return thread.info.id == threadId; });
    if (found == threads_.end() || found->info.state != GuestThreadState::Blocked) return false;
    found->info.state = GuestThreadState::Runnable;
    found->info.waitObjectAddress = 0U;
    found->cpu.Reg(ogx::cpu::x86::Gpr::Eax) = result;
    if (currentIndex_ >= threads_.size())
        currentIndex_ = static_cast<size_t>(found - threads_.begin());
    return true;
}

uint32_t GuestThreadScheduler::CurrentThreadId() const noexcept {
    return currentIndex_ < threads_.size()
            && threads_[currentIndex_].info.state == GuestThreadState::Runnable
            ? threads_[currentIndex_].info.id : 0U;
}

void GuestThreadScheduler::AccountInstructions(uint64_t count) noexcept {
    if (currentIndex_ >= threads_.size()
            || threads_[currentIndex_].info.state != GuestThreadState::Runnable) return;
    uint64_t& total = threads_[currentIndex_].info.instructionsExecuted;
    total = count > std::numeric_limits<uint64_t>::max() - total
            ? std::numeric_limits<uint64_t>::max() : total + count;
}

bool GuestThreadScheduler::TerminateCurrent(uint32_t exitStatus) noexcept {
    if (currentIndex_ >= threads_.size()) return false;
    const size_t terminated = currentIndex_;
    threads_[terminated].info.exitStatus = exitStatus;
    threads_[terminated].info.waitObjectAddress = 0U;
    threads_[terminated].info.state = GuestThreadState::Terminated;
    (void)SelectNextRunnable(terminated);
    return true;
}

bool GuestThreadScheduler::TerminateThread(uint32_t threadId, uint32_t exitStatus) noexcept {
    const auto found = std::find_if(threads_.begin(), threads_.end(),
            [threadId](const ThreadContext& thread) { return thread.info.id == threadId; });
    if (found == threads_.end() || found->info.state == GuestThreadState::Terminated) return false;
    const size_t index = static_cast<size_t>(found - threads_.begin());
    found->info.exitStatus = exitStatus;
    found->info.waitObjectAddress = 0U;
    found->info.state = GuestThreadState::Terminated;
    if (index == currentIndex_) (void)SelectNextRunnable(index);
    return true;
}

bool GuestThreadScheduler::HasRunnable() const noexcept {
    return std::any_of(threads_.begin(), threads_.end(), [](const ThreadContext& thread) {
        return thread.info.state == GuestThreadState::Runnable;
    });
}

size_t GuestThreadScheduler::RunnableCount() const noexcept {
    return static_cast<size_t>(std::count_if(threads_.begin(), threads_.end(),
            [](const ThreadContext& thread) { return thread.info.state == GuestThreadState::Runnable; }));
}

size_t GuestThreadScheduler::ActiveThreadCount() const noexcept {
    return static_cast<size_t>(std::count_if(threads_.begin(), threads_.end(),
            [](const ThreadContext& thread) {
                return thread.info.state != GuestThreadState::Terminated;
            }));
}

std::vector<GuestThreadInfo> GuestThreadScheduler::Snapshot() const {
    std::vector<GuestThreadInfo> snapshot;
    snapshot.reserve(threads_.size());
    for (const ThreadContext& thread : threads_) snapshot.push_back(thread.info);
    return snapshot;
}

}  // namespace ogx::xbox
