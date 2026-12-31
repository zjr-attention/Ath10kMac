#include <cassert>
#include <cstring>
#include <map>
#include <string>
#include <atomic>
#include <functional>
#include <mutex>
#include <thread>
#include "Ath10kTarget.hpp"
#include "Ath10kPerformance.hpp"
#include "Ath10kRuntimeScheduler.hpp"
namespace Ath10k {
UInt64 mockUptimeNS = 0;
UInt64 uptimeNS() { return mockUptimeNS; }
}
class Ath10kPCIDevice;
using OSObject = Ath10kPCIDevice;
using IOReturn = int;
using SInt32 = int32_t;
constexpr int kIOReturnSuccess = 0;
constexpr UInt16 kIOPCIConfigCommand = 4;
#define OSDynamicCast(type, obj) (obj)
static void OSIncrementAtomic(volatile SInt32 *p) { ++*p; }
using IOInterruptState = bool;
struct IOSimpleLock {
    std::mutex mutex;
    std::atomic<bool> contended { false };
};
static bool lockAllocationFail = false;
static IOSimpleLock *IOSimpleLockAlloc() { return lockAllocationFail ? nullptr : new IOSimpleLock; }
static void IOSimpleLockFree(IOSimpleLock *p) { delete p; }
static IOInterruptState IOSimpleLockLockDisableInterrupt(IOSimpleLock *p)
{
    if (!p->mutex.try_lock()) {
        p->contended = true;
        p->mutex.lock();
    }
    return true;
}
static void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *p, IOInterruptState state)
{
    assert(state);
    p->mutex.unlock();
}
namespace Ath10k {
constexpr UInt32 kCEHostIS = 0x30, kCEHostIE = 0x2c, kCEHostInterruptMask = 0x1f, kCEHostCopyCompleteMask = 1;
static UInt32 ceBaseAddress(UInt32 id) { return kQca6174RegisterLayout.ce0BaseAddress + 0x400 * id; }
} // namespace Ath10k
struct IOInterruptEventSource {
    virtual ~IOInterruptEventSource() = default;
};
struct IOFilterInterruptEventSource : IOInterruptEventSource {
    inline static bool allocationFail = false;
    bool enabled = false;
    bool getAutoDisable() { return false; }
    template <class... T>
    static IOFilterInterruptEventSource *filterInterruptEventSource(T...) { return allocationFail ? nullptr : new IOFilterInterruptEventSource; }
    void disable() { enabled = false; }
    void enable() { enabled = true; }
    void release() { delete this; }
};
struct Timer {
    unsigned armed = 0;
    bool fail = false;
    int setTimeoutMS(unsigned n)
    {
        assert(n == 1);
        armed = n;
        return fail ? 1 : 0;
    }
};
struct WorkLoop {
    bool fail = false;
    UInt32 adds = 0;
    int addEventSource(IOInterruptEventSource *) { ++adds; return fail ? 1 : 0; }
};
struct PCI {
    bool fail = false, configFail = false;
    UInt16 command = 0x407;
    UInt32 unregisters = 0;
    int unregisterInterrupt(int n)
    {
        assert(n == 0);
        ++unregisters;
        return fail ? 1 : 0;
    }
    UInt16 configRead16(UInt16 a)
    {
        assert(a == 4);
        return command;
    }
    void configWrite16(UInt16 a, UInt16 v)
    {
        assert(a == 4);
        if (!configFail)
            command = v;
    }
    int getInterruptType(int index, int *type)
    {
        assert(index == 0 && type);
        *type = 1;
        return 0;
    }
};
class Ath10kRegisterIO {
public:
    enum class AccessResult : UInt8 { Granted, Deferred, Denied, Fault };
};
struct Registers {
    std::map<UInt32, UInt32> words;
    UInt32 reads = 0, writes = 0;
    bool fail = false;
    std::function<void(UInt32, UInt32)> afterWrite;
    UInt32 failAddress = 0xffffffff, badReadAddress = 0xffffffff;
    UInt32 forcedReadAddress = 0xffffffff;
    bool deferAccess = false;
    Ath10kRegisterIO::AccessResult forcedReadResult = Ath10kRegisterIO::AccessResult::Granted;
    bool forceReadResult = false;
    Ath10kRegisterIO::AccessResult read32Result(UInt32 a, UInt32 &v)
    {
        if (forceReadResult && (forcedReadAddress == 0xffffffffu || a == forcedReadAddress)) return forcedReadResult;
        if (deferAccess) return Ath10kRegisterIO::AccessResult::Deferred;
        return read32(a, v) ? Ath10kRegisterIO::AccessResult::Granted : Ath10kRegisterIO::AccessResult::Fault;
    }
    Ath10kRegisterIO::AccessResult write32Result(UInt32 a, UInt32 v)
    {
        if (deferAccess) return Ath10kRegisterIO::AccessResult::Deferred;
        return write32(a, v) ? Ath10kRegisterIO::AccessResult::Granted : Ath10kRegisterIO::AccessResult::Fault;
    }
    bool read32(UInt32 a, UInt32 &v)
    {
        ++reads;
        if (fail || a == failAddress)
            return false;
        v = a == badReadAddress ? 0 : words[a];
        return true;
    }
    bool write32(UInt32 a, UInt32 v)
    {
        ++writes;
        if (fail || a == failAddress)
            return false;
        words[a] = v;
        if (afterWrite)
            afterWrite(a, v);
        return true;
    }
};
class Ath10kPCIDevice {
public:
    Registers _regs;
    PCI pci;
    PCI *_pci = &pci;
    WorkLoop loop;
    WorkLoop *_wmiWorkLoop = &loop;
    Timer timer;
    Timer *_wmiTimer = &timer;
    bool _irqPrepared = true, _irqMessaged = true, _irqRegistered = true, _runtimeInterruptsEnabled = false;
    int _irqIndex = 0;
    volatile UInt32 _irqObservedCount = 0;
    volatile UInt32 _runtimeIRQIntxCauseReadFailureCount = 0;
    volatile UInt32 _runtimeIRQIntxCauseDeferredCount = 0;
    volatile UInt32 _runtimeIRQIntxCauseDeniedCount = 0;
    volatile UInt32 _runtimeIRQIntxCauseFaultCount = 0;
    volatile UInt32 _runtimeIRQIntxCauseAllOnesCount = 0;
    volatile UInt32 _runtimeIRQIntxNotOursCount = 0;
    volatile UInt32 _runtimeIRQIntxOwnedCount = 0;
    volatile UInt32 _runtimeIRQIntxMaskFailureCount = 0;
    IOFilterInterruptEventSource *_runtimeIRQ = nullptr;
    bool _runtimeIRQAdded = false, _runtimeIRQDeferred = false;
    bool _runtimeIRQMetadataValid = false, _runtimeIRQAutoDisable = false;
    SInt32 _runtimeIRQProviderType = -1;
    volatile bool _runtimeIRQArmed = false, _runtimeIRQMaskFailed = false, _runtimeIRQWakePending = false;
    UInt32 _runtimeIRQWorkers = 0, _runtimeIRQReschedules = 0, services = 0;
    // P1-04：runtimeIRQAction 读取“上一轮是否因预算/配额提前结束”。
    Ath10k::RuntimeServiceState _service {};
    struct {
        bool active = true;
        bool mmioDeferred = false, ce1RepostPending = false, ce2RepostPending = false;
        const char *stateRetryReason = nullptr;
        UInt32 stateRetries = 0;
        UInt64 stateRetrySinceMs = 0;
    } _wmiLive;
    struct {
        UInt32 pendingMPDUs = 0;
    } _rxSetup;
    const char *_runtimeStatus = "prepared";
    const char *serviceError = nullptr;
    std::string stopped;
    const char *serviceRuntime()
    {
        ++services;
        return serviceError;
    }
    const char *idleRuntimePower(bool, bool &asleep)
    {
        asleep = false;
        return nullptr;
    }
    void endWMIRuntime(const char *error)
    {
        stopped = error;
        _wmiLive.active = false;
        stopRuntimeWorkerIRQ();
    }
    IOSimpleLock *_runtimeIRQLock = nullptr;
    UInt32 _runtimeIRQUnmaskStep = 0, _runtimeIRQUnmaskEnableValue = 0;
    bool powerBlocked = false;
    bool powerIOBlocked() { return powerBlocked; }
    bool maskRuntimeWorkerIRQ();
    bool unmaskRuntimeWorkerIRQ();
    Ath10kRegisterIO::AccessResult maskRuntimeWorkerIRQLockedResult();
    bool maskRuntimeWorkerIRQLocked();
    bool unmaskRuntimeWorkerIRQLocked();
    bool runtimeIRQMaskFailure();
    const char *startRuntimeWorkerIRQ();
    void stopRuntimeWorkerIRQ();
    void publishWMIRuntimeProperties() { }
    static bool runtimeIRQFilter(OSObject *, IOFilterInterruptEventSource *);
    static void runtimeIRQAction(OSObject *, IOInterruptEventSource *, int);
    ~Ath10kPCIDevice()
    {
        stopRuntimeWorkerIRQ();
        if (_runtimeIRQ)
            _runtimeIRQ->release();
        if (_runtimeIRQLock)
            IOSimpleLockFree(_runtimeIRQLock);
    }
};
#include "Ath10kWMI.hpp"
#include "runtime_irq_methods.inc"
int main()
{
    const auto &layout = Ath10k::kQca6174RegisterLayout;
    const UInt32 irqEnable = Ath10k::socCoreOffset(layout, Ath10k::kPCIeIntrEnableAddress);
    const UInt32 irqCore = Ath10k::socCoreOffset(layout, Ath10k::kCoreCtrlAddress);
    // A failed WorkLoop attachment leaves an allocated but unattached source.
    // Retrying startup must attach that same source rather than treating the
    // non-null pointer as proof that registration succeeded.
    {
        Ath10kPCIDevice retry;
        retry.loop.fail = true;
        assert(std::string(retry.startRuntimeWorkerIRQ()) == "runtime-irq-add");
        assert(retry._runtimeIRQ && !retry._runtimeIRQAdded);
        assert(retry.pci.unregisters == 1 && retry.loop.adds == 1);
        retry.loop.fail = false;
        assert(!retry.startRuntimeWorkerIRQ());
        assert(retry._runtimeIRQ && retry._runtimeIRQAdded);
        assert(retry.pci.unregisters == 1 && retry.loop.adds == 2);
    }
    // A real MSI may arrive between unmask writes and the flush read. Force
    // that interleaving on a second CPU: it must wait until the readback has
    // completed, then mask the target and leave an action for the work loop.
    Ath10kPCIDevice race;
    assert(!race.startRuntimeWorkerIRQ());
    // Reproduce the old unprotected transaction: an immediate filter masks
    // IRQ between the final write and readback, yielding a false failure.
    race._regs.afterWrite = [&](UInt32 address, UInt32 value) {
        if (address == irqCore && (value & Ath10k::kCoreCtrlPCIeReg31Mask))
            assert(Ath10kPCIDevice::runtimeIRQFilter(&race, race._runtimeIRQ));
    };
    assert(!race.unmaskRuntimeWorkerIRQLocked()); // Deliberately omit outer lock.
    assert(race._runtimeIRQUnmaskStep == 5 && race._runtimeIRQUnmaskEnableValue == 0);
    race._regs.afterWrite = nullptr;
    for (unsigned iteration = 0; iteration < 100; ++iteration) {
        assert(race.maskRuntimeWorkerIRQ());
        std::thread irq;
        bool accepted = false;
        race._runtimeIRQLock->contended = false;
        race._regs.afterWrite = [&](UInt32 address, UInt32 value) {
            if (address != irqCore || !(value & Ath10k::kCoreCtrlPCIeReg31Mask))
                return;
            irq = std::thread([&] { accepted = Ath10kPCIDevice::runtimeIRQFilter(&race, race._runtimeIRQ); });
            while (!race._runtimeIRQLock->contended.load())
                std::this_thread::yield();
        };
        assert(race.unmaskRuntimeWorkerIRQ());
        irq.join();
        race._regs.afterWrite = nullptr;
        assert(accepted && race._runtimeIRQUnmaskStep == 0 && race._regs.words[irqEnable] == 0);
        assert(!(race._regs.words[irqCore] & Ath10k::kCoreCtrlPCIeReg31Mask));
        Ath10kPCIDevice::runtimeIRQAction(&race, race._runtimeIRQ, 1);
        assert(race.stopped.empty() && race._regs.words[irqEnable] != 0);
    }
    assert(race._irqObservedCount == 101 && race.services == 100);
    // Genuine MMIO failures/readback mismatches still fail; zero is never
    // blindly accepted just to suppress the reported runtime error.
    race._regs.badReadAddress = irqEnable;
    assert(!race.unmaskRuntimeWorkerIRQ());
    assert(race._runtimeIRQUnmaskStep == 5 && race._runtimeIRQUnmaskEnableValue == 0);
    race._regs.badReadAddress = 0xffffffff;
    race._regs.failAddress = irqCore;
    assert(!race.unmaskRuntimeWorkerIRQ());
    assert(race._runtimeIRQUnmaskStep == 2);
    race._regs.failAddress = 0xffffffff;
    race.stopRuntimeWorkerIRQ();
    const auto stoppedCalls = race._regs.reads + race._regs.writes;
    assert(!race.unmaskRuntimeWorkerIRQ());
    assert(!Ath10kPCIDevice::runtimeIRQFilter(&race, race._runtimeIRQ));
    assert(stoppedCalls == race._regs.reads + race._regs.writes);
    lockAllocationFail = true;
    {
        Ath10kPCIDevice bad;
        assert(bad.startRuntimeWorkerIRQ());
        assert(!bad._runtimeIRQLock && !bad._runtimeIRQArmed);
    }
    lockAllocationFail = false;
    // MSI filter defers a no-wait MMIO access without poisoning the IRQ
    // state. The work-loop action retries in thread context and masks before
    // CE ACK/service.
    Ath10kPCIDevice deferred;
    assert(!deferred.startRuntimeWorkerIRQ());
    deferred._regs.deferAccess = true;
    assert(Ath10kPCIDevice::runtimeIRQFilter(&deferred, deferred._runtimeIRQ));
    assert(!deferred._runtimeIRQMaskFailed && deferred._irqObservedCount == 1 && deferred._runtimeIRQWakePending);
    // Repeated MSI filter callbacks coalesce without another BAR transaction.
    const auto deferredReads = deferred._regs.reads, deferredWrites = deferred._regs.writes;
    assert(Ath10kPCIDevice::runtimeIRQFilter(&deferred, deferred._runtimeIRQ));
    assert(deferred._regs.reads == deferredReads && deferred._regs.writes == deferredWrites);
    deferred._regs.deferAccess = false;
    Ath10kPCIDevice::runtimeIRQAction(&deferred, deferred._runtimeIRQ, 1);
    assert(deferred.stopped.empty() && deferred.services == 1 && !deferred._runtimeIRQWakePending);
    assert(deferred._regs.words[irqEnable] != 0);

    // Lost Wakeup：MSI 是边沿通知，masked 期间到达的事件没有可重放的边沿。
    // unmask 之后必须重查一次 CE cause，并把它转成 1 ms 续调度，不能丢弃。
    Ath10kPCIDevice lostWakeup;
    assert(!lostWakeup.startRuntimeWorkerIRQ());
    const UInt32 wrapper = Ath10k::kQca6174RegisterLayout.ceWrapperBaseAddress;
    lostWakeup._regs.words[wrapper] = 0;
    bool summaryRaised = false;
    lostWakeup._regs.afterWrite = [&](UInt32 address, UInt32) {
        if (address != irqEnable || summaryRaised)
            return;
        summaryRaised = true;
        lostWakeup._regs.words[wrapper] = 0x0e00; // CE1..CE3 copy-complete pending
    };
    Ath10kPCIDevice::runtimeIRQAction(&lostWakeup, lostWakeup._runtimeIRQ, 1);
    assert(summaryRaised && lostWakeup.stopped.empty());
    assert(lostWakeup._runtimeIRQDeferred && lostWakeup._runtimeIRQReschedules == 1);
    assert(lostWakeup.timer.armed == 1);

    // A normally granted MSI mask has no deferred-wake latch. Two distinct
    // Filter invocations before the WorkLoop Action are therefore both
    // accepted; the host model must not pretend that IOKit coalesces them.
    // Whether the real event source coalesces pending Actions is a separate
    // macOS/provider contract and is intentionally not inferred here.
    Ath10kPCIDevice queuedMSI;
    assert(!queuedMSI.startRuntimeWorkerIRQ());
    assert(Ath10kPCIDevice::runtimeIRQFilter(&queuedMSI, queuedMSI._runtimeIRQ));
    assert(Ath10kPCIDevice::runtimeIRQFilter(&queuedMSI, queuedMSI._runtimeIRQ));
    assert(queuedMSI._irqObservedCount == 2 && !queuedMSI._runtimeIRQWakePending);
    Ath10kPCIDevice::runtimeIRQAction(&queuedMSI, queuedMSI._runtimeIRQ, 1);
    Ath10kPCIDevice::runtimeIRQAction(&queuedMSI, queuedMSI._runtimeIRQ, 1);
    assert(queuedMSI.services == 2 && queuedMSI.stopped.empty());

    // Keep the deferred obligation latched through timer continuation. It is
    // cleared only after the final device unmask/readback, not merely because
    // the worker managed to mask the target before servicing the first batch.
    Ath10kPCIDevice deferredDrain;
    assert(!deferredDrain.startRuntimeWorkerIRQ());
    deferredDrain._regs.deferAccess = true;
    assert(Ath10kPCIDevice::runtimeIRQFilter(&deferredDrain, deferredDrain._runtimeIRQ));
    deferredDrain._regs.deferAccess = false;
    deferredDrain._rxSetup.pendingMPDUs = 1;
    Ath10kPCIDevice::runtimeIRQAction(&deferredDrain, deferredDrain._runtimeIRQ, 1);
    assert(deferredDrain.services == 1 && deferredDrain._runtimeIRQDeferred);
    assert(deferredDrain._runtimeIRQWakePending && deferredDrain._regs.words[irqEnable] == 0);
    const auto latchedReads = deferredDrain._regs.reads, latchedWrites = deferredDrain._regs.writes;
    assert(Ath10kPCIDevice::runtimeIRQFilter(&deferredDrain, deferredDrain._runtimeIRQ));
    assert(deferredDrain._regs.reads == latchedReads && deferredDrain._regs.writes == latchedWrites);
    deferredDrain._rxSetup.pendingMPDUs = 0;
    Ath10kPCIDevice::runtimeIRQAction(&deferredDrain, deferredDrain._runtimeIRQ, 1);
    assert(deferredDrain.services == 2 && !deferredDrain._runtimeIRQDeferred);
    assert(!deferredDrain._runtimeIRQWakePending && deferredDrain._regs.words[irqEnable] != 0);

    // Stop while a deferred MSI is pending: disarm clears the obligation and
    // a queued action must not touch BARs or service after the stop boundary.
    Ath10kPCIDevice deferredStop;
    assert(!deferredStop.startRuntimeWorkerIRQ());
    deferredStop._regs.deferAccess = true;
    assert(Ath10kPCIDevice::runtimeIRQFilter(&deferredStop, deferredStop._runtimeIRQ));
    assert(deferredStop._runtimeIRQWakePending);
    deferredStop.stopRuntimeWorkerIRQ();
    assert(!deferredStop._runtimeIRQWakePending && !deferredStop._runtimeIRQArmed);
    const auto stoppedDeferredReads = deferredStop._regs.reads, stoppedDeferredWrites = deferredStop._regs.writes;
    Ath10kPCIDevice::runtimeIRQAction(&deferredStop, deferredStop._runtimeIRQ, 1);
    assert(deferredStop.services == 0 && deferredStop._regs.reads == stoppedDeferredReads);
    assert(deferredStop._regs.writes == stoppedDeferredWrites);

    // A transiently deferred CE-wrapper summary read is retried by the
    // workloop timer; it must not tear down a healthy firmware runtime.
    {
        Ath10kPCIDevice deferredSummary;
        assert(!deferredSummary.startRuntimeWorkerIRQ());
        assert(Ath10kPCIDevice::runtimeIRQFilter(&deferredSummary, deferredSummary._runtimeIRQ));
        deferredSummary._regs.forceReadResult = true;
        deferredSummary._regs.forcedReadAddress = layout.ceWrapperBaseAddress;
        deferredSummary._regs.forcedReadResult = Ath10kRegisterIO::AccessResult::Deferred;
        Ath10kPCIDevice::runtimeIRQAction(&deferredSummary, deferredSummary._runtimeIRQ, 1);
        assert(deferredSummary.stopped.empty());
        assert(deferredSummary._runtimeIRQDeferred && deferredSummary.timer.armed == 1);
        deferredSummary._regs.forceReadResult = false;
        Ath10kPCIDevice::runtimeIRQAction(&deferredSummary, deferredSummary._runtimeIRQ, 1);
        assert(deferredSummary.stopped.empty());
        assert(!deferredSummary._runtimeIRQDeferred);
    }
    // A one-shot CE state mismatch is retried in IRQ context instead of
    // ending the firmware runtime; the same error still tears down after the
    // bounded retry window expires.
    {
        Ath10kPCIDevice transientState;
        assert(!transientState.startRuntimeWorkerIRQ());
        assert(Ath10kPCIDevice::runtimeIRQFilter(&transientState, transientState._runtimeIRQ));
        transientState.serviceError = "wmi-echo-tx-index";
        Ath10k::mockUptimeNS = 1000ULL * 1000000u;
        Ath10kPCIDevice::runtimeIRQAction(&transientState, transientState._runtimeIRQ, 1);
        assert(transientState.stopped.empty() && transientState._wmiLive.active);
        assert(transientState._wmiLive.stateRetries == 1);
        assert(transientState._wmiLive.stateRetryReason && !strcmp(transientState._wmiLive.stateRetryReason, "wmi-echo-tx-index"));
        assert(transientState.timer.armed == 1);
        Ath10k::mockUptimeNS = 1500ULL * 1000000u;
        Ath10kPCIDevice::runtimeIRQAction(&transientState, transientState._runtimeIRQ, 1);
        assert(transientState.stopped.empty() && transientState._wmiLive.stateRetries == 2);
        Ath10k::mockUptimeNS = 2001ULL * 1000000u;
        Ath10kPCIDevice::runtimeIRQAction(&transientState, transientState._runtimeIRQ, 1);
        assert(!transientState._wmiLive.active && transientState.stopped == "wmi-echo-tx-index");
    }

    Ath10kPCIDevice d;
    assert(!d.startRuntimeWorkerIRQ());
    assert(d.pci.unregisters == 1 && !d._irqRegistered && d._runtimeIRQArmed && d._runtimeIRQ->enabled);
    for (UInt32 ce = 1; ce <= 3; ++ce)
        assert(d._regs.words[Ath10k::ceBaseAddress(ce) + Ath10k::kCEHostIE] == 1);
    assert(!d._regs.words.count(Ath10k::ceBaseAddress(4) + Ath10k::kCEHostIE));
    const auto &l = Ath10k::kQca6174RegisterLayout;
    const UInt32 enable = Ath10k::socCoreOffset(l, Ath10k::kPCIeIntrEnableAddress);
    assert(Ath10kPCIDevice::runtimeIRQFilter(&d, d._runtimeIRQ));
    assert(!d.services && d._irqObservedCount == 1 && d._regs.words[enable] == 0);
    Ath10kPCIDevice::runtimeIRQAction(&d, d._runtimeIRQ, 1);
    assert(d.services == 1 && d._regs.words[enable] != 0 && d._runtimeIRQWorkers == 1);
    d._rxSetup.pendingMPDUs = 65;
    assert(Ath10kPCIDevice::runtimeIRQFilter(&d, d._runtimeIRQ));
    Ath10kPCIDevice::runtimeIRQAction(&d, d._runtimeIRQ, 1);
    assert(d.services == 2 && d._runtimeIRQDeferred && d.timer.armed == 1 && d._regs.words[enable] == 0);
    d._rxSetup.pendingMPDUs = 0;
    d._regs.words[l.ceWrapperBaseAddress] = 0x200;
    Ath10kPCIDevice::runtimeIRQAction(&d, d._runtimeIRQ, 1);
    assert(d._runtimeIRQDeferred && d._runtimeIRQReschedules == 2); // CE arrived during drain
    d._regs.words[l.ceWrapperBaseAddress] = 0;
    d.serviceError = "rx-failure";
    Ath10kPCIDevice::runtimeIRQAction(&d, d._runtimeIRQ, 1);
    assert(d.stopped == "rx-failure" && !d._runtimeIRQArmed && !d._runtimeIRQ->enabled);
    const UInt32 calls = d._regs.reads + d._regs.writes;
    assert(!Ath10kPCIDevice::runtimeIRQFilter(&d, d._runtimeIRQ));
    Ath10kPCIDevice::runtimeIRQAction(&d, d._runtimeIRQ, 1);
    assert(calls == d._regs.reads + d._regs.writes);
    for (UInt32 mode = 0; mode < 4; ++mode) {
        Ath10kPCIDevice bad;
        if (mode == 0)
            bad.pci.fail = true;
        if (mode == 1)
            IOFilterInterruptEventSource::allocationFail = true;
        if (mode == 2)
            bad.loop.fail = true;
        if (mode == 3)
            bad._regs.fail = true;
        assert(bad.startRuntimeWorkerIRQ() && !bad._runtimeIRQArmed);
        IOFilterInterruptEventSource::allocationFail = false;
    }
    Ath10kPCIDevice mask;
    assert(!mask.startRuntimeWorkerIRQ());
    mask._regs.fail = true;
    assert(Ath10kPCIDevice::runtimeIRQFilter(&mask, mask._runtimeIRQ));
    // A filter failure must survive a subsequent otherwise successful MMIO readback.
    mask._regs.fail = false;
    const auto failedCalls = mask._regs.reads + mask._regs.writes;
    assert(mask.runtimeIRQMaskFailure() && !mask.maskRuntimeWorkerIRQ() && !mask.unmaskRuntimeWorkerIRQ());
    assert(mask._regs.reads + mask._regs.writes == failedCalls);
    Ath10kPCIDevice::runtimeIRQAction(&mask, mask._runtimeIRQ, 1);
    assert(mask.stopped == "runtime-irq-mask" && !mask.services);
    // After WillSleep begins, inaccessible PCI must not be touched by new
    // filter/action/mask/unmask work, even before the gated stop executes.
    Ath10kPCIDevice asleep;
    assert(!asleep.startRuntimeWorkerIRQ());
    asleep.powerBlocked = true;
    asleep._regs.fail = true;
    const UInt32 beforeSleep = asleep._regs.reads + asleep._regs.writes;
    assert(!Ath10kPCIDevice::runtimeIRQFilter(&asleep, asleep._runtimeIRQ));
    Ath10kPCIDevice::runtimeIRQAction(&asleep, asleep._runtimeIRQ, 1);
    assert(asleep.maskRuntimeWorkerIRQ() && asleep.unmaskRuntimeWorkerIRQ());
    assert(beforeSleep == asleep._regs.reads + asleep._regs.writes && !asleep.services && asleep.stopped.empty());
    asleep.powerBlocked = false;
    assert(Ath10kPCIDevice::runtimeIRQFilter(&asleep, asleep._runtimeIRQ));
    Ath10kPCIDevice::runtimeIRQAction(&asleep, asleep._runtimeIRQ, 1);
    assert(asleep.stopped == "runtime-irq-mask"); // Real failure while awake is fatal.
    // INTx must ignore another device sharing the line without masking it.
    const UInt32 cause = Ath10k::socCoreOffset(layout, Ath10k::kPCIeIntrCauseAddress);
    {
        Ath10kPCIDevice legacy;
        legacy._irqMessaged = false;
        assert(!legacy.startRuntimeWorkerIRQ());
        assert(std::string(legacy._runtimeStatus) == "wmi-intx-worker" && legacy.pci.command == 7);
        const auto writes = legacy._regs.writes;
        legacy._regs.words[cause] = 1;
        assert(!Ath10kPCIDevice::runtimeIRQFilter(&legacy, legacy._runtimeIRQ));
        assert(legacy._regs.writes == writes && !legacy._irqObservedCount && !legacy.services);
        assert(legacy._runtimeIRQIntxNotOursCount == 1);
        legacy._regs.words[cause] = Ath10k::kPCIeIntrFirmwareMask;
        assert(Ath10kPCIDevice::runtimeIRQFilter(&legacy, legacy._runtimeIRQ));
        assert(legacy._regs.words[irqEnable] == 0 && legacy._irqObservedCount == 1);
        assert(legacy._runtimeIRQIntxOwnedCount == 1);
        Ath10kPCIDevice::runtimeIRQAction(&legacy, legacy._runtimeIRQ, 1);
        assert(legacy.services == 1 && legacy._regs.words[irqEnable] != 0 && legacy.stopped.empty());
        legacy.powerBlocked = true;
        const auto reads = legacy._regs.reads;
        assert(!Ath10kPCIDevice::runtimeIRQFilter(&legacy, legacy._runtimeIRQ) && legacy._regs.reads == reads);
        legacy.powerBlocked = false;
        legacy._regs.failAddress = cause;
        assert(Ath10kPCIDevice::runtimeIRQFilter(&legacy, legacy._runtimeIRQ));
        assert(legacy._runtimeIRQIntxCauseReadFailureCount == 1);
        Ath10kPCIDevice::runtimeIRQAction(&legacy, legacy._runtimeIRQ, 1);
        assert(legacy.stopped == "runtime-irq-mask" && legacy.services == 1);
    }
    for (const auto outcome : {Ath10kRegisterIO::AccessResult::Deferred,
                               Ath10kRegisterIO::AccessResult::Denied,
                               Ath10kRegisterIO::AccessResult::Fault}) {
        Ath10kPCIDevice typedFailure;
        typedFailure._irqMessaged = false;
        assert(!typedFailure.startRuntimeWorkerIRQ());
        typedFailure._regs.forceReadResult = true;
        typedFailure._regs.forcedReadResult = outcome;
        assert(Ath10kPCIDevice::runtimeIRQFilter(&typedFailure, typedFailure._runtimeIRQ));
        assert(typedFailure._runtimeIRQIntxCauseReadFailureCount == 1);
        assert(typedFailure._runtimeIRQMaskFailed);
        assert(typedFailure._runtimeIRQIntxCauseDeferredCount == (outcome == Ath10kRegisterIO::AccessResult::Deferred));
        assert(typedFailure._runtimeIRQIntxCauseDeniedCount == (outcome == Ath10kRegisterIO::AccessResult::Denied));
        assert(typedFailure._runtimeIRQIntxCauseFaultCount == (outcome == Ath10kRegisterIO::AccessResult::Fault));
        typedFailure.stopRuntimeWorkerIRQ();
    }
    {
        Ath10kPCIDevice allOnes;
        allOnes._irqMessaged = false;
        assert(!allOnes.startRuntimeWorkerIRQ());
        allOnes._regs.words[cause] = 0xffffffffu;
        assert(Ath10kPCIDevice::runtimeIRQFilter(&allOnes, allOnes._runtimeIRQ));
        assert(allOnes._runtimeIRQIntxCauseAllOnesCount == 1);
        assert(allOnes._runtimeIRQMaskFailed);
        allOnes.stopRuntimeWorkerIRQ();
    }
    {
        Ath10kPCIDevice maskFailure;
        maskFailure._irqMessaged = false;
        assert(!maskFailure.startRuntimeWorkerIRQ());
        maskFailure._regs.words[cause] = Ath10k::kPCIeIntrFirmwareMask;
        maskFailure._regs.failAddress = enable;
        assert(Ath10kPCIDevice::runtimeIRQFilter(&maskFailure, maskFailure._runtimeIRQ));
        assert(maskFailure._runtimeIRQIntxOwnedCount == 1);
        assert(maskFailure._runtimeIRQIntxMaskFailureCount == 1);
        assert(maskFailure._runtimeIRQMaskFailed);
        maskFailure.stopRuntimeWorkerIRQ();
    }
    {
        Ath10kPCIDevice fail;
        fail._irqMessaged = false;
        fail.pci.configFail = true;
        assert(std::string(fail.startRuntimeWorkerIRQ()) == "runtime-intx-pci-enable" && fail._regs.words[irqEnable] == 0);
        fail.stopRuntimeWorkerIRQ();
    }
    Ath10kPCIDevice schedule;
    assert(!schedule.startRuntimeWorkerIRQ());
    schedule.timer.fail = true;
    schedule._rxSetup.pendingMPDUs = 1;
    Ath10kPCIDevice::runtimeIRQAction(&schedule, schedule._runtimeIRQ, 1);
    assert(schedule.stopped == "runtime-timer-failed");
}
