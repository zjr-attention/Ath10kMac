#include <cassert>
#include <cstdio>
#include <mutex>
#include <atomic>
#include <thread>
#include <functional>
#include <vector>
#include "Ath10kWMI.hpp"
#include "Ath10kRuntimePower.hpp"
#include "Ath10kRegisterIO.hpp"
static std::function<void()> onSync;
static Ath10kRegisterIO::AccessResult testAccessResult = Ath10kRegisterIO::AccessResult::Granted;
static UInt32 testAccessEnds = 0;
static Ath10kRegisterIO::AccessResult testAccessHook(void *, UInt32, UInt64 &token)
{
    token = 0x1234;
    return testAccessResult;
}
static void testAccessEnd(void *, UInt32, UInt64 token)
{
    assert(token == 0x1234);
    ++testAccessEnds;
}
void OSSynchronizeIO()
{
    if (onSync)
        onSync();
}
static std::function<void(UInt32)> onDelay;
static void IODelay(UInt32 us)
{
    if (onDelay)
        onDelay(us);
}
using IOInterruptState = UInt32;
static thread_local bool mockInterruptContext = false;
static bool ml_at_interrupt_context() { return mockInterruptContext; }
static IOInterruptState ml_set_interrupts_enabled(bool) { return 1; }
struct IOSimpleLock {
    std::mutex mutex;
    std::atomic<bool> held { false }, contended { false };
};
static IOSimpleLock *IOSimpleLockAlloc() { return new IOSimpleLock; }
static IOInterruptState IOSimpleLockLockDisableInterrupt(IOSimpleLock *p)
{
    if (!p->mutex.try_lock()) {
        p->contended = true;
        p->mutex.lock();
    }
    p->held = true;
    return 1;
}
static bool IOSimpleLockTryLock(IOSimpleLock *p)
{
    if (!p->mutex.try_lock()) {
        p->contended = true;
        return false;
    }
    p->held = true;
    return true;
}
static void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *p, IOInterruptState s)
{
    assert(s == 1 && p->held);
    p->held = false;
    p->mutex.unlock();
}
namespace Ath10k {
static UInt64 nowMs = 100;
UInt64 uptimeNS() { return nowMs * 1000000u; }
} // namespace Ath10k
struct PCI {
    UInt16 control = 0x8144;
    bool fail = false;
    UInt16 configRead16(UInt8 o)
    {
        assert(o == 0x50);
        return fail ? 0xffff : control;
    }
    void configWrite16(UInt8, UInt16 v)
    {
        if (!fail)
            control = v;
    }
};
class Ath10kPCIDevice {
public:
    Ath10kRegisterIO _regs;
    std::vector<UInt32> bar = std::vector<UInt32>(0x90000 / 4);
    PCI pci;
    PCI *_pci = &pci;
    bool _hasPCIe = true, _aspmDisableAttempted = true;
    UInt8 _pcieCapOffset = 0x40;
    UInt16 _pcieLinkControlBefore = 0x8146;
    IOSimpleLock *_runtimeWakeLock = nullptr;
    bool _irqMessaged = false;
    Ath10k::RuntimePowerState _runtimePower {};
    bool _runtimeWakeAsserted = true, _runtimePowerCleanup = false, _runtimeASPM = false, _runtimeIRQArmed = true, _dmaQuarantine = false, blocked = false;
    Ath10k::ConnectionState _connection {};
    Ath10k::WMIRuntimeState _wmiLive {};
    Ath10k::WMIScanState _wmiScan {};
    Ath10k::WMIBootstrapState _wmi {};
    struct {
        UInt32 pendingMPDUs = 0, rxDoneConsecutiveWaits = 0;
    } _rxSetup;
    bool powerIOBlocked() { return blocked; }
    bool prepareRuntimePower();
    bool finishRuntimePower();
    bool runtimeASPM(bool);
    void publishRuntimePower();
    template <class... T>
    void setProperty(T...) { }
    const char *idleRuntimePower(bool, bool &);
    static Ath10kRegisterIO::AccessResult runtimeMMIOBegin(void *, UInt32, UInt64 &);
    static void runtimeMMIOEnd(void *, UInt32, UInt64);
    Ath10kPCIDevice()
    {
        _regs.attach(reinterpret_cast<UInt8 *>(bar.data()), bar.size() * 4);
        _wmiLive.active = true;
        _wmiScan.completed = true;
        _connection.stage = Ath10k::LinkStage::Connected;
        _connection.portAuthorized = true;
        _connection.radio.requestedPS = _connection.radio.appliedPS = true;
        bar[Ath10k::rtcStateOffset(Ath10k::kQca6174RegisterLayout) / 4] = Ath10k::kQca6174RegisterLayout.rtcStateValueOn;
    }
    ~Ath10kPCIDevice()
    {
        _regs.detach();
        delete _runtimeWakeLock;
    }
};
#include "runtime_power_methods.inc"
int main()
{
    Ath10kPCIDevice d;
    assert(d.prepareRuntimePower());
    bool asleep = false;
    const auto &l = Ath10k::kQca6174RegisterLayout;
    const UInt32 rtc = Ath10k::rtcStateOffset(l);
    assert(!d.idleRuntimePower(false, asleep) && !asleep && d.pci.control == 0x8144);
    Ath10k::nowMs = 160;
    // Default P0 mitigation: target idle sleep is disabled, so the MMIO hook
    // never has to poll RTC while holding the interrupt-disabling wake lock.
    assert(!d.idleRuntimePower(false, asleep) && !asleep && d._runtimePower.awake);
    d.bar[rtc / 4] = l.rtcStateValueOn;
    UInt32 delays = 0;
    onDelay = [&](UInt32 us) {delays+=us;d.bar[rtc/4]=l.rtcStateValueOn; };
    assert(d._regs.write32(0x100, 42) && d._runtimeWakeAsserted && delays == 0 && d._runtimePower.wakes == 0 && !d._runtimeWakeLock->held);
    UInt32 v = 0;
    assert(d._regs.read32(0x100, v) && v == 42);
    // Typed outcomes never touch BAR or call end unless begin granted a lease.
    d._regs.setAccessHook(testAccessHook, testAccessEnd, nullptr);
    const UInt32 endsBeforeTyped = testAccessEnds;
    testAccessResult = Ath10kRegisterIO::AccessResult::Deferred;
    assert(d._regs.read32Result(0x100, v) == Ath10kRegisterIO::AccessResult::Deferred);
    assert(d._regs.write32Result(0x100, 99) == Ath10kRegisterIO::AccessResult::Deferred);
    assert(testAccessEnds == endsBeforeTyped);
    testAccessResult = Ath10kRegisterIO::AccessResult::Denied;
    assert(d._regs.read32Result(0x100, v) == Ath10kRegisterIO::AccessResult::Denied);
    testAccessResult = Ath10kRegisterIO::AccessResult::Fault;
    assert(d._regs.write32Result(0x100, 99) == Ath10kRegisterIO::AccessResult::Fault);
    assert(testAccessEnds == endsBeforeTyped);
    testAccessResult = Ath10kRegisterIO::AccessResult::Granted;
    assert(d._regs.write32Result(0x100, 77) == Ath10kRegisterIO::AccessResult::Granted);
    assert(testAccessEnds == endsBeforeTyped + 1);
    d._regs.setAccessHook(Ath10kPCIDevice::runtimeMMIOBegin, Ath10kPCIDevice::runtimeMMIOEnd, &d);
    assert(d._regs.write32(0x100, 42));
    assert(d._regs.read32(0x100, v) && v == 42);
    const UInt32 wakes = d._runtimePower.wakes;
    assert(!d._regs.read32(1, v) && !d._regs.write32(0x90000, 7) && d._runtimePower.wakes == wakes); // bounds before wake
    assert(d._regs.read32Result(1, v) == Ath10kRegisterIO::AccessResult::Fault);
    assert(d._regs.write32Result(0x90000, 7) == Ath10kRegisterIO::AccessResult::Fault);
    d._connection.dataPending = 1;
    Ath10k::nowMs = 300;
    assert(!d.idleRuntimePower(false, asleep) && !asleep);
    d._connection.dataPending = 0;
    d._connection.maintenance.blocked = true;
    assert(!d.idleRuntimePower(false, asleep) && !asleep);
    d._connection.maintenance.blocked = false;
    d._connection.eapolPause = true;
    assert(!d.idleRuntimePower(false, asleep) && !asleep);
    d._connection.eapolPause = false;
    assert(!d.idleRuntimePower(true, asleep) && !asleep); // deferred IRQ/RX keeps wake
    // Force a second CPU to attempt sleep between the before-MMIO hook and
    // the actual volatile read. It must block until that read and its fence finish.
    std::thread sleeper;
    bool launched = false;
    d._runtimeWakeLock->contended = false;
    onSync = [&]() {if(launched)return;launched=true;sleeper=std::thread([&](){assert(!d.idleRuntimePower(false,asleep));});
        while(!d._runtimeWakeLock->contended)std::this_thread::yield();
        assert(d._runtimePower.awake); };
    assert(d._regs.read32(0x100, v) && v == 42);
    sleeper.join();
    onSync = nullptr;
    assert(!asleep && d._runtimePower.awake); // target idle sleep is disabled by default
    d.blocked = true;
    assert(d._regs.read32Result(0x100, v) == Ath10kRegisterIO::AccessResult::Denied);
    assert(!d._runtimeWakeLock->held);
    assert(d.finishRuntimePower() && d._runtimePower.awake && d.pci.control == 0x8144); // PM cleanup owns wake before reset
    d.blocked = false;
    d._runtimePowerCleanup = false;
    d._runtimePower.awake = false;
    d.bar[rtc / 4] = 0xffffffffu;
    assert(!d._regs.write32(0x100, 8) && d.bar[0x100 / 4] == 42 && !d._runtimeWakeLock->held);
    d.bar[rtc / 4] = 0;
    onDelay = nullptr;
    assert(!d._regs.read32(0x100, v) && d._runtimePower.failures == 2); // bounded timeout, no access
    // 中断上下文仍会尝试唤醒，但等待预算限制为 200 us。
    UInt32 isrDelays = 0;
    onDelay = [&](UInt32 us) {isrDelays += us; };
    const UInt32 failuresBefore = d._runtimePower.failures;
    mockInterruptContext = true;
    assert(!d._regs.read32(0x100, v) && d._runtimePower.failures == failuresBefore + 1);
    mockInterruptContext = false;
    onDelay = nullptr;
    assert(isrDelays >= Ath10k::kInterruptWakeTimeoutUs && isrDelays < Ath10k::kRuntimeWakeTimeoutUs);
    d.bar[rtc / 4] = l.rtcStateValueOn;
    assert(d._regs.read32(0x100, v) && v == 42);
    // An MSI filter must not wake a sleeping target. A normal worker on
    // another CPU must still take the blocking wake path while that filter
    // is active; interrupt context is per-CPU, never a device-wide state.
    d._irqMessaged = true;
    d._runtimePower.awake = false;
    d.bar[rtc / 4] = 0;
    UInt32 msiDelays = 0;
    onDelay = [&](UInt32 us) { msiDelays += us; };
    mockInterruptContext = true;
    assert(d._regs.read32Result(0x100, v) == Ath10kRegisterIO::AccessResult::Deferred);
    mockInterruptContext = false;
    assert(!msiDelays && !d._runtimePower.awake);
    std::atomic<bool> filterEntered { false }, releaseFilter { false };
    std::thread filter([&] {
        mockInterruptContext = true;
        filterEntered = true;
        while (!releaseFilter)
            std::this_thread::yield();
        mockInterruptContext = false;
    });
    while (!filterEntered)
        std::this_thread::yield();
    onDelay = [&](UInt32 us) {
        msiDelays += us;
        d.bar[rtc / 4] = l.rtcStateValueOn;
    };
    assert(d._regs.read32(0x100, v) && v == 42 && d._runtimePower.awake);
    assert(msiDelays == 5);
    releaseFilter = true;
    filter.join();
    onDelay = nullptr;
    d._pcieLinkControlBefore = 0x8144;
    assert(d.runtimeASPM(true) && d.pci.control == 0x8144 && !d._runtimeASPM); // BIOS disabled ASPM
    d.pci.fail = true;
    assert(!d.runtimeASPM(true));
    puts("Runtime PCIe power passed: idle gates, original ASPM bits, MMIO wake/order/lock race, PM cleanup, all-ones failure and bounded timeout.");
}
