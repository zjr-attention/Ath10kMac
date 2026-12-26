# R07-J — typed INTx observation and action-state model

## Scope and non-goals

R07-J adds a host-testable policy model only. It does **not** change
`runtimeIRQFilter()`, `runtimeIRQAction()`, MSI behavior, register access,
interrupt masking, or WMI teardown. The model is not evidence of
`IOFilterInterruptEventSource` behavior or physical shared-INTx line semantics.

## Typed cause observation

`RuntimeINTx::CauseReadResult` separates `Granted`, `Deferred`, `Denied`,
`Fault`, and `AllOnes`. `classifyCause()` establishes ownership only when the
read was granted and the value is not all-ones:

| Observation | Classification | Model filter disposition |
|---|---|---|
| Granted + device cause bit | Owned | Claim and schedule |
| Granted + no device cause bit | Not ours | Ignore shared interrupt |
| Deferred | Unresolved | Requires platform policy |
| Denied | Unresolved | Requires platform policy |
| Fault | Unresolved | Requires platform policy |
| All-ones | Unresolved | Requires platform policy |

A granted `0xffffffff` value is normalized to `AllOnes`; it is never treated as
proof that this device asserted the shared line. `Deferred`, `Denied`, and
`Fault` remain distinct in the returned observation so diagnostics and later
policy can distinguish temporary unavailability, PM denial, and hardware/I/O
failure.

## Action ordering

For the positively-owned path, the model permits only:

`Idle -> Scheduled -> Masking -> ServiceReady`

The transition to `ServiceReady` requires a successful mask completion. A
mask failure transitions to terminal `Failed`; there is no rollback or
re-enable transition. A `NotOurs` observation transitions to `Ignored` and
cannot enter masking. An unresolved observation transitions to
`UnresolvedNeedsPlatformPolicy` and cannot schedule the action in this model.

This intentionally leaves an unresolved integration question: the real IOKit
filter callback returns a boolean, while an unresolved read does not establish
whether this device owns a shared interrupt. The model does not invent a
`return true`, `return false`, retry, or `signalInterrupt()` strategy. A
platform-specific decision requires evidence for line deassertion, event
source scheduling/replay, and the consequences of an asserted shared line.

## MSI separation

This model is INTx-specific. It does not use `_runtimeIRQWakePending`, does not
model MSI, and does not infer that MSI deferred handling can be reused for
shared INTx.

## Validation boundary

`tests/test_runtime_intx_policy.cpp` exercises classification and state
transitions as a standalone host executable. It does not include IOKit and is
not linked into the Kext. Python wiring tests verify the model remains
unreferenced by production runtime sources. No production behavior changes in
R07-J.
