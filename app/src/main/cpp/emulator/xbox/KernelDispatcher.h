#pragma once

#include "GuestThreadScheduler.h"
#include "../cpu/x86/GuestMemory.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>

namespace ogx::xbox {

enum class DispatcherObjectKind : uint8_t {
    NotificationEvent = 0U,
    SynchronizationEvent = 1U,
    Mutant = 2U,
    Semaphore = 5U
};

enum class DispatcherWaitResult : uint8_t {
    Acquired,
    AbandonedAcquired,
    Blocked,
    InvalidObject,
    InvalidParameter,
    ResourceLimit,
    NotOwner
};

struct DispatcherObjectSnapshot {
    uint32_t guestAddress = 0U;
    DispatcherObjectKind kind = DispatcherObjectKind::NotificationEvent;
    int32_t signalState = 0;
    int32_t limit = 0;
    uint32_t ownerThreadId = 0U;
    uint32_t recursion = 0U;
    size_t waiters = 0U;
};

/**
 * Deterministic single-vCPU Xbox dispatcher-object model.
 * Guest object storage is validated and receives a compact dispatcher header
 * mirror; object ownership/wait queues are kept in bounded emulator metadata.
 * This is not a byte-for-byte full Xbox KOBJECT implementation.
 */
class KernelDispatcher final {
public:
    explicit KernelDispatcher(size_t maximumObjects = 128U,
                              size_t maximumWaitersPerObject = 32U) noexcept;

    bool InitializeEvent(ogx::cpu::x86::GuestMemory& memory, uint32_t address,
                         DispatcherObjectKind type, bool initialState) noexcept;
    bool InitializeSemaphore(ogx::cpu::x86::GuestMemory& memory, uint32_t address,
                             int32_t initialCount, int32_t limit) noexcept;
    bool InitializeMutant(ogx::cpu::x86::GuestMemory& memory, uint32_t address,
                          uint32_t ownerThreadId, bool initialOwner) noexcept;

    bool SetEvent(ogx::cpu::x86::GuestMemory& memory, GuestThreadScheduler& scheduler,
                  uint32_t address, int32_t* previousState) noexcept;
    bool ResetEvent(ogx::cpu::x86::GuestMemory& memory, uint32_t address,
                    int32_t* previousState) noexcept;
    bool ReleaseSemaphore(ogx::cpu::x86::GuestMemory& memory, GuestThreadScheduler& scheduler,
                          uint32_t address, int32_t adjustment,
                          int32_t* previousCount) noexcept;
    bool ReleaseMutant(ogx::cpu::x86::GuestMemory& memory, GuestThreadScheduler& scheduler,
                       uint32_t address, uint32_t currentThreadId,
                       bool abandoned, int32_t* previousSignalState) noexcept;
    DispatcherWaitResult WaitForSingleObject(ogx::cpu::x86::GuestMemory& memory,
                                             GuestThreadScheduler& scheduler,
                                             uint32_t address) noexcept;
    void OnThreadTerminated(ogx::cpu::x86::GuestMemory& memory,
                            GuestThreadScheduler& scheduler, uint32_t threadId) noexcept;

    bool IsInitialized(uint32_t address) const noexcept;
    bool Snapshot(uint32_t address, DispatcherObjectSnapshot* output) const noexcept;
    size_t ObjectCount() const noexcept { return objects_.size(); }

private:
    struct Object {
        DispatcherObjectKind kind = DispatcherObjectKind::NotificationEvent;
        int32_t signalState = 0;
        int32_t limit = 0;
        uint32_t ownerThreadId = 0U;
        uint32_t recursion = 0U;
        bool abandoned = false;
        std::deque<uint32_t> waiters;
    };

    bool ValidateStorage(const ogx::cpu::x86::GuestMemory& memory,
                         uint32_t address, size_t bytes) const noexcept;
    bool WriteHeader(ogx::cpu::x86::GuestMemory& memory,
                     uint32_t address, const Object& object) const noexcept;
    bool CanInitialize(uint32_t address, size_t bytes) const noexcept;
    void WakeEligible(ogx::cpu::x86::GuestMemory& memory,
                      GuestThreadScheduler& scheduler, uint32_t address,
                      Object& object) noexcept;

    size_t maximumObjects_ = 128U;
    size_t maximumWaitersPerObject_ = 32U;
    std::map<uint32_t, Object> objects_;
};

}  // namespace ogx::xbox
