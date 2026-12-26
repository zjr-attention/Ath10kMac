# R07-C — Production typed MMIO access boundary

**Baseline:** R07-B Typed MMIO design package.
**Implemented:** production `Ath10kRegisterIO` now exposes `AccessResult::{Granted, Deferred, Denied, Fault}`, plus `read32Result()` and `write32Result()`. Existing boolean `read32()` / `write32()` remain source-compatible wrappers and return true only for `Granted`.

## Lease rules

- Bounds/alignment failure returns `Fault` before invoking the access hook.
- A hook result other than `Granted` returns unchanged; no BAR access and no end hook occur.
- `Granted` performs exactly one direct transaction and then invokes the paired end hook, even if the direct transaction itself fails.
- A direct transaction failure maps to `Fault`; it is never reclassified as `Deferred`.
- The begin token remains held through the direct volatile access and its I/O fences.
- Direct SOC_WAKE/RTC_STATE accesses retain their non-recursive path.

## Production runtime mapping

`runtimeMMIOBegin()` now returns typed outcomes:

- SOC_WAKE/RTC_STATE: `Granted` (preserves existing direct wake protocol).
- Missing runtime lock/context: `Fault`.
- PM/stop policy blocks ordinary access: `Denied`.
- Wake succeeds: `Granted`, retaining the runtime wake lock until `runtimeMMIOEnd()`.
- Wake fails: `Fault`, releasing the lock before returning.

The current production callback does **not** yet produce `Deferred`. It still uses the existing lock acquisition and bounded wake attempt. This is deliberate: a typed enum does not create a no-wait primitive. No `IOSimpleLockTryLock` assumption has been introduced.

## Compatibility and scope

All existing `read32()` / `write32()` call sites retain their boolean behavior. No IRQ filter/action, CE ACK, MSI/INTx, DMA, or power sequencing was changed. The host test fixture compiles the same runtime callback body and verifies typed outcome propagation, no-end behavior for non-granted outcomes, end pairing for granted access, bounds failures, and PM denial.

## Validation limits

Host tests validate the RegisterIO contract and mock runtime callback. They do not validate real IOKit lock semantics, BAR detach concurrency, macOS MSI/INTx replay, Kext loading, or physical hardware. A fresh macOS Kext build is required before treating this increment as build-validated.
