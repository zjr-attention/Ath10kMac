#pragma once

#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLocks.h>

// Narrow device boundary: the Runtime owns scheduling, queue membership and
// counters; the device owns packet allocation and mbuf-specific operations.
template <typename Packet>
class Ath10kRXReserveDelegate {
public:
    virtual Packet allocateRXReservePacket(UInt32 size) = 0;
    virtual bool validateRXReservePacket(Packet packet, UInt32 size) = 0;
    virtual void freeRXReservePacket(Packet packet) = 0;
    virtual void finalizeRXReservePacket(Packet packet, UInt32 size) = 0;
protected:
    ~Ath10kRXReserveDelegate() = default;
};

// Owns the asynchronous RX-reserve scheduling resources and bounded packet
// storage and reserve counters. Packet allocation/freeing remain delegated to the device.
// The device lifecycle gate serializes prepare/release; the dedicated WorkLoop
// is synchronously drained before any owned handle is destroyed.
template <typename Packet, UInt32 Capacity>
class Ath10kRXReserveRuntime {
    static_assert(Capacity > 0, "RX reserve capacity must be nonzero");
public:
    using TimerCallback = void (*)(OSObject *, IOTimerEventSource *);

    Ath10kRXReserveRuntime() = default;
    Ath10kRXReserveRuntime(const Ath10kRXReserveRuntime &) = delete;
    Ath10kRXReserveRuntime &operator=(const Ath10kRXReserveRuntime &) = delete;
    Ath10kRXReserveRuntime(Ath10kRXReserveRuntime &&) = delete;
    Ath10kRXReserveRuntime &operator=(Ath10kRXReserveRuntime &&) = delete;

    bool beginPrepare()
    {
        if (_phase != Phase::Empty)
            return false;
        _drained = false;
        _phase = Phase::Preparing;
        return true;
    }

    bool prepare(OSObject *owner, TimerCallback callback)
    {
        if (_phase != Phase::Preparing || hasResources())
            return false;
        _lock = IOSimpleLockAlloc();
        if (!_lock)
            return false;
        _workLoop = IOWorkLoop::workLoop();
        if (!_workLoop)
            return false;
        _timer = IOTimerEventSource::timerEventSource(
            kIOTimerEventSourceOptionsPriorityWorkLoop, owner, callback);
        if (!_timer)
            return false;
        if (_workLoop->addEventSource(_timer) != kIOReturnSuccess)
            return false;
        _eventSourceAdded = true;
        return true;
    }

    bool arm(UInt32 milliseconds)
    {
        return _phase == Phase::Preparing && _timer &&
               _timer->setTimeoutMS(milliseconds) == kIOReturnSuccess;
    }

    bool activate()
    {
        if (_phase != Phase::Preparing || !_lock || !_workLoop || !_timer || !_eventSourceAdded)
            return false;
        _phase = Phase::Active;
        return true;
    }

    bool pause()
    {
        if (_phase == Phase::Paused || _phase == Phase::Empty || _phase == Phase::Releasing)
            return true;
        if (_phase != Phase::Active && _phase != Phase::Preparing)
            return false;
        _phase = Phase::Paused;
        return true;
    }

    bool beginRelease()
    {
        if (_phase == Phase::Empty || _phase == Phase::Releasing)
            return false;
        _phase = Phase::Releasing;
        return true;
    }

    // A no-op action is a serialization barrier on the timer WorkLoop. Once it
    // returns, any callback already in flight has completed. Cancel/disable
    // after the barrier so a callback cannot rearm behind the cancellation.
    bool drain(OSObject *owner)
    {
        if (_workLoop && _workLoop->runAction(barrierAction, owner) != kIOReturnSuccess)
            return false;
        stopTimer();
        if (!pause())
            return false;
        _drained = true;
        return true;
    }

    // The IOKit event source still needs an OSObject owner, so the device uses
    // a tiny static trampoline. All timer policy (identity, refill cadence,
    // low-water decision, and rearm failure accounting) lives here.
    template <typename Refill>
    void timerFired(IOTimerEventSource *timer,
                    UInt32 lowWater, Refill refill, UInt32 &failures)
    {
        if (!ownsTimer(timer) || !active())
            return;
        refill();
        if (!lockReserve())
            return;
        const bool low = _count < lowWater;
        unlockReserve();
        if (active() && !rearm(low ? 1 : 10))
            recordFailure(&failures);
    }

    bool releaseHandles()
    {
        if (_phase != Phase::Releasing || !_drained)
            return false;
        if (_timer) {
            _timer->cancelTimeout();
            _timer->disable();
            if (_eventSourceAdded) {
                // A failed detach must keep the timer, WorkLoop and lock alive:
                // the event source may still dispatch into its callback owner.
                if (!_workLoop ||
                    _workLoop->removeEventSource(_timer) != kIOReturnSuccess)
                    return false;
                _eventSourceAdded = false;
            }
            _timer->release();
            _timer = nullptr;
        }
        if (_workLoop) {
            _workLoop->release();
            _workLoop = nullptr;
        }
        if (_lock) {
            IOSimpleLockFree(_lock);
            _lock = nullptr;
        }
        _phase = Phase::Empty;
        _drained = false;
        return true;
    }

    bool releasing() const { return _phase == Phase::Releasing; }

    // Expose synchronization operations, never the raw IOKit lock handle.
    // Callers must pair a successful lockReserve() with unlockReserve().
    bool lockReserve()
    {
        if (!_lock)
            return false;
        IOSimpleLockLock(_lock);
        return true;
    }

    void unlockReserve()
    {
        if (_lock)
            IOSimpleLockUnlock(_lock);
    }

    // Read reserve depth and Runtime-owned counters as one consistent
    // snapshot. All fields are protected by this Runtime's lock.
    template <typename Counter>
    bool snapshot(Counter &count, Counter &hits, Counter &misses,
                  Counter &refills, Counter &failures)
    {
        if (!lockReserve())
            return false;
        count = static_cast<Counter>(_count);
        hits = static_cast<Counter>(_reserveHits);
        misses = static_cast<Counter>(_reserveMisses);
        refills = static_cast<Counter>(_reserveRefills);
        failures = static_cast<Counter>(_reserveFailures);
        unlockReserve();
        return true;
    }

    void recordFailure(UInt32 *externalCounter = nullptr)
    {
        if (lockReserve()) {
            ++_reserveFailures;
            if (externalCounter)
                ++(*externalCounter);
            unlockReserve();
        }
    }

    // Own the reserve algorithm while keeping packet allocation/freeing in the
    // device delegate. Allocation and destruction are deliberately outside the
    // spin lock; only queue membership and counters are protected.
    void refill(UInt32 budget, UInt32 frameSize,
                Ath10kRXReserveDelegate<Packet> &delegate,
                UInt32 &failures, UInt32 &refills)
    {
        if (!_lock || (_phase != Phase::Preparing && _phase != Phase::Active))
            return;
        for (UInt32 i = 0; i < budget; ++i) {
            if (!lockReserve())
                return;
            const bool full = _count == Capacity;
            unlockReserve();
            if (full)
                break;

            Packet packet = delegate.allocateRXReservePacket(frameSize);
            if (!packet || !delegate.validateRXReservePacket(packet, frameSize)) {
                if (packet)
                    delegate.freeRXReservePacket(packet);
                recordFailure(&failures);
                break;
            }
            if (!lockReserve()) {
                delegate.freeRXReservePacket(packet);
                break;
            }
            if (!pushLocked(packet)) {
                unlockReserve();
                delegate.freeRXReservePacket(packet);
                break;
            }
            ++_reserveRefills;
            ++refills;
            unlockReserve();
        }
    }

    Packet take(UInt32 length, UInt32 maximumFrame,
                Ath10kRXReserveDelegate<Packet> &delegate,
                UInt32 &hits, UInt32 &misses)
    {
        Packet packet = nullptr;
        if (_lock && _phase == Phase::Active && length <= maximumFrame && lockReserve()) {
            packet = popLocked();
            if (packet) {
                ++_reserveHits;
                ++hits;
            } else {
                ++_reserveMisses;
                ++misses;
            }
            unlockReserve();
        }
        if (!packet)
            return delegate.allocateRXReservePacket(length);
        delegate.finalizeRXReservePacket(packet, length);
        return packet;
    }

    // The Runtime owns the bounded packet-pointer storage. Call only after the
    // consumer WorkLoop is stopped; pop() itself remains lock protected.
    void releasePackets(Ath10kRXReserveDelegate<Packet> &delegate)
    {
        Packet packet = nullptr;
        while (lockReserve()) {
            packet = popLocked();
            unlockReserve();
            if (!packet)
                break;
            delegate.freeRXReservePacket(packet);
        }
    }

    UInt32 count()
    {
        if (!lockReserve())
            return 0;
        const UInt32 result = _count;
        unlockReserve();
        return result;
    }

    bool hasLock() const { return _lock != nullptr; }
    bool hasTimer() const { return _timer != nullptr; }
    bool ownsTimer(IOTimerEventSource *timer) const { return timer && timer == _timer; }
    bool rearm(UInt32 milliseconds)
    {
        return _phase == Phase::Active && _timer &&
               _timer->setTimeoutMS(milliseconds) == kIOReturnSuccess;
    }
    void stopTimer()
    {
        if (_timer) {
            _timer->cancelTimeout();
            _timer->disable();
        }
    }
    bool active() const { return _phase == Phase::Active; }
    bool hasResources() const { return _workLoop || _timer || _lock || _eventSourceAdded; }

private:
    static IOReturn barrierAction(OSObject *, void *, void *, void *, void *)
    {
        return kIOReturnSuccess;
    }

    bool pushLocked(Packet packet)
    {
        if (!packet || _count == Capacity)
            return false;
        _packets[_count++] = packet;
        return true;
    }

    Packet popLocked()
    {
        if (!_count)
            return Packet {};
        Packet packet = _packets[--_count];
        _packets[_count] = Packet {};
        return packet;
    }

    enum class Phase : UInt8 { Empty, Preparing, Active, Paused, Releasing };
    IOWorkLoop *_workLoop = nullptr;
    IOTimerEventSource *_timer = nullptr;
    IOSimpleLock *_lock = nullptr;
    bool _eventSourceAdded = false;
    Packet _packets[Capacity] {};
    UInt32 _count = 0;
    UInt32 _reserveHits = 0;
    UInt32 _reserveMisses = 0;
    UInt32 _reserveRefills = 0;
    UInt32 _reserveFailures = 0;
    Phase _phase = Phase::Empty;
    bool _drained = false;
};
