#define ATH10K_AP_MAINTENANCE_TEST
#include "test_connection.cpp"
#include <cstdio>

class WatchdogDriver : public ConnectionDriver {
public:
    UInt8 frame[64] {};
    using mbuf_t = UInt8 *;
    enum : UInt32 { kIOReturnOutputSuccess = 0, kIOReturnOutputDropped = 1, kIOReturnOutputStall = 0x102 };
    unsigned freed = 0;
    UInt32 mbuf_pkthdr_len(mbuf_t packet) { assert(packet == frame); return sizeof(frame); }
    int mbuf_copydata(mbuf_t packet, unsigned offset, unsigned length, UInt8 *out)
    {
        assert(!freed && packet == frame && !offset && length == sizeof(frame));
        memcpy(out, packet, length);
        return 0;
    }
    void freePacket(mbuf_t packet) { assert(packet == frame && !freed); ++freed; }
    UInt32 outputPacket(mbuf_t, void *);
    WatchdogDriver()
    {
        connect();
        assert(networkUp && _wmiLive.active);
        _regs.tx4Consume = []() { };
        frame[12] = 8;
        for (unsigned i = 0; i < Ath10k::kDataTxSlots; ++i) {
            auto &b = _dataBuffers[i];
            b.payload.isAllocated = b.command.isAllocated = b.fragments.isAllocated = false;
            b.payload.iovm = 0x2000000 + i * 0x10000;
            b.command.iovm = b.payload.iovm + 0x1000;
            b.fragments.iovm = b.payload.iovm + 0x2000;
        }
    }
    UInt16 submit(UInt64 now)
    {
        assert(!submitDataPacket(frame, sizeof(frame), now));
        return _connection.txId;
    }
    void complete(UInt16 id)
    {
        auto p = completion(id);
        assert(!Ath10k::parseHTTSetup(p.data(), p.size(), 1, _wmi.credits, _rxSetup, &_connection));
    }
    void fill()
    {
        for (unsigned i = 0; i < Ath10k::kDataTxSlots; ++i)
            submit(1800);
        assert(!serviceDataTX(1810));
    }
};

#include <network_output_method.inc>

int main()
{
    // Exercise the IOKit callback itself. No outstanding TX completion can wake
    // a stalled queue when the first packet fails before the CE4 write.
    for (bool deferDoorbell : { true, false }) {
        auto device = std::make_unique<WatchdogDriver>();
        auto &d = *device;
        auto &s = d._connection;
        d.queueEnabled = true;
        memcpy(d.frame + 6, s.local, 6);
        d._regs.tx4DeferWrite = deferDoorbell;
        d._ceSrcRings[4].syncInOK = deferDoorbell;
        assert(d.outputPacket(d.frame, nullptr) == WatchdogDriver::kIOReturnOutputStall);
        assert(!s.dataPending && !d.freed && s.stallTransient == 1 && s.txTransientRetries == 1);
        assert(s.dataDoorbellDeferred == unsigned(deferDoorbell));
        d._regs.tx4DeferWrite = false;
        d._ceSrcRings[4].syncInOK = true;
        assert(!d.serviceDataTX(1810));
        assert(d.queue.wakes == 1 && !d._dataTXStalled);
        assert(!d.serviceDataTX(1820) && d.queue.wakes == 1);
        assert(d.outputPacket(d.frame, nullptr) == WatchdogDriver::kIOReturnOutputSuccess);
        assert(s.dataPending == 1 && d.freed == 1 && !s.txTransientRetries);
        d.complete(s.txId);
        assert(!d.serviceDataTX(1830) && !s.dataPending);
        d.releaseWMIRuntime();
    }
    // An unresolved failure must exhaust the bounded retry budget. Paused
    // traffic must keep the pending wake until the blocker is released.
    {
        auto device = std::make_unique<WatchdogDriver>();
        auto &d = *device;
        auto &s = d._connection;
        d.queueEnabled = true;
        memcpy(d.frame + 6, s.local, 6);
        d._regs.tx4DeferWrite = true;
        for (UInt32 i = 0; i < Ath10k::kDataTxTransientRetries; ++i) {
            assert(d.outputPacket(d.frame, nullptr) == WatchdogDriver::kIOReturnOutputStall);
            s.txPauseMask = 2;
            assert(!d.serviceDataTX(1810 + 20 * i) && d.queue.wakes == i);
            s.txPauseMask = 0;
            assert(!d.serviceDataTX(1820 + 20 * i) && d.queue.wakes == i + 1);
            assert(!s.dataPending && !d.freed);
        }
        assert(d.outputPacket(d.frame, nullptr) == WatchdogDriver::kIOReturnOutputDropped);
        assert(d.freed == 1 && !s.dataPending && s.stage == Ath10k::LinkStage::Failed);
        d.releaseWMIRuntime();
    }
    {
        Ath10k::ConnectionState s {};
        s.stage = Ath10k::LinkStage::Connected;
        s.portAuthorized = true;
        s.maintenance.blocked = true;
        assert(Ath10k::dataTXBlocked(s) && Ath10k::dataTXStallReason(s) == Ath10k::DataTxStallReason::Other);
        s.maintenance.blocked = false;
        s.dataPending = Ath10k::kDataTxSlots;
        assert(Ath10k::dataTXBlocked(s) && Ath10k::dataTXStallReason(s) == Ath10k::DataTxStallReason::Slots);
        s.dataPending = 0;
        s.txPauseMask = 1;
        assert(Ath10k::dataTXStallReason(s) == Ath10k::DataTxStallReason::FirmwarePause);
        s.eapolPause = true;
        assert(Ath10k::dataTXStallReason(s) == Ath10k::DataTxStallReason::Management);
    }
    // Firmware retains one payload while newer traffic completes normally.
    // Age alone must not reset the driver, free DMA, or reuse this ID/buffer.
    {
        WatchdogDriver d;
        const auto old = d.submit(1800);
        assert(!d.serviceDataTX(1810));
        const auto retainedAddress = d._dataBuffers[0].payload.dmaAddress();
        assert(!d.serviceDataTX(7000));
        assert(d._connection.dataPending == 1);
        assert(d._connection.dataTX[0].owned && d._connection.dataTX[0].ceConsumed && !d._connection.dataTX[0].complete);
        assert(d._connection.dataDelayed == 1 && !d._connection.dataTimeouts);
        const auto fresh = d.submit(7010);
        assert(fresh != old);
        d.complete(fresh);
        assert(!d.serviceDataTX(7020) && d._connection.dataPending == 1 && d._connection.txPackets > 0);
        assert(d._dataBuffers[0].payload.dmaAddress() == retainedAddress && d._connection.dataTX[0].owned);
        assert(!d.serviceDataTX(60000) && d._connection.dataDelayed == 1);
        d.complete(old);
        assert(!d.serviceDataTX(60010));
        assert(!d._connection.dataPending);
        assert(!d._connection.dataStallArmed && !d._connection.dataPauseArmed && !d._connection.dataTimeouts);
        d.releaseWMIRuntime();
    }
    // A single CE4 snapshot mismatch is visibility lag, not corruption. The
    // same completion must resume once the write index is readable again.
    {
        WatchdogDriver d;
        const auto id = d.submit(1800);
        d.complete(id);
        ++d._regs.tx4Written;
        assert(!d.serviceDataTX(1810));
        assert(d._connection.dataPending == 1 && !d._connection.dataTimeouts);
        --d._regs.tx4Written;
        assert(!d.serviceDataTX(1820));
        assert(!d._connection.dataPending && !d._connection.dataTimeouts);
        d.releaseWMIRuntime();
    }
    // A CE4 state that never becomes coherent still has a hard five-second
    // bound, so retrying cannot hide a real fault forever.
    {
        WatchdogDriver d;
        const auto id = d.submit(1800);
        d.complete(id);
        ++d._regs.tx4Written;
        assert(!d.serviceDataTX(1810));
        assert(!d.serviceDataTX(6799));
        assert(!strcmp(d.serviceDataTX(6800), "data-tx-completion-ce-timeout"));
        assert(d._connection.dataPending == 1 && d._connection.dataTimeouts == 1);
        d.releaseWMIRuntime();
    }
    // A CE transport stall still fails at five seconds, including during scan.
    for (bool scanning : { false, true }) {
        WatchdogDriver d;
        d._regs.tx4Timeout = true;
        d.submit(1800);
        d._wmiScan.completed = !scanning;
        assert(!d.serviceDataTX(6799));
        assert(!strcmp(d.serviceDataTX(6800), "data-tx-completion-timeout"));
        assert(d._connection.dataPending == 1 && d._connection.dataTX[0].owned && !d._connection.dataTX[0].ceConsumed);
        assert(d._connection.dataTimeouts == 1);
        d.releaseWMIRuntime();
    }
    // HTT alone never releases a buffer whose command is still owned by CE.
    {
        WatchdogDriver d;
        d._regs.tx4Timeout = true;
        const auto id = d.submit(1800);
        d.complete(id);
        assert(!d.serviceDataTX(1810) && d._connection.dataPending == 1);
        assert(d.serviceDataTX(6800) && d._connection.dataTX[0].owned);
        d.releaseWMIRuntime();
    }
    // Full queue with no progress keeps the five-second recovery bound.
    {
        WatchdogDriver d;
        d.fill();
        assert(d._connection.dataStallArmed);
        assert(!d.serviceDataTX(6809));
        assert(!strcmp(d.serviceDataTX(6810), "data-tx-completion-timeout"));
        assert(d._connection.dataPending == Ath10k::kDataTxSlots && d._connection.dataTimeouts == 1);
        for (const auto &slot : d._connection.dataTX)
            assert(slot.owned && !slot.complete);
        d.releaseWMIRuntime();
    }
    // Genuine completions drain/wake the queue even if its first ID is old.
    {
        WatchdogDriver d;
        d.fill();
        const auto old = d._connection.dataTX[0].id;
        d.queueEnabled = true;
        d._dataTXStalled = true;
        for (unsigned i = 1; i < Ath10k::kDataTxSlots; ++i)
            d.complete(d._connection.dataTX[i].id);
        assert(!d.serviceDataTX(6810));
        assert(d._connection.dataPending == 1 && d.queue.wakes == 1);
        d._connection.txId = static_cast<UInt16>((old + 1055) % 1056);
        assert(d.submit(6820) != old && d._connection.dataTX[0].owned);
        assert(!d.serviceDataTX(6830) && !d._connection.dataStallArmed);
        d.releaseWMIRuntime();
    }
    // Legitimate firmware/scan pauses defer the firmware queue watchdog only.
    // A stuck pause is bounded; resume receives a fresh stall window.
    for (bool scanning : { false, true }) {
        WatchdogDriver d;
        d.fill();
        if (scanning)
            d._wmiScan.completed = false;
        else
            d._connection.txPauseMask = 2;
        assert(!d.serviceDataTX(2000) && d._connection.dataPauseArmed && !d._connection.dataStallArmed);
        assert(!d.serviceDataTX(20000));
        d._wmiScan.completed = true;
        d._connection.txPauseMask = 0;
        assert(!d.serviceDataTX(20010) && !d._connection.dataPauseArmed);
        assert(!d.serviceDataTX(25009));
        assert(d.serviceDataTX(25010));
        d.releaseWMIRuntime();
        WatchdogDriver hung;
        hung.fill();
        if (scanning)
            hung._wmiScan.completed = false;
        else
            hung._connection.txPauseMask = 2;
        const UInt64 deadline = 2000 + (scanning ? Ath10k::kWMIScanHostMs : 30000);
        assert(!hung.serviceDataTX(2000));
        assert(!hung.serviceDataTX(deadline - 1));
        assert(!strcmp(hung.serviceDataTX(deadline), "data-tx-pause-timeout"));
        assert(hung._connection.dataPending == Ath10k::kDataTxSlots);
        hung.releaseWMIRuntime();
    }
    // All completions can arrive while EAPOL or another independent gate
    // still blocks TX. Clearing that gate must resume without another HTT event.
    for (int gate = 0; gate < 8; ++gate) {
        WatchdogDriver d;
        auto &s = d._connection;
        const auto id = d.submit(1800);
        d.queueEnabled = true;
        d._dataTXStalled = true;
        auto block = [&](bool v) {switch(gate){
            case 0:s.eapolPause=v;break;
            case 1:s.maintenance.blocked=v;break;
            case 2:s.radio.blocked=v;break;
            case 3:s.csa.blocked=v;break;
            case 4:s.probe.active=v;break;
            case 5:s.spectrum.pending=v;break;
            case 6:s.txOwned=v;break;
            case 7:s.txPauseMask=v?2:0;break;
        } };
        block(true);
        d.complete(id);
        assert(!d.serviceDataTX(1810));
        assert(!s.dataPending && d._dataTXStalled && !d.queue.wakes);
        block(false);
        assert(!d.serviceDataTX(1820));
        assert(!d._dataTXStalled && d.queue.wakes == 1 && d._perf.txWakeups == 1);
        assert(!d.serviceDataTX(1830) && d.queue.wakes == 1);
        d.releaseWMIRuntime();
    }
    // No DMA completion is needed when the first frame stalled during a pause.
    {
        WatchdogDriver d;
        auto &s = d._connection;
        d.queueEnabled = true;
        s.txPauseMask = 2;
        assert(!d.serviceDataTX(1800) && !s.dataPauseArmed); // idle
        d._dataTXStalled = true;
        assert(!d.serviceDataTX(1810) && s.dataPauseArmed);
        assert(!d.serviceDataTX(31809));
        assert(!strcmp(d.serviceDataTX(31810), "data-tx-pause-timeout"));
        assert(!s.dataPending && !d.queue.wakes && s.dataTimeouts == 1);
        d.releaseWMIRuntime();
    }
    // Two independent blockers: releasing one must not consume the wakeup.
    {
        WatchdogDriver d;
        auto &s = d._connection;
        d.queueEnabled = true;
        d._dataTXStalled = true;
        s.eapolPause = true;
        s.txPauseMask = 2;
        assert(!d.serviceDataTX(1800));
        s.txPauseMask = 0;
        s.txWakePending = true;
        assert(!d.serviceDataTX(1810));
        assert(s.txWakePending && !d.queue.wakes);
        s.eapolPause = false;
        assert(!d.serviceDataTX(1820));
        assert(!s.txWakePending && d.queue.wakes == 1 && !d._dataTXStalled);
        d.releaseWMIRuntime();
    }
    // Teardown cannot pretend that a retained firmware payload has completed.
    {
        WatchdogDriver d;
        d.submit(1800);
        assert(!d.serviceDataTX(1810));
        assert(Ath10k::requestDisconnect(d._connection, 2000));
        assert(d.serviceDataTX(6800) && d._connection.dataTX[0].owned && d._connection.dataPending == 1);
        d.releaseWMIRuntime();
    }
    std::puts("TX watchdog passed: late HTT ownership, progressing traffic, CE stalls, full-queue stalls, bounded pauses, ID retention, wakeup and teardown.");
}
