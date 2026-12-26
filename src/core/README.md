# Core (staged)

Reserved for the future shared QCA hardware core: PCIe, DMA, CE, HTC/HTT/WMI transport,
firmware, IRQ and power resource ownership. Implementations remain in `src/kext/`
for now; moving them is deferred until include dependencies and teardown ownership are
explicitly mapped. Do not create a second owner for hardware resources.
