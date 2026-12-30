#include <cassert>
#include <cstdint>
#include <type_traits>
using UInt8 = uint8_t;
using UInt32 = uint32_t;
using UInt64 = uint64_t;
class OSObject {};
using IOReturn = int;
constexpr IOReturn kIOReturnSuccess = 0;
constexpr unsigned kIOTimerEventSourceOptionsPriorityWorkLoop = 255;
using IOSimpleLock = unsigned;
static IOSimpleLock *IOSimpleLockAlloc() { return new IOSimpleLock(0); }
static void IOSimpleLockFree(IOSimpleLock *lock) { delete lock; }
static void IOSimpleLockLock(IOSimpleLock *) {}
static void IOSimpleLockUnlock(IOSimpleLock *) {}
struct IOTimerEventSource {
    using Callback = void (*)(OSObject *, IOTimerEventSource *);
    bool enabled = true;
    bool armed = false;
    bool failArm = false;
    UInt32 lastDelay = 0;
    static IOTimerEventSource *created;
    static IOTimerEventSource *timerEventSource(unsigned, OSObject *, Callback)
    {
        return created = new IOTimerEventSource;
    }
    IOReturn setTimeoutMS(UInt32 delay)
    {
        lastDelay = delay;
        if (failArm) return -1;
        armed = true;
        return kIOReturnSuccess;
    }
    void cancelTimeout() { armed = false; }
    void disable() { enabled = false; }
    void release() { assert(!armed); delete this; }
};
IOTimerEventSource *IOTimerEventSource::created = nullptr;
struct IOWorkLoop {
    unsigned barriers = 0;
    bool failBarrier = false;
    bool failRemove = false;
    unsigned removals = 0;
    static unsigned totalRemovals;
    static IOWorkLoop *created;
    static IOWorkLoop *workLoop() { return created = new IOWorkLoop; }
    IOReturn addEventSource(IOTimerEventSource *) { return kIOReturnSuccess; }
    IOReturn removeEventSource(IOTimerEventSource *)
    {
        ++removals;
        ++totalRemovals;
        return failRemove ? -1 : kIOReturnSuccess;
    }
    IOReturn runAction(IOReturn (*action)(OSObject *, void *, void *, void *, void *), OSObject *owner)
    {
        ++barriers;
        if (failBarrier)
            return -1;
        return action(owner, nullptr, nullptr, nullptr, nullptr);
    }
    void release() { delete this; }
};
IOWorkLoop *IOWorkLoop::created = nullptr;
unsigned IOWorkLoop::totalRemovals = 0;
#include "../src/runtime/Ath10kRXReserveRuntime.hpp"

struct TestReserveDelegate : Ath10kRXReserveDelegate<int *> {
    int allocations = 0;
    int frees = 0;
    int invalidNext = 0;
    int *allocateRXReservePacket(UInt32) override {
        ++allocations;
        return new int(42);
    }
    bool validateRXReservePacket(int *packet, UInt32) override {
        if (invalidNext) { --invalidNext; return false; }
        return packet && *packet == 42;
    }
    void freeRXReservePacket(int *packet) override { ++frees; delete packet; }
    void finalizeRXReservePacket(int *packet, UInt32) override { *packet = 99; }
};

int main()
{
    using Runtime = Ath10kRXReserveRuntime<int *, 2>;
    static_assert(!std::is_copy_constructible<Runtime>::value,
                  "Runtime owns unique IOKit handles and packets");
    static_assert(!std::is_copy_assignable<Runtime>::value,
                  "Runtime must not duplicate ownership");
    static_assert(!std::is_move_constructible<Runtime>::value,
                  "Timer callback context must not be invalidated by moves");
    Runtime runtime;
    OSObject owner;
    assert(runtime.beginPrepare());
    assert(runtime.prepare(&owner, nullptr));
    assert(runtime.arm(10));
    assert(runtime.activate());

    UInt32 failures = 0;
    unsigned refills = 0;
    TestReserveDelegate delegate;
    IOTimerEventSource *timer = IOTimerEventSource::created;
    assert(timer);
    struct ForeignTimer : IOTimerEventSource {} foreign;
    runtime.timerFired(&foreign, 8, [&] { ++refills; }, failures);
    assert(refills == 0);

    runtime.timerFired(timer, 8, [&] { ++refills; }, failures);
    assert(refills == 1 && runtime.count() == 0 && timer->lastDelay == 1);
    UInt32 allocationFailures = 0, successfulRefills = 0;
    runtime.refill(2, 1500, delegate, allocationFailures, successfulRefills);
    assert(runtime.count() == 2 && successfulRefills == 2 && allocationFailures == 0);
    runtime.timerFired(timer, 1, [&] { ++refills; }, failures);
    assert(refills == 2 && timer->lastDelay == 10);
    timer->failArm = true;
    runtime.timerFired(timer, 1, [&] { ++refills; }, failures);
    assert(refills == 3 && failures == 1);
    timer->failArm = false;

    UInt32 count = 0, hits = 0, misses = 0, refillCount = 0, failureCount = 0;
    assert(runtime.snapshot(count, hits, misses, refillCount, failureCount));
    assert(count == 2 && hits == 0 && misses == 0 &&
           refillCount == 2 && failureCount == 1);

    UInt32 queueHits = 0, queueMisses = 0;
    int *fromReserve = runtime.take(1000, 2304, delegate, queueHits, queueMisses);
    assert(fromReserve && *fromReserve == 99 && queueHits == 1 && queueMisses == 0);
    delete fromReserve;
    int *secondReserved = runtime.take(1000, 2304, delegate, queueHits, queueMisses);
    assert(secondReserved && queueHits == 2 && queueMisses == 0);
    delete secondReserved;
    int *fallback = runtime.take(1000, 2304, delegate, queueHits, queueMisses);
    assert(fallback && *fallback == 42 && queueHits == 2 && queueMisses == 1);
    delete fallback;
    delegate.invalidNext = 1;
    runtime.refill(1, 1500, delegate, allocationFailures, successfulRefills);
    assert(runtime.count() == 0 && allocationFailures == 1 && delegate.frees == 1);
    runtime.refill(1, 1500, delegate, allocationFailures, successfulRefills);
    assert(runtime.count() == 1);
    runtime.releasePackets(delegate);
    assert(runtime.count() == 0 && delegate.frees == 2);

    assert(runtime.beginRelease());
    IOWorkLoop::created->failBarrier = true;
    assert(!runtime.drain(&owner));
    assert(!runtime.releaseHandles());
    assert(timer->armed && timer->enabled);
    IOWorkLoop::created->failBarrier = false;
    assert(runtime.drain(&owner));
    assert(IOWorkLoop::created->barriers == 2);
    assert(!timer->armed && !timer->enabled);
    assert(!runtime.active());
    IOWorkLoop::created->failRemove = true;
    assert(!runtime.releaseHandles());
    assert(runtime.hasResources());
    assert(timer->enabled == false);
    IOWorkLoop::created->failRemove = false;
    UInt32 rejectedRefills = 0;
    runtime.refill(1, 1500, delegate, allocationFailures, successfulRefills);
    assert(rejectedRefills == 0 && runtime.count() == 0);
    int *pausedFallback = runtime.take(100, 2304, delegate, queueHits, queueMisses);
    assert(pausedFallback && *pausedFallback == 42);
    delete pausedFallback;
    assert(queueHits == 2 && queueMisses == 1);
    assert(runtime.releaseHandles());
    assert(IOWorkLoop::totalRemovals == 2);
    assert(!runtime.hasResources());
}
