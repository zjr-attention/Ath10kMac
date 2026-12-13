#define ATH10K_OTP_FLOW_TEST
#include "test_board_flow.cpp"
#include "release_method.inc"
int main()
{
    for (unsigned i = 0; i < 5; ++i)
        for (bool canDisable : { false, true }) {
            Ath10kPCIDevice d;
            for (auto &r : d._wmiRadio)
                r = {};
            d._wmiRadio[i].txOwned = true;
            d._pci->disableWorks = canDisable;
            assert(d.stopDMAForRelease() == canDisable);
            assert(d._dmaQuarantine && d._wmiRadio[i].txOwned);
            assert(bool(d._pci->command & 4) == !canDisable);
            assert(d._wmiTxBuffer.allocated() && d._ceSrcRings[3].allocated());
        }
    Ath10kPCIDevice idle;
    idle._cePipesProgrammed = false;
    idle._runtimeActive = false;
    assert(idle.stopDMAForRelease() && !idle._dmaQuarantine && (idle._pci->command & 4));
    // Ring programming and runtime activity are independent of command ownership.
    for (unsigned mode = 0; mode < 3; ++mode)
        for (bool canDisable : { false, true }) {
            Ath10kPCIDevice d;
            d._cePipesProgrammed = mode == 0;
            d._runtimeActive = mode == 1;
            d._runtimeInterruptsEnabled = mode == 2;
            d._pci->disableWorks = canDisable;
            assert(d.stopDMAForRelease() == canDisable && d._dmaQuarantine);
        }
    Ath10kPCIDevice pm;
    pm._cePipesProgrammed = false;
    pm._runtimeActive = false;
    assert(pm.stopDMAForRelease(true) && !pm._dmaQuarantine && !(pm._pci->command & 4));
    Ath10kPCIDevice pmBad;
    pmBad._cePipesProgrammed = false;
    pmBad._runtimeActive = false;
    pmBad._pci->disableWorks = false;
    assert(!pmBad.stopDMAForRelease(true) && pmBad._dmaQuarantine);
    puts("DMA radio release passed: all five command owners block unverified release, PCI bus master verified, failed disable retains mappings.");
}
