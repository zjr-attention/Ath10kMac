# R08-O — IORegistry capture identity and duplicate-property guard

## Scope

This change is limited to the INTx diagnostic collector and its host-side tests. It does not change Kext C++ code, interrupt handling, counter ownership, power management, DMA, or network datapaths.

## Findings addressed

1. `Ath10kPMDriverGeneration` is populated from `getRegistryEntryID()`. That is an IORegistry entry/provider identity, not proof of a newly constructed `Ath10kPCIDevice` object. The collector and analyzer must not reinterpret it as a driver-object generation.
2. `ioreg -r -c Ath10kPCIDevice -l -w 0` may return more than one matching service instance. Flattening all properties into one dictionary can silently combine unrelated devices. The collector now requires exactly one `<class Ath10kPCIDevice ...>` instance in the command output.
3. Repeated allowlisted property names in one parsed snapshot are ambiguous. The collector now rejects duplicate allowlisted keys rather than silently taking the last value. Repeated non-allowlisted properties remain ignored. The zero-match case is also explicitly tested, so both missing and multiple matching service instances fail closed.

## Limits

- The class-marker count is a defensive parser guard for the textual `ioreg` output format; it is not a substitute for an on-device fixture captured from every supported macOS version.
- Exactly one matching class instance does not prove that the service object remained the same between separate sampling invocations.
- Provider identity does not establish driver-object identity or counter lifetime.
- Counter decreases remain ambiguous between wrap and reset unless a trustworthy counter epoch is published.
- Independent IORegistry property reads are not promoted to an atomic multi-property snapshot by this collector change.

## Validation

Focused tests cover duplicate allowlisted keys, ignored duplicate non-allowlisted keys, zero and multiple matching class markers, and snapshot-level rejection. The fixture remains synthetic; target-macOS `ioreg` output is still needed to validate formatting compatibility. Full test results are recorded in the accompanying report after execution.

## Safety boundary

No production Kext source was modified. No target-Mac Kext build is required for this collector-only change. A real macOS `ioreg` capture fixture should be added before relying on the class-marker parser across OS releases.
