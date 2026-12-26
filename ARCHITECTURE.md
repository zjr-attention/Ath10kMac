# Ath10kMac source layout and migration boundaries

This layout is intentionally incremental. Directory placement is not, by itself, a
claim that a subsystem has already been decoupled.

```text
src/
├── control/                 # IOUserClient / user-to-kernel control boundary
├── core/                    # future shared PCIe/DMA/CE/firmware/IRQ ownership
├── kext/                    # legacy device owner and hardware headers (transitional)
├── network/
│   ├── ethernet/            # current IOEthernetController data path implementation
│   └── airport/             # future, mutually-exclusive IO80211 adapter
├── runtime/                 # runtime and power translation units
├── security/                # future RSN/EAPOL/key-management boundary
├── shared/                  # user/kernel wire and security contracts
└── wireless/                # future shared scan/association/station engine
```

## Current move in this revision

- `src/kext/Ath10kUserClient.cpp` → `src/control/Ath10kUserClient.cpp`
- `src/kext/Ath10kNetwork.cpp` → `src/network/ethernet/Ath10kNetwork.cpp`
- `src/kext/Ath10kRuntime.cpp` → `src/runtime/Ath10kRuntime.cpp`
- `src/kext/Ath10kPower.cpp` → `src/runtime/Ath10kPower.cpp`

The Makefile, source-based tests, test generators, and review-document path references
were updated with those moves. The translation-unit contents were not refactored.

## Transitional rules

1. `Ath10kPCIDevice` remains the only PCI/IOKit device lifecycle owner and continues to
   inherit `IOEthernetController`.
2. Hardware headers remain in `src/kext/` for now because their include graph is highly
   connected. Moving them is a separate mechanical change after include dependencies
   and generated build dependencies are mapped.
3. `src/core`, `src/wireless`, `src/security`, and `src/network/airport` are architectural
   destinations, not implemented subsystems yet.
4. Ethernet and Airport adapters are mutually exclusive for a physical PCI function.
   Neither may independently own DMA, IRQ, firmware, or transport queues.
5. Do not move key installation, EAPOL authorization, DMA ownership, or WorkLoop/gate
   operations merely to make the tree look cleaner.

## Next migration order

1. Keep the new paths and test/build references stable.
2. Add narrow adapter contracts under `src/network/` without changing call behavior.
3. Introduce an Ethernet wrapper and route one callback at a time through it.
4. Extract station coordination into `src/wireless/` only after state-field ownership,
   gate requirements, and event ordering are documented.
5. Move hardware implementations into `src/core/` only after lifecycle/teardown
   ownership is explicit.
6. Prototype Airport independently for the exact target macOS release.
