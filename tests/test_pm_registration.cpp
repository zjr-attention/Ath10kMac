// Exercise extracted production PM registration, bounded wait and teardown
// decisions. Mock IOKit requests are not proof of real PM or DMA behavior.
#include <cassert>
#include <cstdint>
#include "Ath10kPMTrace.hpp"
using UInt32 = uint32_t;
using UInt64 = uint64_t;
using IOReturn = int;
constexpr int kIOReturnSuccess = 0, kIOReturnNotReady = 1, kIOReturnBadArgument = 2, kIOReturnError = 3;
constexpr unsigned kIOPMPowerStateVersion1 = 1, kIOPMDeviceUsable = 2, kIOPMPowerOn = 4;
struct IOPMPowerState {
    unsigned long version, capability, output, input, a, b, c, d, e, f, g, h;
};
class Ath10kPCIDevice;
using IOService = Ath10kPCIDevice;
using OSObject = Ath10kPCIDevice;
#define OSDynamicCast(type, p) (p)
static void OSBitOrAtomic(unsigned value, volatile UInt32 *p) { *p |= value; }
static unsigned sleeps = 0;
static Ath10kPCIDevice *sleepTarget = nullptr;
static unsigned readyAt = 0, blockAt = 0;
static void IOSleep(unsigned ms);
struct Timer {
    void cancelTimeout() { }
    void disable() { }
};
struct Gate {
    template <class F>
    int runAction(F f, Ath10kPCIDevice *d) { return f(d, nullptr, nullptr, nullptr, nullptr); }
};
class Ath10kPCIDevice {
public:
    Gate gate;
    Gate *_wmiWorkLoop = &gate;
    Ath10kPCIDevice *_pci = this;
    bool _pmRegistrationSubmitted = false, _pmStopping = false, _pmTeardownSafe = false;
    bool property = true, inactive = false, _dmaQuarantine = false, _systemSuspended = false;
    bool _runtimeActive = false, _runtimeInterruptsEnabled = false, _runtimeWakeAsserted = false;
    bool _irqRegistered = false, _irqEnabled = false, _irqPrepared = false;
    int _irqIndex = 0;
    Timer *_wmiTimer = nullptr;
    struct {
        bool prepared = true, active = false;
        const char *status = "prepared";
    } _wmiLive;
    struct {
        bool needsRestart = false, dmaIsolated = false;
        const char *status = "active";
    } _power;
    volatile UInt32 _powerIOBlock = 0;
    unsigned state = 0, registrations = 0, ends = 0, isolations = 0, restores = 0, hostStops = 0;
    IOReturn registerResult = 0;
    bool isolateOK = true;
    bool powerIOBlocked() { return _powerIOBlock != 0; }
    bool isInactive() { return inactive; }
    unsigned getPowerState() { return state; }
    static bool pmPropertyPresent(IOService *s) { return s && s->property; }
    IOReturn registerPowerDriver(IOService *d, IOPMPowerState *table, unsigned n)
    {
        assert(d == this && n == 2 && table[0].input == 0 && table[1].input == kIOPMPowerOn && table[1].output == kIOPMPowerOn);
        ++registrations;
        return registerResult;
    }
    template <class... T>
    void setProperty(T...) { }
    void pmTraceEvent(Ath10k::PMTraceEvent, UInt32 = 0, UInt32 = 0, UInt32 = 0) { }
    void pmTraceSnapshot(Ath10k::PMTraceEvent, IOService *) { }
    void stopRuntimeWorkerIRQ() { ++hostStops; }
    void disableInterrupt(int) { }
    void unregisterInterrupt(int) { }
    void publishPowerState() { }
    void endWMIRuntime(const char *)
    {
        assert(state == 1 || !_pmRegistrationSubmitted);
        ++ends;
        _wmiLive.prepared = _wmiLive.active = false;
    }
    bool stopRuntimeCEIRQ()
    {
        _runtimeActive = _runtimeInterruptsEnabled = false;
        return true;
    }
    bool quiesceTargetAfterBMI() { return true; }
    void releaseTargetWake(bool) { }
    void restorePCIeBringupParity() { ++restores; }
    bool stopDMAForRelease(bool force)
    {
        assert(force);
        ++isolations;
        return isolateOK;
    }
    IOReturn registerWithPolicyMaker(IOService *);
    bool pmReadyForRuntime();
    bool pmCanQuiesce();
    bool waitForInitialPower();
    void quarantineRuntimeWithoutMMIO(const char *);
    bool preparePowerTeardown();
    static IOReturn controlPMTeardown(OSObject *, void *, void *, void *, void *);
};
static void IOSleep(unsigned ms)
{
    assert(ms == 20);
    ++sleeps;
    if (sleepTarget && sleeps == readyAt)
        sleepTarget->state = 1;
    if (sleepTarget && sleeps == blockAt)
        sleepTarget->_powerIOBlock = 1;
}
#include "pm_registration_methods.inc"
int main()
{
    Ath10kPCIDevice d, other;
    assert(d.registerWithPolicyMaker(nullptr) == kIOReturnBadArgument);
    assert(d.registerWithPolicyMaker(&other) == kIOReturnBadArgument);
    d.property = false;
    assert(d.registerWithPolicyMaker(&d) == kIOReturnNotReady && !d.registrations);
    d.property = true;
    d.registerResult = kIOReturnError;
    assert(d.registerWithPolicyMaker(&d) == kIOReturnError && !d._pmRegistrationSubmitted);
    d.registerResult = 0;
    assert(d.registerWithPolicyMaker(&d) == 0 && d.registrations == 2);
    assert(d.registerWithPolicyMaker(&d) == 0 && d.registrations == 2);
    assert(!d.pmReadyForRuntime());
    sleepTarget = &d;
    readyAt = 3;
    sleeps = 0;
    assert(d.waitForInitialPower() && sleeps == 3 && d.pmReadyForRuntime());
    assert(d.preparePowerTeardown() && d.ends == 1 && d.isolations == 1 && d._powerIOBlock == 3);
    assert(d.preparePowerTeardown() && d.ends == 1 && d.isolations == 1);
    Ath10kPCIDevice timeout;
    assert(timeout.registerWithPolicyMaker(&timeout) == 0);
    sleepTarget = &timeout;
    sleeps = 0;
    readyAt = 0;
    assert(!timeout.waitForInitialPower() && sleeps == 250);
    assert(!timeout.preparePowerTeardown() && timeout._dmaQuarantine && !timeout.ends && !timeout.isolations && !timeout.restores);
    Ath10kPCIDevice blocked;
    assert(blocked.registerWithPolicyMaker(&blocked) == 0);
    sleepTarget = &blocked;
    sleeps = 0;
    blockAt = 2;
    assert(!blocked.waitForInitialPower() && sleeps == 2);
    Ath10kPCIDevice suspended;
    assert(suspended.registerWithPolicyMaker(&suspended) == 0);
    suspended._systemSuspended = true;
    suspended._power.dmaIsolated = true;
    suspended._wmiLive.prepared = false;
    assert(suspended.preparePowerTeardown() && !suspended.ends && !suspended.isolations && !suspended.restores);
    Ath10kPCIDevice unsafe;
    assert(unsafe.registerWithPolicyMaker(&unsafe) == 0);
    unsafe.state = 1;
    unsafe.isolateOK = false;
    assert(!unsafe.preparePowerTeardown() && unsafe._dmaQuarantine && unsafe.isolations == 1);
}
