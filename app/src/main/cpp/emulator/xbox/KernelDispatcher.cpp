#include "KernelDispatcher.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace ogx::xbox {
using ogx::cpu::x86::GuestMemory;

namespace {
constexpr size_t kDispatcherHeaderBytes = 16U;
constexpr size_t kMutantObjectBytes = 32U;
constexpr uint32_t kStatusSuccess = 0U;

size_t DispatcherObjectStorageBytes(DispatcherObjectKind kind) noexcept {
    switch (kind) {
        case DispatcherObjectKind::NotificationEvent:
        case DispatcherObjectKind::SynchronizationEvent: return kDispatcherHeaderBytes;
        case DispatcherObjectKind::Semaphore: return kDispatcherHeaderBytes + 4U;
        case DispatcherObjectKind::Mutant: return kMutantObjectBytes;
    }
    return kDispatcherHeaderBytes;
}

uint8_t DispatcherObjectSizeUnits(DispatcherObjectKind kind) noexcept {
    switch (kind) {
        case DispatcherObjectKind::NotificationEvent:
        case DispatcherObjectKind::SynchronizationEvent: return 4U;
        case DispatcherObjectKind::Semaphore: return 5U;
        case DispatcherObjectKind::Mutant: return 8U;
    }
    return 4U;
}
}

KernelDispatcher::KernelDispatcher(size_t maximumObjects,
        size_t maximumWaitersPerObject) noexcept
    : maximumObjects_(std::clamp<size_t>(maximumObjects, 1U, 512U)),
      maximumWaitersPerObject_(std::clamp<size_t>(maximumWaitersPerObject, 1U, 128U)) {}

bool KernelDispatcher::ValidateStorage(const GuestMemory& memory, uint32_t address,
        size_t bytes) const noexcept {
    return address != 0U && (address & 3U) == 0U && memory.Contains(address, bytes)
            && memory.CheckAccess(address, bytes, ogx::cpu::x86::GuestAccessReadWrite);
}

bool KernelDispatcher::CanInitialize(uint32_t address, size_t bytes) const noexcept {
    const uint64_t newStart = address;
    const uint64_t newEnd = newStart + bytes;
    for (const auto& entry : objects_) {
        const uint64_t existingStart = entry.first;
        const uint64_t existingEnd = existingStart
                + DispatcherObjectStorageBytes(entry.second.kind);
        if (newStart < existingEnd && existingStart < newEnd) return false;
    }
    return true;
}

bool KernelDispatcher::WriteHeader(GuestMemory& memory, uint32_t address,
        const Object& object) const noexcept {
    // DISPATCHER_HEADER byte layout is Type, Absolute, Size, Inserted,
    // SignalState, followed by LIST_ENTRY Flink/Blink. Size is in ULONG units.
    return memory.Write8(address, static_cast<uint8_t>(object.kind))
            && memory.Write8(address + 1U, 0U)
            && memory.Write8(address + 2U, DispatcherObjectSizeUnits(object.kind))
            && memory.Write8(address + 3U, 0U)
            && memory.Write32(address + 4U, static_cast<uint32_t>(object.signalState))
            && memory.Write32(address + 8U, address + 8U)
            && memory.Write32(address + 12U, address + 8U);
}

bool KernelDispatcher::InitializeEvent(GuestMemory& memory, uint32_t address,
        DispatcherObjectKind type, bool initialState) noexcept {
    if ((type != DispatcherObjectKind::NotificationEvent
            && type != DispatcherObjectKind::SynchronizationEvent)
            || !ValidateStorage(memory, address, kDispatcherHeaderBytes)
            || objects_.size() >= maximumObjects_
            || !CanInitialize(address, kDispatcherHeaderBytes)) return false;
    Object object;
    object.kind = type;
    object.signalState = initialState ? 1 : 0;
    try {
        objects_[address] = std::move(object);
    } catch (...) {
        return false;
    }
    return WriteHeader(memory, address, objects_.at(address));
}

bool KernelDispatcher::InitializeSemaphore(GuestMemory& memory, uint32_t address,
        int32_t initialCount, int32_t limit) noexcept {
    if (limit <= 0 || initialCount < 0 || initialCount > limit
            || !ValidateStorage(memory, address, kDispatcherHeaderBytes + 4U)
            || objects_.size() >= maximumObjects_
            || !CanInitialize(address, kDispatcherHeaderBytes + 4U)) return false;
    Object object;
    object.kind = DispatcherObjectKind::Semaphore;
    object.signalState = initialCount;
    object.limit = limit;
    try {
        objects_[address] = std::move(object);
    } catch (...) {
        return false;
    }
    return WriteHeader(memory, address, objects_.at(address))
            && memory.Write32(address + 16U, static_cast<uint32_t>(limit));
}

bool KernelDispatcher::InitializeMutant(GuestMemory& memory, uint32_t address,
        uint32_t ownerThreadId, bool initialOwner) noexcept {
    if ((initialOwner && ownerThreadId == 0U)
            || !ValidateStorage(memory, address, kMutantObjectBytes)
            || objects_.size() >= maximumObjects_
            || !CanInitialize(address, kMutantObjectBytes)) return false;
    Object object;
    object.kind = DispatcherObjectKind::Mutant;
    object.signalState = initialOwner ? 0 : 1;
    object.ownerThreadId = initialOwner ? ownerThreadId : 0U;
    object.recursion = initialOwner ? 1U : 0U;
    try {
        objects_[address] = std::move(object);
    } catch (...) {
        return false;
    }
    // The kernel keeps ownership/recursion in the host side table. The guest
    // layout gets a self-linked mutant list, a null OwnerThread pointer (the
    // guest KTHREAD object model is not implemented yet), and Abandoned=FALSE.
    return WriteHeader(memory, address, objects_.at(address))
            && memory.Write32(address + 16U, address + 16U)
            && memory.Write32(address + 20U, address + 16U)
            && memory.Write32(address + 24U, 0U)
            && memory.Write8(address + 28U, 0U);
}

void KernelDispatcher::WakeEligible(GuestMemory& memory,
        GuestThreadScheduler& scheduler, uint32_t address, Object& object) noexcept {
    auto wakeOne = [&](uint32_t result, uint32_t* wokenThreadId) -> bool {
        while (!object.waiters.empty()) {
            const uint32_t threadId = object.waiters.front();
            object.waiters.pop_front();
            if (scheduler.UnblockWithResult(threadId, result)) {
                if (wokenThreadId != nullptr) *wokenThreadId = threadId;
                return true;
            }
        }
        return false;
    };

    switch (object.kind) {
        case DispatcherObjectKind::NotificationEvent:
            if (object.signalState != 0) {
                while (wakeOne(kStatusSuccess, nullptr)) {}
            }
            break;
        case DispatcherObjectKind::SynchronizationEvent:
            if (object.signalState != 0 && wakeOne(kStatusSuccess, nullptr)) object.signalState = 0;
            break;
        case DispatcherObjectKind::Semaphore:
            while (object.signalState > 0 && wakeOne(kStatusSuccess, nullptr)) --object.signalState;
            break;
        case DispatcherObjectKind::Mutant: {
            if (object.ownerThreadId == 0U) {
                uint32_t wokenThreadId = 0U;
                const uint32_t wakeStatus = object.abandoned ? 0x00000080U : kStatusSuccess;
                if (wakeOne(wakeStatus, &wokenThreadId)) {
                    object.ownerThreadId = wokenThreadId;
                    object.recursion = 1U;
                    object.signalState = 0;
                    object.abandoned = false;
                }
            }
            break;
        }
    }
    (void)WriteHeader(memory, address, object);
    if (object.kind == DispatcherObjectKind::Mutant) {
        (void)memory.Write8(address + 28U, object.abandoned ? 1U : 0U);
    } else if (object.kind == DispatcherObjectKind::Semaphore) {
        (void)memory.Write32(address + 16U, static_cast<uint32_t>(object.limit));
    }
}

bool KernelDispatcher::SetEvent(GuestMemory& memory, GuestThreadScheduler& scheduler,
        uint32_t address, int32_t* previousState) noexcept {
    auto found = objects_.find(address);
    if (found == objects_.end() || (found->second.kind != DispatcherObjectKind::NotificationEvent
            && found->second.kind != DispatcherObjectKind::SynchronizationEvent)
            || !ValidateStorage(memory, address, kDispatcherHeaderBytes)) return false;
    if (previousState != nullptr) *previousState = found->second.signalState;
    found->second.signalState = 1;
    WakeEligible(memory, scheduler, address, found->second);
    return true;
}

bool KernelDispatcher::ResetEvent(GuestMemory& memory, uint32_t address,
        int32_t* previousState) noexcept {
    auto found = objects_.find(address);
    if (found == objects_.end() || (found->second.kind != DispatcherObjectKind::NotificationEvent
            && found->second.kind != DispatcherObjectKind::SynchronizationEvent)
            || !ValidateStorage(memory, address, kDispatcherHeaderBytes)) return false;
    if (previousState != nullptr) *previousState = found->second.signalState;
    found->second.signalState = 0;
    return WriteHeader(memory, address, found->second);
}

bool KernelDispatcher::ReleaseSemaphore(GuestMemory& memory, GuestThreadScheduler& scheduler,
        uint32_t address, int32_t adjustment, int32_t* previousCount) noexcept {
    auto found = objects_.find(address);
    if (found == objects_.end() || found->second.kind != DispatcherObjectKind::Semaphore
            || !ValidateStorage(memory, address, kDispatcherHeaderBytes + 4U)
            || adjustment <= 0 || adjustment > found->second.limit
            || found->second.signalState > found->second.limit - adjustment)
        return false;
    if (previousCount != nullptr) *previousCount = found->second.signalState;
    found->second.signalState += adjustment;
    WakeEligible(memory, scheduler, address, found->second);
    return true;
}

bool KernelDispatcher::ReleaseMutant(GuestMemory& memory, GuestThreadScheduler& scheduler,
        uint32_t address, uint32_t currentThreadId, bool abandoned,
        int32_t* previousSignalState) noexcept {
    auto found = objects_.find(address);
    if (found == objects_.end() || found->second.kind != DispatcherObjectKind::Mutant
            || !ValidateStorage(memory, address, kMutantObjectBytes)
            || currentThreadId == 0U || found->second.ownerThreadId != currentThreadId
            || found->second.recursion == 0U) return false;
    Object& object = found->second;
    if (previousSignalState != nullptr) *previousSignalState = object.signalState;
    if (object.recursion > 1U) {
        --object.recursion;
    } else {
        object.recursion = 0U;
        object.ownerThreadId = 0U;
        object.signalState = 1;
        object.abandoned = abandoned;
        WakeEligible(memory, scheduler, address, object);
    }
    return WriteHeader(memory, address, object)
            && memory.Write8(address + 28U, object.abandoned ? 1U : 0U);
}

DispatcherWaitResult KernelDispatcher::WaitForSingleObject(GuestMemory& memory,
        GuestThreadScheduler& scheduler, uint32_t address) noexcept {
    auto found = objects_.find(address);
    const GuestThreadInfo* current = scheduler.CurrentInfo();
    if (found == objects_.end() || current == nullptr
            || !ValidateStorage(memory, address, kDispatcherHeaderBytes)) return DispatcherWaitResult::InvalidObject;
    Object& object = found->second;
    const uint32_t threadId = current->id;

    switch (object.kind) {
        case DispatcherObjectKind::NotificationEvent:
            if (object.signalState != 0) return DispatcherWaitResult::Acquired;
            break;
        case DispatcherObjectKind::SynchronizationEvent:
            if (object.signalState != 0) {
                object.signalState = 0;
                return WriteHeader(memory, address, object)
                        ? DispatcherWaitResult::Acquired : DispatcherWaitResult::InvalidObject;
            }
            break;
        case DispatcherObjectKind::Semaphore:
            if (object.signalState > 0) {
                --object.signalState;
                return WriteHeader(memory, address, object)
                        ? DispatcherWaitResult::Acquired : DispatcherWaitResult::InvalidObject;
            }
            break;
        case DispatcherObjectKind::Mutant:
            if (!ValidateStorage(memory, address, kMutantObjectBytes))
                return DispatcherWaitResult::InvalidObject;
            if (object.ownerThreadId == 0U) {
                const bool wasAbandoned = object.abandoned;
                object.ownerThreadId = threadId;
                object.recursion = 1U;
                object.signalState = 0;
                object.abandoned = false;
                if (!WriteHeader(memory, address, object)
                        || !memory.Write8(address + 28U, object.abandoned ? 1U : 0U))
                    return DispatcherWaitResult::InvalidObject;
                return wasAbandoned ? DispatcherWaitResult::AbandonedAcquired
                        : DispatcherWaitResult::Acquired;
            }
            if (object.ownerThreadId == threadId) {
                if (object.recursion == std::numeric_limits<uint32_t>::max())
                    return DispatcherWaitResult::InvalidParameter;
                ++object.recursion;
                return DispatcherWaitResult::Acquired;
            }
            break;
    }

    if (object.waiters.size() >= maximumWaitersPerObject_
            || std::find(object.waiters.begin(), object.waiters.end(), threadId) != object.waiters.end())
        return DispatcherWaitResult::ResourceLimit;
    try {
        object.waiters.push_back(threadId);
    } catch (...) {
        return DispatcherWaitResult::ResourceLimit;
    }
    if (!scheduler.BlockCurrent(address)) {
        object.waiters.pop_back();
        return DispatcherWaitResult::InvalidObject;
    }
    return DispatcherWaitResult::Blocked;
}

void KernelDispatcher::OnThreadTerminated(GuestMemory& memory,
        GuestThreadScheduler& scheduler, uint32_t threadId) noexcept {
    if (threadId == 0U) return;
    for (auto& entry : objects_) {
        Object& object = entry.second;
        object.waiters.erase(std::remove(object.waiters.begin(), object.waiters.end(), threadId),
                object.waiters.end());
        if (object.kind == DispatcherObjectKind::Mutant
                && object.ownerThreadId == threadId) {
            object.ownerThreadId = 0U;
            object.recursion = 0U;
            object.signalState = 1;
            object.abandoned = true;
            WakeEligible(memory, scheduler, entry.first, object);
        } else {
            (void)WriteHeader(memory, entry.first, object);
        }
    }
}

bool KernelDispatcher::IsInitialized(uint32_t address) const noexcept {
    return objects_.find(address) != objects_.end();
}

bool KernelDispatcher::Snapshot(uint32_t address, DispatcherObjectSnapshot* output) const noexcept {
    if (output == nullptr) return false;
    const auto found = objects_.find(address);
    if (found == objects_.end()) return false;
    const Object& object = found->second;
    *output = {address, object.kind, object.signalState, object.limit,
            object.ownerThreadId, object.recursion, object.waiters.size()};
    return true;
}

}  // namespace ogx::xbox
