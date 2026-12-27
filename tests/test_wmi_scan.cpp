#define ATH10K_WMI_SCAN_TEST
#include "test_wmi_channels.cpp"
static std::vector<UInt8> scanPacket(UInt32 type, UInt32 reason = 0, bool credit = false)
{
    std::vector<UInt8> p(40);
    p[0] = 2;
    p[2] = 32;
    Ath10k::htcWriteLE32(p.data() + 8, 0x3001);
    p[12] = 24;
    p[14] = 36;
    Ath10k::htcWriteLE32(p.data() + 16, type);
    Ath10k::htcWriteLE32(p.data() + 20, reason);
    Ath10k::htcWriteLE32(p.data() + 24, 2412);
    Ath10k::htcWriteLE32(p.data() + 28, 0xa001);
    Ath10k::htcWriteLE32(p.data() + 32, 0xa036);
    if (credit)
        addPkgCredit(p);
    return p;
}
static std::vector<UInt8> mgmtPacket()
{
    std::vector<UInt8> p(84);
    p[0] = 2;
    p[2] = 76;
    Ath10k::htcWriteLE32(p.data() + 8, 0x7001);
    p[12] = 40;
    p[14] = 44;
    Ath10k::htcWriteLE32(p.data() + 32, 24);
    p[56] = 24;
    p[58] = 17;
    p[60] = 0x80;
    return p;
}
class ScanDriver : public ChannelsDriver {
public:
    unsigned scans = 0;
    bool scanCredit = true;
    explicit ScanDriver(bool fast = false)
        : ChannelsDriver()
    {
        _wmiScan = {};
        _wmiScan.generation = fast ? 0 : 1;
        auto prior = _regs.tx3Consume;
        _regs.tx3Consume = [this, prior]() {
            auto *p = static_cast<UInt8 *>(_wmiTxBuffer.virtualAddress());
            if (Ath10k::wmiReadLE32(p + 8) != 0x3001) {
                prior();
                return;
            }
            ++scans;
            assert(_wmiScanChannels.completed && _wmiScan.txOwned && _wmi.credits.outstanding == 1);
            const bool fastMode = _wmiScan.generation == 0;
            const UInt32 channels = fastMode ? 22u : 38u, frameBytes = 140 + 4 * channels;
            assert(p[0] == 2 && p[1] == 1 && p[5] == 9 && Ath10k::htcReadLE16(p + 2) == frameBytes - 8);
            assert(Ath10k::htcReadLE16(p + 12) == 100 && Ath10k::htcReadLE16(p + 14) == 77);
            const UInt32 fixed[25] = { 0xa036, 0xa001, 0, 1, 0x1ff, 50, fastMode ? 200u : 500u, 50, 500, 0, 0, 0, 30000, 5, 0x31, 0, channels, 1, 0, 0, 0, 0, 0, 0, 0 };
            for (unsigned i = 0; i < 25; ++i)
                assert(Ath10k::wmiReadLE32(p + 16 + 4 * i) == fixed[i]);
            assert(Ath10k::htcReadLE16(p + 116) == 4 * channels && p[118] == 16);
            unsigned slot = 0;
            for (UInt32 f : expectedScanFrequencies) {
                if (fastMode && f >= 5260 && f <= 5720)
                    continue;
                assert(Ath10k::wmiReadLE32(p + 120 + 4 * slot++) == f);
            }
            assert(slot == channels);
            const UInt8 tail[20] = { 0, 0, 19, 0, 8, 0, 19, 0, 255, 255, 255, 255, 255, 255, 0, 0, 0, 0, 17, 0 };
            assert(!memcmp(p + 120 + 4 * channels, tail, 20));
            auto *ring = static_cast<Ath10k::CEDescriptor32 *>(_ceSrcRings[3].virtualAddress());
            assert(ring[_wmiScan.txSlot].nbytes == frameBytes && ring[_wmiScan.txSlot].flags == 8);
            if (scanCredit)
                deliver(1, { 0, 2, 8, 0, 8, 0, 0, 0, 1, 4, 0, 0, 2, 1, 0, 0 });
        };
    }
    void launch()
    {
        tick(1000);
        tick(1010);
        tick(1020);
        assert(!_wmiScan.attempted);
        tick(1030);
        assert(_wmiScan.submitted);
    }
};
[[maybe_unused]] static void reusableScanTests()
{
    ScanDriver d;
    d.launch();
    d.deliver(2, scanPacket(1));
    d.tick(1040);
    d.deliver(2, scanPacket(2));
    d.tick(1050);
    assert(d._wmiScan.completed);
    d._wmiScan = {};
    d._wmiScan.generation = 1;
    d._wmiScan.id = 0xa037;
    d._connection.stage = Ath10k::LinkStage::Connected;
    d._connection.portAuthorized = true;
    unsigned starts = 0, stops = 0;
    d._regs.tx3Consume = [&]() {
        const auto *f = static_cast<const UInt8 *>(d._wmiTxBuffer.virtualAddress());
        const UInt32 cmd = Ath10k::wmiReadLE32(f + 8);
        if (cmd == 0x3001) {
            ++starts;
            assert(Ath10k::wmiReadLE32(f + 16) == 0xa037);
            // Connected passive scan uses 150 ms for both dwell fields (>100 ms beacon interval).
            assert(Ath10k::wmiReadLE32(f + 40) == 150 && Ath10k::wmiReadLE32(f + 44) == 150);
        } else {
            ++stops;
            assert(cmd == 0x3002 && f[14] == 78 && Ath10k::htcReadLE16(f + 2) == 24);
            assert(Ath10k::wmiReadLE32(f + 16) == 0xa001 && Ath10k::wmiReadLE32(f + 20) == 0xa037);
            assert(!Ath10k::wmiReadLE32(f + 24) && !Ath10k::wmiReadLE32(f + 28));
        }
        d.deliver(1, { 0, 2, 8, 0, 8, 0, 0, 0, 1, 4, 0, 0, 2, 1, 0, 0 });
    };
    // A delayed previous COMPLETED arriving before the new START submission
    // must not kill runtime or complete the next generation.
    d.deliver(2, scanPacket(2));
    d.tick(1060);
    assert(d._wmiLive.active && d._wmiScan.submitted && !d._wmiScan.terminal && !d._wmiScan.eventCount);
    auto start = scanPacket(1);
    Ath10k::htcWriteLE32(start.data() + 32, 0xa037);
    d.deliver(2, start);
    d.tick(1070);
    assert(d._wmiScan.started && !d._wmiScan.txOwned && starts == 1);
    // Sweep lifecycle: the live cache keeps the previous list while scanning
    // (heard beacons merge in), the pending list accumulates the sweep, a
    // completed scan swaps pending into the live cache, a cancelled one
    // discards pending but keeps the live cache. The cache is large: keep it
    // off the stack, like the mock's own storage.
    auto savedBSS = std::make_unique<Ath10k::WMIBSSCache>();
    const UInt8 savedMAC[6] = { 0x10, 0x11, 0x12, 0x13, 0x14, 0x15 };
    savedBSS->count = 1;
    for (unsigned i = 0; i < 6; ++i)
        savedBSS->entries[0].bssid[i] = savedMAC[i];
    savedBSS->entries[0].ssidLength = 5;
    memcpy(savedBSS->entries[0].ssid, "saved", 5);
    d._wmiBSS = *savedBSS; // previous scan's list
    Ath10k::resetInPlace(d._wmiScanPending); // sweep just started
    d._wmiScan.cancelRequested = true;
    d.tick(1080);
    assert(d._wmiScan.stopSubmitted && d._wmiScan.txOwned && stops == 1);
    auto canceled = scanPacket(2, 1);
    Ath10k::htcWriteLE32(canceled.data() + 32, 0xa037);
    d.deliver(2, canceled);
    d.tick(1090);
    assert(d._wmiScan.completed && d._wmiScan.stopConsumed && !d._wmiScan.txOwned && !d._wmiScan.failed && d._wmiLive.active);
    // A finished cancellation must clear the flag: the Connect gate rejects on
    // a lingering cancelRequested, which would block every connect that follows
    // a disconnect that cancelled an in-flight scan.
    assert(!d._wmiScan.cancelRequested && !strcmp(d._wmiScan.status, "scan-cancelled"));
    // The cancelled sweep discards the pending list but keeps the live cache,
    // so the next Connect still finds the configured BSS.
    assert(!d._wmiScanPending.count);
    assert(d._wmiBSS.count == 1 && Ath10k::sameMAC(d._wmiBSS.entries[0].bssid, savedMAC) && d._wmiBSS.entries[0].ssidLength == 5 && !memcmp(d._wmiBSS.entries[0].ssid, "saved", 5));
    // A completed sweep swaps the pending list into the live cache.
    d._wmiScanPending.count = 1;
    for (unsigned i = 0; i < 6; ++i)
        d._wmiScanPending.entries[0].bssid[i] = savedMAC[i];
    d._wmiScanPending.entries[0].ssidLength = 3;
    memcpy(d._wmiScanPending.entries[0].ssid, "new", 3);
    d._wmiScan = {};
    d._wmiScan.generation = 2;
    d._wmiScan.attempted = true;
    d._wmiScan.submitted = true;
    d._wmiScan.started = true;
    d._wmiScan.terminal = true;
    d._wmiScan.txConsumed = true;
    d._wmiScan.creditReturned = true;
    assert(!d._wmiScan.txOwned && !d._wmiScan.stopSubmitted);
    assert(!d.serviceWMIScan(1100));
    assert(d._wmiBSS.count == 1 && d._wmiBSS.entries[0].ssidLength == 3 && !memcmp(d._wmiBSS.entries[0].ssid, "new", 3) && !d._wmiScanPending.count);
    d.releaseWMIRuntime();
}

#ifndef ATH10K_WMI_BSS_TEST
static void cancelRingValidation()
{
    // Exercise the extracted production STOP_SCAN code, not a parallel model.
    for (unsigned mode = 0; mode < 10; ++mode) {
        ScanDriver d;
        d.launch();
        d.deliver(2, scanPacket(1));
        d.tick(1040);
        assert(d._wmiScan.txConsumed && d._wmiScan.creditReturned && !d._wmiScan.txOwned);
        d._wmiScan.cancelRequested = true;
        auto &ring = d._ceSrcRings[3];
        auto &tx = d._wmiTxBuffer;
        switch (mode) {
        case 0:
            d._regs.tx3Written = d._regs.tx3Read = 32;
            break;
        case 1:
            d._regs.tx3Written = d._regs.tx3Read = 0xffffffffu;
            break;
        case 2:
            d._regs.tx3Read = 32;
            break;
        case 3:
            ring.isAllocated = false;
            break;
        case 4:
            tx.isAllocated = false;
            break;
        case 5:
            ring.size = 255;
            break;
        case 6:
            tx.size = 31;
            break;
        case 7:
            d.structureOK = false;
            break;
        case 8:
            d._regs.snapshotOK = false;
            break;
        case 9:
            ring.syncInOK = false;
            break;
        }
        unsigned submissions = 0;
        d._regs.tx3Consume = [&]() { ++submissions; };
        const auto originalRing = ring.data, originalTx = tx.data;
        const auto written = d._regs.tx3Written;
        const auto sequence = d._connection.wmiSequence;
        const auto credits = d._wmi.credits.outstanding;
        const char *error = d.serviceWMIScan(1050);
        assert(error && !strcmp(error, mode == 9 ? "scan-stop-ce3-sync" : "scan-stop-ce3-state"));
        assert(!d._wmiScan.stopSubmitted && !d._wmiScan.txOwned);
        assert(ring.data == originalRing && tx.data == originalTx && d._regs.tx3Written == written);
        assert(!submissions && d._connection.wmiSequence == sequence && d._wmi.credits.outstanding == credits);
        ring.isAllocated = true;
        tx.isAllocated = true;
        ring.size = 256;
        tx.size = 4096;
        ring.syncInOK = true;
        d.structureOK = true;
        d._regs.snapshotOK = true;
        d.releaseWMIRuntime();
    }
    // A valid busy ring remains a bounded wait, and slot 31 wraps to 0 safely.
    ScanDriver d;
    d.launch();
    d.deliver(2, scanPacket(1));
    d.tick(1040);
    d._wmiScan.cancelRequested = true;
    d._regs.tx3Written = 31;
    d._regs.tx3Read = 30;
    assert(!d.serviceWMIScan(1050) && !d._wmiScan.stopSubmitted);
    d._regs.tx3Read = 31;
    unsigned submissions = 0;
    d._regs.tx3Consume = [&]() { ++submissions; };
    assert(!d.serviceWMIScan(1060) && d._wmiScan.stopSubmitted);
    assert(d._wmiScan.stopSlot == 31 && d._wmiScan.stopNext == 0 && d._regs.tx3Written == 0 && submissions == 1);
    d.releaseWMIRuntime();
}

static void stopOwnershipOrderTests()
{
    const auto credit = std::vector<UInt8> { 0, 2, 8, 0, 8, 0, 0, 0, 1, 4, 0, 0, 2, 1, 0, 0 };
    // CE3 may consume STOP_SCAN before HTC returns its credit.
    {
        ScanDriver d;
        d.launch();
        d.deliver(2, scanPacket(1));
        d.tick(1040);
        d._wmiScan.cancelRequested = true;
        d._regs.tx3Consume = []() { }; // consume CE3, deliberately delay credit
        d.tick(1050);
        assert(d._wmiScan.stopSubmitted && d._wmiScan.stopConsumed);
        assert(!d._wmiScan.stopCreditReturned && d._wmiScan.txOwned);
        assert(d._wmiScan.creditReturned); // START_SCAN credit is immutable.
        d.deliver(2, scanPacket(2, 1));
        d.tick(1060);
        assert(d._wmiScan.terminal && !d._wmiScan.completed && d._wmiScan.txOwned);
        d.deliver(1, credit);
        d.tick(1070);
        assert(d._wmiScan.stopCreditReturned && !d._wmiScan.txOwned);
        assert(d._wmiScan.completed && d._wmiLive.active && !d._wmiScan.failed);
        d.releaseWMIRuntime();
    }
    // HTC credit may return before CE3 consumes STOP_SCAN.
    {
        ScanDriver d;
        d.launch();
        d.deliver(2, scanPacket(1));
        d.tick(1040);
        d._wmiScan.cancelRequested = true;
        d._regs.tx3Timeout = true;
        d.tick(1050);
        assert(d._wmiScan.stopSubmitted && !d._wmiScan.stopConsumed && d._wmiScan.txOwned);
        d.deliver(1, credit);
        d.tick(1060);
        assert(d._wmiScan.stopCreditReturned && !d._wmiScan.stopConsumed && d._wmiScan.txOwned);
        assert(d._wmiScan.creditReturned); // STOP_SCAN credit is tracked separately.
        d.deliver(2, scanPacket(2, 1));
        d.tick(1070);
        assert(d._wmiScan.terminal && !d._wmiScan.completed);
        d._regs.tx3Timeout = false;
        d._regs.tx3Read = d._wmiScan.stopNext;
        d.tick(1080);
        assert(d._wmiScan.stopConsumed && d._wmiScan.stopCreditReturned && !d._wmiScan.txOwned);
        assert(d._wmiScan.completed && d._wmiLive.active);
        d.releaseWMIRuntime();
    }
    // After STOP is fully consumed and credited, CE3/credits may be reused
    // before the matching scan terminal event arrives. The old scan must not
    // revalidate the shared ring or treat a later WMI credit as its own.
    {
        ScanDriver d;
        d.launch();
        d.deliver(2, scanPacket(1));
        d.tick(1040);
        d._wmiScan.cancelRequested = true;
        d._regs.tx3Consume = [&]() { d.deliver(1, credit); };
        d.tick(1050);
        d.tick(1060);
        assert(d._wmiScan.stopConsumed && d._wmiScan.stopCreditReturned && !d._wmiScan.txOwned && !d._wmiScan.completed);
        assert(d._wmi.credits.reserve(32)); // A later WMI command now owns a credit.
        const UInt32 later = Ath10k::ceRingNext(d._wmiScan.stopNext, Ath10k::kCEHostConfig[3].srcEntries);
        d._regs.tx3Written = d._regs.tx3Read = later;
        d.tick(1070);
        assert(d._wmiLive.active && !d._wmiScan.completed && !d._wmiScan.txOwned);
        assert(d._wmiScan.stopCreditReturned);
        d.deliver(2, scanPacket(2, 1));
        d.tick(1080);
        assert(d._wmiScan.completed && d._wmiLive.active && !d._wmiScan.txOwned);
        d.deliver(1, credit);
        d.tick(1090);
        assert(d._wmi.credits.outstanding == 0);
        d.releaseWMIRuntime();
    }
}

static void releasedStopOwnershipTests()
{
    const auto credit = std::vector<UInt8> { 0, 2, 8, 0, 8, 0, 0, 0, 1, 4, 0, 0, 2, 1, 0, 0 };
    ScanDriver d;
    d.launch();
    d.deliver(2, scanPacket(1));
    d.tick(1040);
    d._wmiScan.cancelRequested = true;
    d._regs.tx3Consume = [&]() { d.deliver(1, credit); };
    d.tick(1050);
    d.tick(1060);
    assert(d._wmiScan.stopConsumed && d._wmiScan.stopCreditReturned && !d._wmiScan.txOwned);
    assert(!d._wmiScan.completed);
    // Another serial WMI operation can use CE3 after STOP transport completes.
    d._regs.tx3Read = d._regs.tx3Written = Ath10k::ceRingNext(d._wmiScan.stopNext, 32);
    assert(d._wmi.credits.reserve(32));
    assert(!d.serviceWMIScan(1070));
    assert(d._wmiScan.stopCreditReturned && !d._wmiScan.txOwned);
    d.deliver(2, scanPacket(2, 1));
    d.tick(1080);
    assert(d._wmiScan.completed && d._wmiLive.active && !d._wmiScan.txOwned);
    d.releaseWMIRuntime();
}
static void noLegalChannelsTest()
{
    ScanDriver d;
    d.tick(1000);
    d.tick(1010);
    d.tick(1020);
    d._regulatory.ceilingHalfDbm = 0;
    d.tick(1030);
    assert(d._wmiScan.completed && d._wmiScan.failed && !d._wmiScan.submitted);
    assert(!d._wmiScan.txOwned && d._wmi.credits.outstanding == 0 && d.scans == 0);
    assert(d._wmiLive.active && d.resets == 0);
    assert(!strcmp(d._wmiScan.status, "scan-no-legal-channels"));
    assert(!strcmp(Ath10k::wmiScanCoverageStatus(d._wmiScan), "no-legal-channels"));
    d.releaseWMIRuntime();
}
static void cancellationTimeoutTests()
{
    const auto credit = std::vector<UInt8> { 0, 2, 8, 0, 8, 0, 0, 0, 1, 4, 0, 0, 2, 1, 0, 0 };
    // Busy CE3 ring and an outstanding connection WMI command must not bypass
    // the cancellation deadline with an unbounded early return.
    {
        ScanDriver d;
        d.launch();
        d.deliver(2, scanPacket(1));
        d.tick(1040);
        d._wmiScan.cancelRequested = true;
        d._regs.tx3Written = d._wmiScan.txNext;
        d._regs.tx3Read = d._wmiScan.txSlot;
        d.tick(1050);
        assert(d._wmiLive.active && !d._wmiScan.stopSubmitted);
        d.tick(6049);
        assert(d._wmiLive.active && d.resets == 0);
        d.tick(6050);
        assert(!d._wmiLive.active && d.resets == 1);
        assert(!strcmp(d._wmiScan.status, "scan-stop-ring-busy-timeout"));
        d.releaseWMIRuntime();
    }
    {
        ScanDriver d;
        d.launch();
        d.deliver(2, scanPacket(1));
        d.tick(1040);
        d._wmiScan.cancelRequested = true;
        d._connection.wmiOwned = true;
        d.tick(1050);
        assert(d._wmiLive.active && !d._wmiScan.stopSubmitted);
        d.tick(6050);
        assert(!d._wmiLive.active && d.resets == 1);
        assert(!strcmp(d._wmiScan.status, "scan-stop-wmi-busy-timeout"));
        d.releaseWMIRuntime();
    }
    {
        // A ring becoming free exactly at the deadline is too late to submit
        // STOP and then wait for its independent CE/credit completion.
        ScanDriver d;
        d.launch();
        d.deliver(2, scanPacket(1));
        d.tick(1040);
        d._wmiScan.cancelRequested = true;
        d._regs.tx3Written = d._wmiScan.txNext;
        d._regs.tx3Read = d._wmiScan.txSlot;
        d.tick(1050);
        d.tick(6049);
        assert(d._wmiLive.active && !d._wmiScan.stopSubmitted);
        d._regs.tx3Read = d._regs.tx3Written;
        d.tick(6050);
        assert(!d._wmiLive.active && d.resets == 1 && !d._wmiScan.stopSubmitted);
        assert(!strcmp(d._wmiScan.status, "scan-stop-submit-timeout"));
        d.releaseWMIRuntime();
    }
    // Once STOP is posted, an unconsumed CE descriptor or missing credit is
    // fatal only after the bounded cancellation window expires.
    {
        ScanDriver d;
        d.launch();
        d.deliver(2, scanPacket(1));
        d.tick(1040);
        d._wmiScan.cancelRequested = true;
        d._regs.tx3Timeout = true;
        d.tick(1050);
        assert(d._wmiScan.stopSubmitted && !d._wmiScan.stopConsumed);
        d.tick(6049);
        assert(d._wmiLive.active && d.resets == 0);
        d.tick(6050);
        assert(!d._wmiLive.active && d.resets == 1);
        assert(!strcmp(d._wmiScan.status, "scan-stop-tx-timeout"));
        d.releaseWMIRuntime();
    }
    {
        ScanDriver d;
        d.launch();
        d.deliver(2, scanPacket(1));
        d.tick(1040);
        d._wmiScan.cancelRequested = true;
        d._regs.tx3Consume = []() { };
        d.tick(1050);
        assert(d._wmiScan.stopConsumed && !d._wmiScan.stopCreditReturned);
        d.tick(6050);
        assert(!d._wmiLive.active && d.resets == 1);
        assert(!strcmp(d._wmiScan.status, "scan-stop-credit-timeout"));
        d.releaseWMIRuntime();
    }
    {
        ScanDriver d;
        d.launch();
        d.deliver(2, scanPacket(1));
        d.tick(1040);
        d._wmiScan.cancelRequested = true;
        d._regs.tx3Consume = []() { };
        d.tick(1050);
        assert(d._wmiScan.stopConsumed);
        d._regs.tx3Read = d._wmiScan.stopSlot; // A consumed CE index must not regress.
        // The mismatch is retried for the bounded runtime-state retry window
        // before the runtime is reset.
        d.tick(1060);
        assert(d._wmiLive.active && d.resets == 0);
        d.tick(2059);
        assert(d._wmiLive.active && d.resets == 0);
        d.tick(2060);
        assert(!d._wmiLive.active && d.resets == 1);
        assert(!strcmp(d._wmiScan.status, "scan-stop-index"));
        d.releaseWMIRuntime();
    }
    {
        ScanDriver d;
        d.launch();
        d.deliver(2, scanPacket(1));
        d.tick(1040);
        d._wmiScan.cancelRequested = true;
        d._regs.tx3Consume = [&]() { d.deliver(1, credit); };
        d.tick(1050);
        d.tick(1060); // The worker drains the credit on the next poll.
        assert(d._wmiScan.stopConsumed && d._wmiScan.stopCreditReturned && !d._wmiScan.txOwned);
        d.tick(6049);
        assert(d._wmiLive.active && d.resets == 0);
        d.tick(6050);
        assert(!d._wmiLive.active && d.resets == 1);
        assert(!strcmp(d._wmiScan.status, "scan-stop-event-timeout"));
        d.releaseWMIRuntime();
    }
}

static void recoverableScanFailureTests()
{
    for (unsigned type : { 2u, 16u, 32u, 64u }) {
        ScanDriver d;
        d.launch();
        d.deliver(2, scanPacket(type, 4));
        d.tick(1040);
        assert(d._wmiScan.failed && d._wmiScan.terminal && d._wmiScan.completed);
        assert(!d._wmiScan.txOwned && d._wmi.credits.outstanding == 0);
        assert(d._wmiLive.active && d.resets == 0);
        assert(!strcmp(d._wmiScan.status, "scan-firmware-failed"));
        // A failed scan remains visible to the app but does not tear down WMI.
        d.releaseWMIRuntime();
    }
}

static void quickRegulatoryWorkerTests()
{
    // Exercise the production worker and capture the exact START_SCAN frame.
    for (bool active : { false, true }) {
        ScanDriver d;
        d.launch();
        d.deliver(2, scanPacket(1));
        d.tick(1040);
        d.deliver(2, scanPacket(2));
        d.tick(1050);
        assert(d._wmiScan.completed);
        d._wmiScan = {};
        auto &scan = d._wmiScan;
        scan.generation = 1;
        scan.id = 0xa037;
        scan.connectedQuick = true;
        scan.connectedBand = active ? 2u : 0u;
        scan.scanCountryValid = true;
        scan.scanCountry[0] = 'U';
        scan.scanCountry[1] = 'S';
        d._connection.stage = Ath10k::LinkStage::Connected;
        d._connection.portAuthorized = true;
        unsigned starts = 0;
        d._regs.tx3Consume = [&]() {
            const auto *f = static_cast<const UInt8 *>(d._wmiTxBuffer.virtualAddress());
            assert(Ath10k::wmiReadLE32(f + 8) == 0x3001);
            ++starts;
            assert(scan.activeProbe == active);
            assert(Ath10k::wmiReadLE32(f + 72) == (active ? 0x30u : 0x31u));
            assert(Ath10k::wmiReadLE32(f + 96) == (active ? 3u : 0u));
            const UInt32 n = Ath10k::wmiReadLE32(f + 80);
            assert(n == (active ? 11u : 20u));
            for (UInt32 i = 0; i < n; ++i) {
                const UInt32 freq = Ath10k::wmiReadLE32(f + 120 + i * 4);
                assert(freq <= 2462 || (!active && freq >= 5180));
            }
            d.deliver(1, { 0, 2, 8, 0, 8, 0, 0, 0, 1, 4, 0, 0, 2, 1, 0, 0 });
        };
        assert(!d.serviceWMIScan(1060) && scan.submitted && starts == 1);
        d.releaseWMIRuntime();
    }
    // Boot scanning may precede OS interface enable, but never user Wi-Fi off.
    ScanDriver d;
    d.tick(1000);
    d.tick(1010);
    d.tick(1020);
    d._wifiEnabled = false;
    d.tick(1030);
    assert(d._wmiScan.completed && d._wmiScan.cancelRequested && !d._wmiScan.submitted);
    assert(!strcmp(d._wmiScan.status, "scan-cancelled-before-submit"));
    assert(!d._wmiScan.txOwned && d.scans == 0 && d._wmi.credits.outstanding == 0 && d._wmiLive.active);
    d.releaseWMIRuntime();
}
static void cancelBeforeSubmitTests()
{
    ScanDriver d;
    d.tick(1000);
    d.tick(1010);
    d.tick(1020);
    assert(!d._wmiScan.attempted);
    d._wmiScan.cancelRequested = true;
    d.tick(1030);
    assert(d._wmiScan.attempted && d._wmiScan.completed && !d._wmiScan.submitted);
    assert(!d._wmiScan.txOwned && d._wmi.credits.outstanding == 0 && d.scans == 0);
    assert(d._wmiLive.active && d.resets == 0);
    assert(!strcmp(Ath10k::wmiScanCoverageStatus(d._wmiScan), "cancelled"));
    d.releaseWMIRuntime();
}
static void scanCoverageAccountingTests()
{
    using namespace Ath10k;
    RegulatoryPolicy policy;
    policy.country = regulatoryCountry("US");
    assert(!configureRegulatory(policy, 0x64, 2412, 2472, 5180, 5825));
    for (bool fast : { false, true })
        for (UInt32 band : { 0u, 2u, 5u })
            for (bool active : { false, true }) {
                const UInt64 mask = regulatoryScanMaskForModeBand(&policy, fast, band, active);
                assert(wmiScanMaskCount(mask) == regulatoryScanCountForModeBand(&policy, fast, band, active));
                for (UInt32 i = 0; i < kWMIScanChannelCount; ++i) {
                    const bool included = (mask & (1ULL << i)) != 0;
                    assert(included == regulatoryScanChannelForModeBand(&policy, wmiScanChannel(i), fast, band, active));
                }
            }
    const UInt64 full = regulatoryScanMaskForModeBand(&policy, false, 0, false);
    const UInt64 quick = regulatoryScanMaskForModeBand(&policy, true, 0, false);
    const UInt64 quick2 = regulatoryScanMaskForModeBand(&policy, true, 2, false);
    const UInt64 quick5 = regulatoryScanMaskForModeBand(&policy, true, 5, false);
    assert(full && quick && quick2 && quick5);
    assert((quick2 & quick5) == 0 && (quick2 | quick5) == quick);
    assert((quick & ~full) == 0);
    assert(wmiScanMaskCount(full) == regulatoryScanCount(&policy));
    assert(wmiScanCoveragePercent(0, ~0ULL) == 0 && !wmiScanCoverageComplete(0, ~0ULL));
    const UInt64 firstTwo = (1ULL << 0) | (1ULL << 1);
    assert(wmiScanVisitedPlannedCount(firstTwo, (1ULL << 0) | (1ULL << 7)) == 1);
    assert(wmiScanCoveragePercent(firstTwo, 1ULL) == 50);
    assert(!wmiScanCoverageComplete(firstTwo, 1ULL));
    assert(wmiScanCoverageComplete(firstTwo, firstTwo | (1ULL << 20)));
    assert(wmiScanCoveragePercent(firstTwo, firstTwo | (1ULL << 20)) == 100);

    WMIScanState state {};
    assert(!strcmp(wmiScanCoverageStatus(state), "not-started"));
    state.attempted = true;
    state.plannedMask = firstTwo;
    assert(!strcmp(wmiScanCoverageStatus(state), "pending"));
    state.submitted = true;
    assert(!strcmp(wmiScanCoverageStatus(state), "in-progress"));
    state.visitedMask = 1ULL;
    state.completed = true;
    assert(!strcmp(wmiScanCoverageStatus(state), "partial"));
    state.visitedMask = firstTwo;
    assert(!strcmp(wmiScanCoverageStatus(state), "complete"));
    state.failed = true;
    assert(!strcmp(wmiScanCoverageStatus(state), "failed"));
    state.failed = false;
    state.cancelRequested = true;
    assert(!strcmp(wmiScanCoverageStatus(state), "cancelled"));
    state = {};
    state.attempted = true;
    state.completed = true;
    state.failed = true;
    assert(!strcmp(wmiScanCoverageStatus(state), "no-legal-channels"));
    state = {};
    state.attempted = true;
    state.completed = true;
    state.cancelRequested = true;
    assert(!strcmp(wmiScanCoverageStatus(state), "cancelled"));
}
int main()
{
    scanCoverageAccountingTests();
    cancelRingValidation();
    stopOwnershipOrderTests();
    releasedStopOwnershipTests();
    noLegalChannelsTest();
    cancellationTimeoutTests();
    recoverableScanFailureTests();
    cancelBeforeSubmitTests();
    quickRegulatoryWorkerTests();
    reusableScanTests();
    {
        // The first boot scan is fast: 22 connectable (non-DFS) channels at 200 ms.
        ScanDriver fast(true);
        fast.launch();
        fast.deliver(2, scanPacket(1));
        fast.tick(1040);
        fast.deliver(2, scanPacket(2));
        fast.tick(1050);
        assert(fast._wmiScan.completed && fast.scans == 1 && fast._wmiLive.active);
        assert(Ath10k::wmiScanMaskCount(fast._wmiScan.plannedMask) == 22);
        assert(Ath10k::wmiScanCoveragePercent(fast._wmiScan.plannedMask, fast._wmiScan.visitedMask) == 0);
        assert(!strcmp(Ath10k::wmiScanCoverageStatus(fast._wmiScan), "partial"));
        fast.releaseWMIRuntime();
    }
    ScanDriver d;
    d.launch();
    d.deliver(2, scanPacket(1));
    d.tick(1040);
    assert(d._wmiScan.started && d._wmiScan.creditReturned && !d._wmiScan.completed);
    d.deliver(2, scanPacket(8));
    d.tick(1050);
    assert(Ath10k::wmiScanVisitedPlannedCount(d._wmiScan.plannedMask, d._wmiScan.visitedMask) == 1);
    d.deliver(2, mgmtPacket());
    d.tick(1060);
    assert(d._wmiScan.mgmtCount == 1 && d._wmiScan.mgmtBytes == 24);
    d.deliver(2, scanPacket(256));
    d.tick(1070);
    d.deliver(2, scanPacket(2));
    d.tick(1080);
    assert(d._wmiScan.completed && d._wmiLive.active && d._wmiScan.eventCount == 4);
    assert(Ath10k::wmiScanMaskCount(d._wmiScan.plannedMask) == 38);
    assert(Ath10k::wmiScanCoveragePercent(d._wmiScan.plannedMask, d._wmiScan.visitedMask) == 2);
    assert(!strcmp(Ath10k::wmiScanCoverageStatus(d._wmiScan), "partial"));
    for (unsigned i = 0; i < 380; ++i)
        d.tick(1090 + i * 10);
    assert(d.scans == 1 && d._wmi.credits.available == 2);
    d.releaseWMIRuntime();
    assert(!d._wmiScan.txOwned);
    ScanDriver late;
    late.scanCredit = false;
    late.launch();
    late.deliver(2, scanPacket(1));
    late.tick(1040);
    late.deliver(2, scanPacket(2));
    late.tick(1050);
    assert(late._wmiScan.terminal && !late._wmiScan.completed);
    late.deliver(1, { 0, 2, 8, 0, 8, 0, 0, 0, 1, 4, 0, 0, 2, 1, 0, 0 });
    late.tick(1060);
    assert(late._wmiScan.completed);
    late.releaseWMIRuntime();
    for (unsigned mode = 0; mode < 4; ++mode) {
        ScanDriver t;
        t.scanCredit = mode != 1;
        t.tick(1000);
        t.tick(1010);
        t.tick(1020);
        t._regs.tx3Timeout = mode == 0;
        t.tick(1030);
        if (mode == 3) {
            t.deliver(2, scanPacket(1));
            t.tick(1040);
        }
        t.tick(36029);
        assert(t._wmiLive.active);
        t.tick(36030);
        const char *errors[] = { "scan-tx-timeout", "scan-credit-timeout", "scan-start-timeout", "scan-completion-timeout" };
        assert(!t._wmiLive.active && !strcmp(t._wmiScan.status, errors[mode]) && t.resets == 1);
        t.releaseWMIRuntime();
    }
    ScanDriver failed;
    failed.tick(1000);
    failed.tick(1010);
    failed.tick(1020);
    failed._regs.tx3Fail = true;
    failed.resetOK = false;
    failed.tick(1030);
    assert(failed._wmiScan.txOwned && !failed._wmiScan.submitted && failed._dmaQuarantine);
    assert(failed.serviceWMIScan(2000) && failed.scans == 0);
    failed.releaseWMIRuntime();
    ScanDriver stop;
    stop.launch();
    stop.setPowerState(0, &stop);
    assert(!stop._wmiScan.txOwned && !stop._wmiScan.completed && stop.resets == 1);
    stop.releaseWMIRuntime();
    ScanDriver wrap;
    wrap._wmiScan.completed = true;
    wrap.tick(1000);
    wrap.tick(1010);
    wrap.tick(1020);
    wrap.tick(1030);
    wrap._wmiScan = {};
    wrap._regs.tx3Written = wrap._regs.tx3Read = wrap._wmiScanChannels.txNext = 31;
    assert(!wrap.serviceWMIScan(1040) && wrap._wmiScan.txNext == 0);
    wrap.releaseWMIRuntime();
    // Parser rejects malformed/cross-request events without committing credits or state.
    auto valid = scanPacket(1, 0, true);
    for (unsigned n = 0; n < valid.size(); ++n) {
        Ath10k::HTCCreditState c;
        c.initialize(2, 1792, 2);
        c.reserve(200);
        Ath10k::WMIInitState o;
        Ath10k::WMIScanState s;
        s.submitted = true;
        assert(Ath10k::parseWMIInitResponse(valid.data(), n, 2, c, o, nullptr, &s));
        assert(!s.started && c.outstanding == 1);
    }
    for (unsigned off : { 14u, 28u, 32u, 36u, 16u }) {
        auto p = valid;
        p[off] = 0xff;
        Ath10k::HTCCreditState c;
        c.initialize(2, 1792, 2);
        c.reserve(200);
        Ath10k::WMIInitState o;
        Ath10k::WMIScanState s;
        s.submitted = true;
        assert(Ath10k::parseWMIInitResponse(p.data(), p.size(), 2, c, o, nullptr, &s));
        assert(!s.started && c.outstanding == 1);
    }
    Ath10k::HTCCreditState c;
    c.initialize(2, 1792, 2);
    c.reserve(200);
    Ath10k::WMIInitState o;
    Ath10k::WMIScanState s;
    s.submitted = true;
    auto badCredit = valid;
    badCredit[45] = 3;
    assert(Ath10k::parseWMIInitResponse(badCredit.data(), badCredit.size(), 2, c, o, nullptr, &s));
    assert(!s.started && c.outstanding == 1);
    assert(!Ath10k::parseWMIInitResponse(valid.data(), valid.size(), 2, c, o, nullptr, &s));
    assert(s.started && c.available == 2);
    auto dup = scanPacket(1);
    assert(Ath10k::parseWMIInitResponse(dup.data(), dup.size(), 2, c, o, nullptr, &s));
    auto mgmt = mgmtPacket();
    mgmt[32] = 25;
    assert(Ath10k::parseWMIInitResponse(mgmt.data(), mgmt.size(), 2, c, o, nullptr, &s));
    assert(!s.mgmtCount);
    // Exact complete frame from hardware log 2026-09-21 00:18:15.887.
    // Extended fixed TLV, STARTED, reason=7, same request/scan/VDEV IDs.
    const std::vector<UInt8> captured = {
        0x02, 0x00, 0x24, 0x00, 0x00, 0x0e, 0x00, 0x00, 0x01, 0x30, 0x00, 0x00,
        0x1c, 0x00, 0x24, 0x00, 0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x01, 0xa0, 0x00, 0x00, 0x36, 0xa0, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    ScanDriver hardware;
    hardware.launch();
    hardware.deliver(2, captured);
    hardware.tick(1040);
    assert(hardware._wmiScan.started && hardware._wmiScan.reason == 7 && !hardware._wmiScan.failed);
    assert(hardware._wmiLive.active && !hardware._wmiScan.completed);
    auto extendedEnd = captured;
    extendedEnd[16] = 2;
    extendedEnd[20] = 0;
    extendedEnd[40] = 0xab;
    hardware.deliver(2, extendedEnd);
    hardware.tick(1200);
    assert(hardware._wmiScan.completed && hardware._wmiScan.reason == 0 && hardware._wmiScan.eventCount == 2);
    hardware.releaseWMIRuntime();
    for (UInt32 reason : { 5u, 6u, 7u, 255u, 0xffffffffu }) {
        ScanDriver rejected;
        rejected.launch();
        rejected.deliver(2, captured);
        rejected.tick(1040);
        auto end = extendedEnd;
        Ath10k::htcWriteLE32(end.data() + 20, reason);
        rejected.deliver(2, end);
        rejected.tick(1050);
        assert(rejected._wmiScan.failed && rejected._wmiScan.terminal && rejected._wmiScan.completed);
        assert(rejected._wmiScan.reason == reason && rejected._wmiLive.active && rejected.resets == 0);
        assert(!strcmp(rejected._wmiScan.status, "scan-firmware-failed"));
        rejected.releaseWMIRuntime();
    }
    // Both known layouts accept opaque nonterminal reason values.
    for (bool extended : { false, true }) {
        auto start = extended ? captured : scanPacket(1, 7);
        Ath10k::HTCCreditState credits;
        credits.initialize(2, 1792, 2);
        Ath10k::WMIInitState events;
        Ath10k::WMIScanState state;
        state.submitted = true;
        assert(!Ath10k::parseWMIInitResponse(start.data(), start.size(), 2, credits, events, nullptr, &state));
        auto channel = scanPacket(8, 255);
        assert(!Ath10k::parseWMIInitResponse(channel.data(), channel.size(), 2, credits, events, nullptr, &state));
        assert(state.started && !state.failed && !state.terminal && state.reason == 255);
    }
    // Reject truncated extended frames and unknown fixed lengths, without state commits.
    for (unsigned n = 0; n < captured.size(); ++n) {
        Ath10k::HTCCreditState credits;
        credits.initialize(2, 1792, 2);
        Ath10k::WMIInitState events;
        Ath10k::WMIScanState state;
        state.submitted = true;
        assert(Ath10k::parseWMIInitResponse(captured.data(), n, 2, credits, events, nullptr, &state));
        assert(!state.started && !state.eventCount);
    }
    for (unsigned len : { 20u, 25u, 27u, 29u, 32u }) {
        auto bad = captured;
        bad.resize(16 + len);
        bad[12] = len;
        bad[2] = 8 + len;
        Ath10k::HTCCreditState credits;
        credits.initialize(2, 1792, 2);
        Ath10k::WMIInitState events;
        Ath10k::WMIScanState state;
        state.submitted = true;
        assert(Ath10k::parseWMIInitResponse(bad.data(), bad.size(), 2, credits, events, nullptr, &state));
        assert(!state.started && !state.eventCount);
    }
    auto extendedCredit = captured;
    addPkgCredit(extendedCredit);
    extendedCredit[49] = 3;
    Ath10k::HTCCreditState ec;
    ec.initialize(2, 1792, 2);
    ec.reserve(200);
    Ath10k::WMIInitState eo;
    Ath10k::WMIScanState es;
    es.submitted = true;
    assert(Ath10k::parseWMIInitResponse(extendedCredit.data(), extendedCredit.size(), 2, ec, eo, nullptr, &es));
    assert(!es.started && !es.eventCount && ec.outstanding == 1);
    extendedCredit[49] = 1;
    assert(!Ath10k::parseWMIInitResponse(extendedCredit.data(), extendedCredit.size(), 2, ec, eo, nullptr, &es));
    assert(es.started && ec.outstanding == 0);
    // Full 38-channel dwell exceeds the old 5-second host deadline.
    ScanDriver multi;
    multi.launch();
    multi.deliver(2, scanPacket(1, 7));
    multi.tick(1040);
    for (unsigned i = 0; i < 38; ++i) {
        auto event = scanPacket(8, 7);
        Ath10k::htcWriteLE32(event.data() + 24, expectedScanFrequencies[i]);
        multi.deliver(2, event);
        multi.tick(1050 + 500 * i);
        assert(multi._wmiLive.active && multi._wmiScan.visitedMask == ((1ULL << (i + 1)) - 1));
    }
    multi.deliver(2, scanPacket(2));
    multi.tick(20100);
    assert(multi._wmiScan.completed && multi._wmiScan.elapsedMs > 19000 && multi._wmiScan.visitedMask == ((1ULL << 38) - 1));
    multi.releaseWMIRuntime();
    for (unsigned freq : { 2407u, 2413u, 2484u, 5181u, 5746u, 5845u }) {
        Ath10k::HTCCreditState cr;
        cr.initialize(2, 1792, 2);
        Ath10k::WMIInitState ev;
        Ath10k::WMIScanState st;
        st.submitted = true;
        st.started = true;
        auto event = scanPacket(8);
        Ath10k::htcWriteLE32(event.data() + 24, freq);
        assert(Ath10k::parseWMIInitResponse(event.data(), event.size(), 2, cr, ev, nullptr, &st));
        assert(!st.visitedMask);
    }
    UInt8 frame[293];
    memset(frame, 0xaa, sizeof(frame));
    assert(Ath10k::buildWMIScan(frame, 292, 2) && frame[292] == 0xaa);
    assert(!Ath10k::buildWMIScan(frame, 291, 2));
    assert(!Ath10k::buildWMIScan(frame, 292, 0));
    assert(!Ath10k::buildWMIScan(frame, 292, 255));
    assert(!Ath10k::buildWMIScan(nullptr, 292, 2));
    // Connected quick scan: current band only, non-DFS fast channel plan.
    assert(Ath10k::buildWMIScan(frame, sizeof(frame), 2, Ath10k::kWMIScanId, true, nullptr, true, 2));
    assert(Ath10k::wmiReadLE32(frame + 80) == 13);
    assert(Ath10k::buildWMIScan(frame, sizeof(frame), 2, Ath10k::kWMIScanId, true, nullptr, true, 5));
    assert(Ath10k::wmiReadLE32(frame + 80) == 9);
    for (UInt32 i = 0; i < 9; ++i)
        assert(Ath10k::wmiReadLE32(frame + 120 + 4 * i) >= 5180);
    assert(Ath10k::buildWMIScan(frame, sizeof(frame), 2, Ath10k::kWMIScanId, false, nullptr, true) && Ath10k::wmiReadLE32(frame + 80) == 22);
    // Connected quick scan is active and non-DFS; DFS/full scans remain passive.
    assert(!Ath10k::buildWMIScan(frame, sizeof(frame), 2, Ath10k::kWMIScanId, true, nullptr, true, 0, true));
    Ath10k::RegulatoryPolicy world;
    assert(Ath10k::buildWMIScan(frame, sizeof(frame), 2, Ath10k::kWMIScanId, true, &world, true, 0, true));
    assert(Ath10k::wmiReadLE32(frame + 80) == 11); // world: 1–11 only, NO-IR elsewhere
    assert(Ath10k::wmiReadLE32(frame + 16 + 4 * 6) == 150); // active dwell
    assert(Ath10k::wmiReadLE32(frame + 16 + 4 * 14) == 0x30); // no PASSIVE flag
    assert(Ath10k::wmiReadLE32(frame + 96) == 3); // probe count
}

#endif
