# R07-B — Typed MMIO outcomes and IRQ handoff design

**Baseline:** R07-A complete source package, including the user's previously build-validated PCH fix.
**This increment:** correct the production comments so they describe the actual 200 us wake attempt; define the next production API contract and integration gates.
**Runtime behavior:** unchanged. No production IRQ or MMIO control-flow change is made in this increment.

## 1. Correction to the current behavior description

`runtimeMMIOBegin()` selects `kInterruptWakeTimeoutUs` when `_interruptDepth != 0`. `RuntimePowerState::wake()` does not merely inspect `awake`: when it is false, it writes `SOC_WAKE`, polls `RTC_STATE`, and delays until success or the 200 us budget is exhausted. The previous "already-awake window" comments were inaccurate. The 200 us cap is bounded, but it is not a no-wait path.

The filter currently holds `_runtimeIRQLock` with local interrupts disabled while RegisterIO enters the hook and acquires `_runtimeWakeLock`. Thus the present filter path can perform both a nested spin-lock acquisition and a bounded wake attempt.

## 2. Typed MMIO contract required before deferred integration

The eventual RegisterIO boundary should expose these outcomes:

| Outcome | Meaning | Caller policy |
|---|---|---|
| `Granted` | Hook acquired the access lease and target is safe for the transaction | Perform exactly one MMIO operation, then call the matching end hook |
| `Deferred` | A no-wait IRQ access could not proceed now (lock busy or runtime target asleep) | Do not touch BAR; do not call end hook; do not count as hardware fault |
| `Denied` | PM/stop policy explicitly forbids the access | Do not touch BAR; preserve PM/teardown policy |
| `Fault` | Invalid BAR access, wake transaction failure, or actual MMIO failure | Fail closed through the existing fault/recovery path |

Compatibility requirements:

- Keep `read32()` and `write32()` as boolean wrappers for existing call sites; they return true only for `Granted` plus a successful direct transaction.
- Add typed variants for the small number of callers that need to distinguish `Deferred` from `Denied` and `Fault`.
- `AccessEnd` runs only after a successful `Granted` begin, including when the actual direct access reports failure. It must never run after `Deferred`, `Denied`, or `Fault` from begin.
- The lease/token remains paired with the exact begin/end invocation; no lock is released before the BAR transaction.
- Direct SOC_WAKE/RTC_STATE accesses retain their current non-recursive behavior and bounds/order checks.
- Do not silently translate a failed direct MMIO transaction into `Deferred`.

A typed enum alone does not make the path non-blocking. The production hook must only return `Deferred` after a genuinely non-blocking acquisition / state check. No unverified `IOSimpleLockTryLock` API is assumed in this patch.

## 3. Required IRQ callback protocol

A safe future filter/action split needs an explicit callback contract:

1. **MSI:** the vector identifies this device. The filter may schedule the WorkLoop on `Deferred`, but the worker must own wake and establish device-side masking before CE acknowledgement or service.
2. **Shared INTx:** if the cause register cannot be read, the filter has not proved this device asserted the line. It must not claim the interrupt merely to force an action. The exact provider/controller behavior on an unclaimed shared interrupt must be validated before choosing retry/defer behavior.
3. **Worker:** wake target; verify device-side mask using the existing ordered mask sequence and posted-write readback; only then acknowledge CE1–CE3 and service CE/WMI.
4. **Rearm:** preserve the existing unmask order and readback validation. Any generation/pending mechanism must close the race between service completion and rearm.
5. **PM/stop:** no deferred IRQ may resurrect a stopped source or bypass `powerIOBlocked()`. System PCI sleep remains a full driver restart/rematch path, not an in-place restoration of old DMA/CE/security state.

Do not use `signalInterrupt()` as a generic retry mechanism. Do not add a software-only "pending" bit and assume it recreates a lost MSI/INTx delivery; it only records software knowledge and does not establish hardware/controller replay semantics.

## 4. Production integration gates

Before changing the filter/action implementation, collect evidence for both interrupt modes on the target macOS version:

- Identify whether the device is using MSI or shared INTx and record the IOKit event-source/provider configuration.
- Establish what happens when the filter returns false while the device cause remains asserted, and whether the provider/controller retries after the line/vector condition changes.
- Establish whether an MSI remains pending/coalesced while the QCA target is asleep and the device-side mask is unavailable.
- Verify whether the event source invokes the action for a filter that returns true after a deferred software decision, and how disable/enable interacts with pending delivery.
- Exercise simultaneous interrupt arrival, worker wake, device mask, CE acknowledgement, and rearm; preserve the existing posted-write readbacks.

Until those gates are met, retain the current production callback path and use the host-only `RuntimeMMIOPolicyPrototype` / `RuntimeIRQHandoff` strictly as protocol models. They do not prove IOKit provider behavior.

## 5. Validation scope for this increment

- Source-level diff must show only comment corrections and this design document.
- Existing host tests validate the abstract access outcomes and handoff ordering, not production `IOSimpleLock` behavior or MSI/INTx replay.
- A macOS Kext rebuild is required after this source update. No claim of Kext load or physical hardware validation is made here.
