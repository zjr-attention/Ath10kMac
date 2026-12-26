#include <cassert>
#include <cstring>
#include <mutex>
#include <thread>
#include <atomic>
#include <chrono>
#include <vector>
#include "Ath10kPerformance.hpp"
#include "Ath10kConnection.hpp"
#include "../src/network/Ath10kAdapter.hpp"
class Ath10kPCIDevice;
using OSObject = Ath10kPCIDevice;
using IOReturn = int;
constexpr int kIOReturnSuccess = 0;
constexpr unsigned kIOTimerEventSourceOptionsPriorityWorkLoop = 255;
#define OSDynamicCast(type, obj) (obj)
using IOSimpleLock = std::mutex;
static bool failLockAllocation = false;
static bool failWorkLoopAllocation = false;
static bool failTimerCreation = false;
static bool failEventSourceAdd = false;
static bool failTimerArm = false;
static IOSimpleLock *IOSimpleLockAlloc() { return failLockAllocation ? nullptr : new std::mutex; }
static void IOSimpleLockFree(IOSimpleLock *p) { delete p; }
static void IOSimpleLockLock(IOSimpleLock *p) { p->lock(); }
static void IOSimpleLockUnlock(IOSimpleLock *p) { p->unlock(); }
struct IOTimerEventSource {
    bool enabled = true, armed = false;
    template <class... T>
    static IOTimerEventSource *timerEventSource(T...)
    {
        return failTimerCreation ? nullptr : new IOTimerEventSource;
    }
    int setTimeoutMS(unsigned ms)
    {
        assert(ms == 1 || ms == 10);
        if (failTimerArm)
            return -1;
        armed = true;
        return 0;
    }
    void cancelTimeout() { armed = false; }
    void disable() { enabled = false; }
    void release()
    {
        assert(!armed);
        delete this;
    }
};
struct IOWorkLoop {
    std::mutex gate;
    static IOWorkLoop *workLoop() { return failWorkLoopAllocation ? nullptr : new IOWorkLoop; }
    int addEventSource(IOTimerEventSource *) { return failEventSourceAdd ? -1 : 0; }
    void removeEventSource(IOTimerEventSource *) { }
    template <class T>
    int runAction(T action, OSObject *owner)
    {
        std::lock_guard<std::mutex> guard(gate);
        return action(owner, nullptr, nullptr, nullptr, nullptr);
    }
    void release() { delete this; }
};

struct Packet;
using mbuf_t = Packet *;

class MockRXReserveRuntime {
public:
    using TimerCallback = void (*)(OSObject *, IOTimerEventSource *);
    bool beginPrepare() { if (_phase != Phase::Empty) return false; _drained = false; _phase = Phase::Preparing; return true; }
    bool prepare(OSObject *owner, TimerCallback callback)
    {
        if (_phase != Phase::Preparing) return false;
        _lock = IOSimpleLockAlloc(); if (!_lock) return false;
        _workLoop = IOWorkLoop::workLoop(); if (!_workLoop) return false;
        _timer = IOTimerEventSource::timerEventSource(owner, callback); if (!_timer) return false;
        if (_workLoop->addEventSource(_timer) != 0) return false;
        _added = true; return true;
    }
    bool arm(UInt32 ms) { return _timer && _timer->setTimeoutMS(ms) == 0; }
    bool activate() { if (_phase != Phase::Preparing) return false; _phase = Phase::Active; return true; }
    bool active() const { return _phase == Phase::Active; }
    bool beginRelease() { if (_phase == Phase::Empty || _phase == Phase::Releasing) return false; _phase = Phase::Releasing; return true; }
    static IOReturn barrier(OSObject *, void *, void *, void *, void *) { return kIOReturnSuccess; }
    bool drain(OSObject *owner) { if (_workLoop && _workLoop->runAction(barrier, owner) != kIOReturnSuccess) return false; stopTimer(); if (_phase == Phase::Active || _phase == Phase::Preparing) _phase = Phase::Paused; _drained = true; return true; }
    template <typename Refill>
    void timerFired(IOTimerEventSource *timer, UInt32 lowWater, Refill refill, UInt32 &failures)
    {
        if (!ownsTimer(timer) || !active()) return;
        refill();
        if (!lockReserve()) return;
        const bool low = _count < lowWater;
        unlockReserve();
        if (active() && !rearm(low ? 1 : 10)) {
            if (lockReserve()) { ++failures; unlockReserve(); }
        }
    }
    bool releaseHandles()
    {
        if (_phase != Phase::Releasing || !_drained) return false;
        if (_timer) { _timer->cancelTimeout(); _timer->disable(); if (_added && _workLoop) _workLoop->removeEventSource(_timer); _timer->release(); _timer = nullptr; _added = false; }
        if (_workLoop) { _workLoop->release(); _workLoop = nullptr; }
        if (_lock) { IOSimpleLockFree(_lock); _lock = nullptr; }
        _phase = Phase::Empty; _drained = false; return true;
    }
    bool releasing() const { return _phase == Phase::Releasing; }
    template <typename Allocate, typename Validate, typename Free>
    void refill(UInt32 budget, UInt32 frameSize, Allocate allocate, Validate validate,
                Free freePacket, UInt32 &failures, UInt32 &refills)
    {
        if (!_lock) return;
        for (UInt32 i = 0; i < budget; ++i) {
            if (!lockReserve()) return;
            const bool full = _count == 256; unlockReserve();
            if (full) break;
            auto packet = allocate(frameSize);
            if (!packet || !validate(packet, frameSize)) {
                if (packet) freePacket(packet);
                if (lockReserve()) { ++failures; unlockReserve(); }
                break;
            }
            if (!lockReserve()) { freePacket(packet); break; }
            if (_count == 256) { unlockReserve(); freePacket(packet); break; }
            _packets[_count++] = packet;
            ++refills; unlockReserve();
        }
    }
    template <typename Allocate, typename Finalize>
    auto take(UInt32 length, UInt32 maximumFrame, Allocate allocate, Finalize finalize,
              UInt32 &hits, UInt32 &misses) -> decltype(allocate(length))
    {
        auto packet = decltype(allocate(length))(nullptr);
        if (_lock && length <= maximumFrame && lockReserve()) {
            if (_count) { packet = _packets[--_count]; _packets[_count] = nullptr; }
            if (packet) ++hits; else ++misses;
            unlockReserve();
        }
        if (!packet) return allocate(length);
        finalize(packet, length);
        return packet;
    }
    template <typename Free> void releasePackets(Free freePacket)
    {
        while (lockReserve()) {
            auto packet = _count ? _packets[--_count] : nullptr;
            if (_count < 256) _packets[_count] = nullptr;
            unlockReserve();
            if (!packet) break;
            freePacket(packet);
        }
    }
    UInt32 count() { if (!lockReserve()) return 0; auto n = _count; unlockReserve(); return n; }
    bool hasLock() const { return _lock != nullptr; }
    bool hasTimer() const { return _timer != nullptr; }
    bool lockReserve() { if (!_lock) return false; IOSimpleLockLock(_lock); return true; }
    void unlockReserve() { if (_lock) IOSimpleLockUnlock(_lock); }
    bool ownsTimer(IOTimerEventSource *timer) const { return timer && timer == _timer; }
    bool rearm(UInt32 ms) { return active() && _timer && _timer->setTimeoutMS(ms) == 0; }
    void stopTimer() { if (_timer) { _timer->cancelTimeout(); _timer->disable(); } }
    bool timerArmed() const { return _timer && _timer->armed; }
    bool timerEnabled() const { return _timer && _timer->enabled; }
    IOTimerEventSource *timer() const { return _timer; }
    IOWorkLoop *workLoop() const { return _workLoop; }
    bool hasResources() const { return _lock || _timer || _workLoop || _added; }
private:
    enum class Phase { Empty, Preparing, Active, Paused, Releasing };
    Phase _phase = Phase::Empty;
    IOSimpleLock *_lock = nullptr;
    IOTimerEventSource *_timer = nullptr;
    IOWorkLoop *_workLoop = nullptr;
    mbuf_t _packets[256] {};
    UInt32 _count = 0;
    bool _added = false;
    bool _drained = false;
};

struct Packet {
    std::vector<UInt8> data;
    size_t len;
    explicit Packet(size_t n)
        : data(n, 0xa5)
        , len(n)
    {
    }
};
static mbuf_t mbuf_next(mbuf_t) { return nullptr; }
static size_t mbuf_len(mbuf_t p) { return p->len; }
static void mbuf_setlen(mbuf_t p, size_t n) { p->len = n; }
static void mbuf_pkthdr_setlen(mbuf_t p, size_t n) { assert(p->len == n); }
class Ath10kPCIDevice {
public:
    using RXReserveRuntimeResources = MockRXReserveRuntime;
    RXReserveRuntimeResources _rxReserveRuntime {};
    Ath10kNetwork::AdapterOwnership _adapterOwnership {};
    Ath10kNetwork::EthernetAdapter<mbuf_t, Ath10k::kRXReserveCapacity> _ethernetAdapter {_adapterOwnership};
    Ath10k::PerformanceState _perf {};
    std::atomic<bool> fail { false };
    std::atomic<bool> blockAllocation { false };
    std::atomic<bool> allocationEntered { false };
    std::atomic<int> live { 0 };
    mbuf_t allocatePacket(UInt32 n)
    {
        if (blockAllocation) {
            allocationEntered = true;
            while (blockAllocation)
                std::this_thread::yield();
        }
        if (fail)
            return nullptr;
        ++live;
        return new Packet(n);
    }
    void freePacket(mbuf_t p)
    {
        assert(p);
        --live;
        delete p;
    }
    bool prepareRXReserve();
    bool pauseRXReserve();
    void releaseRXReserve();
    void refillRXReserve();
    mbuf_t takeRXPacket(UInt32);
    static void rxReserveTimerFired(OSObject *, IOTimerEventSource *);
};
#include "rx_reserve_methods.inc"
int main()
{
    Ath10kPCIDevice d;
    assert(d.prepareRXReserve());
    assert(d._rxReserveRuntime.count() == 256 && d.live == 256);
    std::vector<mbuf_t> owned;
    for (UInt32 i = 0; i < 257; ++i) {
        auto p = d.takeRXPacket(64 + i % 1400);
        assert(p && p->len == 64 + i % 1400);
        owned.push_back(p);
    }
    assert(!d._rxReserveRuntime.count() && d._perf.reserveHits == 256 && d._perf.reserveMisses == 1);
    for (auto p : owned)
        d.freePacket(p);
    d.fail = true;
    d.refillRXReserve();
    assert(d._perf.reserveFailures == 1 && !d.takeRXPacket(100));
    d.fail = false;
    d.refillRXReserve();
    assert(d._rxReserveRuntime.count() == 64);
    std::thread producer([&]() {for(UInt32 i=0;i<10000;++i)d.refillRXReserve(); });
    for (UInt32 i = 0; i < 10000; ++i) {
        auto p = d.takeRXPacket(14 + i % 1500);
        assert(p && p->len == 14 + i % 1500);
        d.freePacket(p);
    }
    producer.join();
    assert(d._rxReserveRuntime.count() <= 256);
    d.pauseRXReserve();
    assert(!d._rxReserveRuntime.timerArmed() && !d._rxReserveRuntime.timerEnabled());
    d.releaseRXReserve();
    assert(!d.live && !d._rxReserveRuntime.hasLock() && !d._rxReserveRuntime.hasResources());
    d.releaseRXReserve();
    assert(!d.live);
    Ath10kPCIDevice fallback;
    fallback.fail = true;
    assert(fallback.prepareRXReserve());
    assert(!fallback._rxReserveRuntime.count() && fallback._perf.reserveFailures == 4);
    fallback.fail = false;
    auto p = fallback.takeRXPacket(60);
    assert(p && p->len == 60);
    fallback.freePacket(p);
    fallback.releaseRXReserve();
    assert(!fallback.live);

    // Every construction-stage failure must roll back all earlier resources.
    // A later retry must be able to construct a clean reserve.
    Ath10kPCIDevice lockFailure;
    failLockAllocation = true;
    assert(!lockFailure.prepareRXReserve());
    failLockAllocation = false;
    assert(!lockFailure._rxReserveRuntime.hasLock() && !lockFailure._rxReserveRuntime.hasResources());

    Ath10kPCIDevice workLoopFailure;
    failWorkLoopAllocation = true;
    assert(!workLoopFailure.prepareRXReserve());
    failWorkLoopAllocation = false;
    assert(!workLoopFailure._rxReserveRuntime.hasLock() && !workLoopFailure._rxReserveRuntime.hasResources());

    Ath10kPCIDevice timerFailure;
    failTimerCreation = true;
    assert(!timerFailure.prepareRXReserve());
    failTimerCreation = false;
    assert(!timerFailure._rxReserveRuntime.hasLock() && !timerFailure._rxReserveRuntime.hasResources());

    Ath10kPCIDevice addFailure;
    failEventSourceAdd = true;
    assert(!addFailure.prepareRXReserve());
    failEventSourceAdd = false;
    assert(!addFailure._rxReserveRuntime.hasLock() && !addFailure._rxReserveRuntime.hasResources());

    Ath10kPCIDevice armFailure;
    failTimerArm = true;
    assert(!armFailure.prepareRXReserve());
    failTimerArm = false;
    assert(!armFailure._rxReserveRuntime.hasLock() && !armFailure._rxReserveRuntime.hasResources());
    assert(!armFailure._rxReserveRuntime.count() && !armFailure.live);

    Ath10kPCIDevice retry;
    assert(retry.prepareRXReserve());
    assert(retry._rxReserveRuntime.count() == 256 && retry.live == 256);
    assert(retry.prepareRXReserve()); // Re-prepare drains and replaces old resources.
    assert(retry._rxReserveRuntime.count() == 256 && retry.live == 256);
    retry.releaseRXReserve();
    assert(!retry.live && !retry._rxReserveRuntime.hasLock() && !retry._rxReserveRuntime.hasResources());

    // A timer callback already executing on the reserve WorkLoop must finish
    // before releaseRXReserve() can free its lock or WorkLoop resources.
    Ath10kPCIDevice concurrentTeardown;
    assert(concurrentTeardown.prepareRXReserve());
    for (UInt32 i = 0; i < Ath10k::kRXReserveCapacity; ++i) {
        auto packet = concurrentTeardown.takeRXPacket(128);
        assert(packet);
        concurrentTeardown.freePacket(packet);
    }
    concurrentTeardown.blockAllocation = true;
    std::thread callback([&]() {
        concurrentTeardown._rxReserveRuntime.workLoop()->runAction(
            [](OSObject *owner, void *, void *, void *, void *) -> IOReturn {
                auto *self = static_cast<Ath10kPCIDevice *>(owner);
                Ath10kPCIDevice::rxReserveTimerFired(self, self->_rxReserveRuntime.timer());
                return kIOReturnSuccess;
            }, &concurrentTeardown);
    });
    while (!concurrentTeardown.allocationEntered)
        std::this_thread::yield();
    std::atomic<bool> releaseStarted { false };
    std::atomic<bool> releaseDone { false };
    std::thread releaser([&]() {
        releaseStarted = true;
        concurrentTeardown.releaseRXReserve();
        releaseDone = true;
    });
    while (!releaseStarted)
        std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    assert(!releaseDone); // release is blocked behind the in-flight callback
    concurrentTeardown.blockAllocation = false;
    callback.join();
    releaser.join();
    assert(releaseDone && !concurrentTeardown.live);
    assert(!concurrentTeardown._rxReserveRuntime.hasLock() && !concurrentTeardown._rxReserveRuntime.hasResources());
}
