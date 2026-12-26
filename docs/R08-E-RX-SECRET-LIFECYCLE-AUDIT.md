# R08-E — RX secret/plaintext buffer lifecycle

## Scope

Audit rekey, link-down, runtime stop, defragmentation and host reorder teardown for
stale decoded frame data remaining in kernel-owned memory after its logical owner
has been discarded.

## Findings and changes

- `RXDefrag::Entry` retains fragment bytes (including reconstructed plaintext for
  native-WiFi decapsulation). Previously reset, timeout and several rejection
  paths only cleared `active`; bytes and identity metadata remained resident.
- A cancelled defrag transaction also left its speculative `pendingEntry` bytes
  resident. This was especially relevant when RX refill/index publication failed.
- Host `RXReorder` owns cloned `RXBatch` objects containing decoded Ethernet
  payload. `step()` and `clear()` previously destroyed them without wiping.
- Added full-entry wiping for defrag invalidation, timeout, transaction cancel,
  transaction begin and reset. Committed entry is copied before pending scratch
  is wiped.
- Added full `RXBatch` wiping after optional ordered release and before destroy;
  this also covers DELBA drain, key-change discard and link-down reset.
- Existing lifecycle hooks already call `_rxReorder.discardForKeyChange()` and
  `_rxDefrag.reset()` on rekey, and `networkLink(false)` resets both on disconnect,
  interface disable and runtime stop. No lifecycle policy change was needed.

## Validation boundary

Host tests verify memory contents are zero at destroy/reset boundaries and source
contracts verify all relevant paths use the wipe helpers. This does not prove the
compiler/kernel implementation of secure wipe on target macOS, nor does it replace
hardware validation of firmware rekey/DELBA timing.
