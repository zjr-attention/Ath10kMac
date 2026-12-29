# R10 runtime CE-state retry update — 2026-12-26

**Current milestone:** R10 runtime CE-state retry, data-doorbell reconciliation
and MLME Deauth validation implemented as version 1.0.15.
The deployed 1.0.12 runtime was healthy at the link level (WPA2 associated, no
AP kickout, no beacon misses), but the 8-hour App log recorded 125 automatic
recoveries, led by `data-tx-completion-ce` (48), `runtime-ce2-repost` (26),
`runtime-ce1-repost` (25), and transient CE3 read-index states.

- CE4 TX completion checks now retry a transient snapshot/read-index mismatch
  until the existing five-second ownership deadline instead of stopping the
  firmware runtime on the first sample.
- WMI/HTT/connection CE3 state checks now use a one-second, one-millisecond-tick
  retry budget in both the timer and IRQ worker paths. Persistent failures still
  call `endWMIRuntime()` with the original reason.
- CE1/CE2 receive reposting records a pending repost before returning success to
  the worker. The next poll completes that repost before reading either ring, so
  an event is never parsed or delivered twice while the descriptor is retried.
- A deferred firmware-indicator MMIO read is treated like the already-handled
  deferred wrapper-summary read; it keeps the IRQ masked and schedules a short
  poll instead of declaring `runtime-mmio-failed`.
- New diagnostics: `Ath10kWMIRuntimeStateRetries`,
  `Ath10kWMIRuntimeStateRetryReason`, and `Ath10kWMIRuntimeRepostPending`.
- Host regressions cover transient and persistent CE4 mismatches, CE2 repost
  retry without duplicate parsing, timer/IRQ retry-window expiry, and the
  retryable-vs-terminal error classification.
- Version synchronized to 1.0.13. `make kext` and symbol checks pass on the
  target Intel Mac. Python unittest: 308 passed. Focused
  `tx_watchdog`, `connection`, `wmi_runtime`, and `runtime_irq` ASan/UBSan tests
  pass. Full `scripts/run-tests.sh` remains blocked by unrelated pre-existing
  `-Werror` warnings in `test_power.cpp` and a stale `test_linux_parity.cpp`
  call signature.

**Next:** replace the injected 1.0.12 kext with `build/out/Ath10kMac.kext` and
reboot. On 1.0.13, check `Ath10kDriverVersion`, `Ath10kWMIRuntimeStateRetries`,
`Ath10kWMIRuntimeRepostPending`, and the App's `recovery-start` cadence.

### 1.0.13 hardware follow-up → 1.0.14

1.0.13 booted successfully and removed the old CE4/CE3/repost recovery reasons.
Its first two post-boot App recoveries were both `data-tx-doorbell`, about
13–14 seconds after reconnect, while `DataTxErrors` remained zero. The output path
had treated any bool write/readback failure as ambiguous and fatal.

- `submitDataPacket` now uses the typed write result. If the MMIO hook rejects
  the write before it reaches the hardware, the just-claimed slot, pending count
  and write index are rolled back and the same mbuf is retried by `IOOutputQueue`.
- If the write is granted but readback is transiently stale, descriptor
  ownership remains committed and `serviceDataTX` reconciles the index within
  its existing five-second deadline instead of tearing down the runtime.
- Added `Ath10kDataTxDoorbellDeferred` and
  `Ath10kDataTxDoorbellUnconfirmed` diagnostics. Version bumped to 1.0.14;
  `make kext`, symbol check, 308 Python tests and focused
  `tx_watchdog`/`connection`/`wmi_runtime`/`runtime_irq` ASan/UBSan tests pass.

### 1.0.14 MLME audit → 1.0.15

Confirmed the active project interface through IORegistry is `en2`
(`Ath10kPCIDevice` child `IOEthernetInterface`, MAC `3c:a0:67:c7:91:1f`).
The 1.0.14 runtime had no authentication/association rejection; four link
breaks were all preceded by an accepted Deauth (`subtype=0xc0`, `reason=3`,
`rxChannel=48` matching the then-operating channel). The host scan generation
did not change during a later stable observation window.

- Added a hard channel gate for Deauth/Disassoc: frames whose known RX channel
  differs from the current operating channel are counted and ignored.
- Added a 10-second duplicate window keyed by subtype/reason/Sequence Number
  and exposed Retry, Sequence, SNR, operating channel, scan generation,
  during-scan flag, ignored-off-channel count and duplicate count.
- Extended the unit regression for off-channel rejection, on-channel disconnect
  and duplicate suppression. Version boosted to 1.0.15; `make kext` and symbols
  pass; 308 Python tests and focused ASan/UBSan regressions pass.

---

# R10 runtime RX setup recovery update — 2026-12-26

**Current milestone:** R10-RX-INDEX-RETRY implemented in host source; target-Mac
validation is pending. The deployed 1.0.11 snapshot showed `rx-setup-tx-index`
while CE Pipe initialization had passed 3 rounds with 6 configured pipes verified.
`Ath10kCERingProgramAttempted` refers to a separate CE0 diagnostic probe and is
not evidence that normal CE ring programming was skipped.

- Compared the R10 RX setup path with the Library reference source. Both versions
  immediately stopped runtime on one failed or unexpected CE source-read-index
  sample after a descriptor doorbell.
- Changed RX setup to preserve descriptor/buffer DMA ownership and retry uncertain
  index samples on subsequent runtime ticks, without rewriting/reposting the
  descriptor or advancing the stage. The existing 5-second deadline remains the
  hard bound; persistent uncertainty stops with a distinct timeout reason and
  exact CE/stage/read-value diagnostics.
- Added IORegistry counters for read attempts, MMIO read failures, unexpected
  index values, last CE/value and read success.
- Added host regression coverage for a transient MMIO read failure, one invalid
  index sample followed by recovery, and persistent invalid samples timing out
  without ownership release or repost.
- Synchronized Kext version to 1.0.12.

Validation: 308 Python tests passed; focused RX setup C++17 ASan/UBSan test passed
at `-O0`; focused RX refill C++17 ASan/UBSan test passed at `-O0`; production
control/reset stack test passed at 16 KiB (O0 max frame 1280 bytes, O2 max frame
1024 bytes). Full `scripts/run-tests.sh` did not complete within the execution
limit. No native macOS Kext build, symbol check, Kext load or physical QCA9377
validation has been performed for 1.0.12.

**Next:** build/install 1.0.12 on the target Mac after rebooting from the current
failed/quiesced runtime, then capture the new RX setup TX-index telemetry and
verify `en2` remains active before performing Mainland-China DNS/domain tests.

---


## 8. 2026-12-19 source-layout migration update

The first directory-layout step has now been applied to the working tree:

- `src/kext/Ath10kUserClient.cpp` moved to `src/control/Ath10kUserClient.cpp`.
- `src/kext/Ath10kNetwork.cpp` moved to `src/network/ethernet/Ath10kNetwork.cpp`.
- `src/kext/Ath10kRuntime.cpp` and `Ath10kPower.cpp` moved to `src/runtime/`.
- Makefile prerequisites, source-based tests, test generators, and review-document path references were updated.
- `src/core/`, `src/wireless/`, `src/security/`, and `src/network/airport/` were established with README boundary notes. These are staging destinations, not implemented code.
- Hardware headers and `Ath10kPCIDevice.cpp/.hpp` intentionally remain in `src/kext/`; no hardware lifecycle, WorkLoop, DMA, IRQ, security, or TX/RX behavior was changed.

Validation on this working tree: `python3 -m pytest -q tests` reports 131 passed and 26 subtests passed. A macOS Kext build and hardware validation were not run in this Linux environment. See `ARCHITECTURE.md` for the current directory map and transitional rules.


# Ath10kMac Development Plan — consolidated status update

**Status date:** 2026-12-22  
**Current milestone:** R08-M completed; R08-N is next.  
**Source-line warning:** R07-U and later work use a recovered source line based on
`Ath10kMac-restructured-20261221.zip`. They do not inherit the earlier original
R07 full-source package's successful macOS build result.

## 9. Project objective and architecture decisions

The project is progressing toward two mutually exclusive network presentations
for one physical QCA PCI function:

- Keep Ethernet as the initial stable operating mode; add native macOS Wi-Fi /
  Airport later without allowing two adapters to own the same device.
- Keep PCIe, DMA, firmware, CE, HTC/HTT/WMI, IRQ and power ownership in one shared
  hardware owner.
- Keep Ethernet and future Airport adapters above that owner. Airport will
  eventually contain version-sensitive `IO80211Controller` and
  `apple80211Request` integration.
- Extract station/scan/association coordination into `src/wireless/` only after
  state ownership, WorkLoop/gate requirements and event ordering are explicit.
- Keep RSN/EAPOL/key management behind a security boundary. Kernel-side key
  installation and data-port authorization remain authoritative; a user-space
  MIC-valid indication alone must never authorize protected data.
- Treat `src/core/`, `src/wireless/`, `src/security/` and `src/network/airport/`
  as architectural destinations until their implementations and ownership
  contracts are complete. Directory names alone do not prove decoupling.
- Do not broadly rewrite `Ath10kPCIDevice`, DMA, CE, IRQ, firmware bring-up or
  security data paths merely to improve directory aesthetics.
- Review GPL-2.0 obligations before copying `itlwm` / `AirportItlwm` code;
  architectural patterns may be studied independently.

## 10. Completed work — R07 runtime IRQ and diagnostics

R07-A through R07-Z established an IRQ/runtime audit and diagnostic foundation:

- Reviewed runtime MMIO wake behavior, IRQ filter/action paths, MSI deferred
  handoff, shared INTx ownership, mask/unmask ordering, WorkLoop serialization,
  timer/IRQ interleaving and teardown lifecycle.
- Added typed MMIO access outcomes (`Granted`, `Deferred`, `Denied`, `Fault`)
  and typed INTx cause observations, retaining boolean compatibility wrappers.
- Added fail-closed INTx diagnostics for cause-read failure, Deferred, Denied,
  Fault, all-ones, not-ours, owned and mask-failure observations.
- Added runtime IRQ metadata (EventSource auto-disable and provider interrupt
  type), JSONL capture and offline analysis. Metadata is not proof of physical
  interrupt replay/retrigger behavior.
- Fixed `startRuntimeWorkerIRQ()` allocation-vs-registration retry behavior.
- Audited MSI deferred handoff, timer/IRQ interleaving, lock ordering and teardown.
  Static review does not prove provider callback drain or physical MSI/INTx replay.
- Preserved fail-closed behavior and DMA quarantine. Do not release DMA mappings
  when hardware ownership is not proven clean.
- The 200-us interrupt wake budget remains a bounded wake attempt, not a true
  no-wait path. Target-asleep timeout versus real MMIO fault needs further
  distinction and target-hardware validation.
- IORegistry diagnostic properties are published individually, not as an atomic
  snapshot absent a common serialization protocol.

## 11. Completed work — R08 RX ownership, peer and plaintext lifecycle

R08-A through R08-H addressed RX completion ownership and identity isolation:

- **R08-A:** moved network delivery and telemetry after successful refill, DMA
  synchronization, ring/index publication and software ownership commit, avoiding
  duplicate delivery when refill fails and a completion is retried.
- **R08-B:** added transactional RX defragmentation; speculative Entry changes and
  counters commit only after RX ownership commit and are cancelled on refill failure.
- **R08-C:** staged RX telemetry/diagnostic effects to avoid duplicate accounting
  when an uncommitted completion is retried.
- **R08-D:** audited post-completion reorder, bounded queue storage, key-epoch
  checks, PN acceptance and EAPOL/Ethernet delivery order.
- **R08-E:** wiped stale plaintext and fragment material in RXDefrag, RXReorder,
  RXBatch and assembly scratch across reset, timeout, cancellation, key change,
  disconnect and failure paths.
- **R08-F:** distinguished normal DELBA ordered draining from Peer Unmap/Remap
  invalidation; stale reorder buffers for a retired peer are discarded.
- **R08-G:** introduced a separate peer-identity generation for RXDefrag and
  invalidated committed and pending fragment state on identity changes.
- **R08-H:** tagged queued RX metadata with peer identity epoch and rejected stale
  queued completions before security/reorder/network delivery, while still
  completing DMA refill and ownership advancement for dropped completions.

Open RX limitations:
- The one-TID-per-HTT-completion assumption in the defrag transaction model needs
  validation against all supported firmware variants.
- Host epochs protect already-observed queued metadata, but cannot identify an old
  firmware completion first delivered only after the same Peer ID has been reused.
  Firmware ordering/flush guarantees or hardware capture are required.
- Native Wi-Fi RX header/QoS layout heuristics remain unproven for all firmware.
- Host tests do not prove real PCIe/DMA timing, IOKit ownership or QCA firmware behavior.

## 12. Completed work — R08 security and event observability

R08-I through R08-M audited key-install indications and established diagnostics
without inventing firmware correlation tokens:

- **R08-I:** audited Peer MAP/UNMAP accounting and found no confirmed wire-level
  transaction token, generation, WMI command ID or CE transaction ID in SEC_IND
  to correlate a delayed indication to one key-install command.
- **R08-J:** mapped CE3 WMI H2T key-command submission, CE1 SEC_IND receive and
  CE2 WMI/Echo receive. Host polling order is not proof of firmware production
  order. CE3 ownership completion, WMI credit return and Phase-4 Echo are not
  proven CE1 flush barriers.
- **R08-K:** added host-local `securityCommandSerial`, phase and in-flight tracking.
  Host key phase advances only after both CE3 ownership completion and matching
  SEC_IND. The serial is not a firmware token and cannot disambiguate a stale
  indication arriving during a later same-peer/same-phase operation.
- **R08-L:** added security event diagnostics and `scripts/capture-security.py`
  for periodic IORegistry JSONL snapshots. It records counters, peer/cipher/phase,
  host serial and uptime timestamps, excluding key bytes, EAPOL, MIC, PN and payload.
- **R08-M:** delivered standalone `scripts/analyze-security.py` to group snapshots
  by host-local serial, inspect context/timestamp relations and emit Markdown/JSON.
  Counter decreases remain wrap/reset ambiguous; nondecreasing differences are
  candidate deltas, not proof. Phase-4 Echo is explicitly not a CE1 barrier.

R08-M delivery/integration status:
- Kit: `Ath10kMac-R08-M-SECURITY-TRACE-ANALYZER-20261222-kit.zip`
- Report: `Ath10kMac-R08-M-SECURITY-TRACE-ANALYZER-20261222-report.md`
- Seven analyzer unit tests and CLI JSON smoke test passed.
- This is a standalone add-on, not merged into the production source tree:
  the R08-L full-source ZIP was unavailable in the working runtime during R08-M.
  No cumulative R08-L-to-R08-M patch/full-source archive was produced.
- The Library contains the R08-L patch and report. Restore/verify the exact R08-L
  source baseline before integrating R08-M or making source-tree changes from it.

## 13. Validation ledger and build status

- The earlier original R07 full-source package passed the user's macOS x86_64
  `make kext` and `scripts/check-kext-symbols.py`. This is the known
  build-validated baseline.
- R07-U and later recovered packages are a separate source line. Host tests,
  patch checks and ZIP integrity do not inherit the original R07 build result.
- R08-B reported 249 pytest tests plus 26 subtests. Its focused RX pipeline,
  network RX and RX refill C++ targets passed C++17/O2, `-Wall -Wextra -Werror`,
  ASan and UBSan. The broader performance runner timed out before all RX targets;
  do not call the full runner successful.
- Later R08 milestone test counts are revision-specific and must not be summed
  as one cumulative test count.
- R08-M's seven tests validate only the standalone analyzer and CLI smoke path.
- No R08 recovered revision is confirmed macOS Kext build/link/symbol-check/load
  or physical-hardware validated.
- Do not claim Ethernet traffic, native Wi-Fi association, WPA2 handshake or
  QCA6174/QCA9377 operation without target-machine evidence.

## 14. Open risks and required evidence

1. **SEC_IND stale-event ambiguity:** no verified transaction token. Do not
   invent one or weaken confirmation semantics. Obtain firmware source/docs or
   controlled device traces proving ordering/flush.
2. **Cross-CE ordering:** CE3 completion, CE2 Echo and host drain order do not
   prove CE1 queue emptiness.
3. **Peer ID reuse:** host epochs cannot classify a stale completion first
   observed after ID reuse.
4. **RX format assumptions:** validate one-TID-per-completion and Native Wi-Fi
   QoS header layout with descriptors and over-the-air captures.
5. **Runtime IRQ:** validate EventSource auto-disable, MSI/INTx replay, shared
   INTx behavior, callback teardown and runtime-asleep cases on target macOS.
6. **DMA quarantine:** verify reboot-required diagnostics and post-reboot resource
   reclamation; never force-free quarantined mappings.
7. **Architecture extraction:** controller overrides, WorkLoop, Medium handling
   and substantial TX/RX logic remain in `Ath10kPCIDevice`. Ethernet is not yet
   a fully independent adapter.
8. **Native Wi-Fi:** `IO80211Controller` and private API compatibility remain
   future work for the exact target macOS release.

## 15. Next development sequence

### R08-N — Security trace correlation (next)

- Correlate multiple host serials across Rekey, Disconnect and Reconnect.
- Detect driver uptime epoch changes and prevent timestamp comparisons across
  reload/reboot boundaries.
- Diagnose missing samples, short transactions skipped between periodic snapshots,
  and counter/event count inconsistencies.
- Keep analysis conservative: no synthetic event reconstruction and no claim
  that periodic snapshots form a lossless event stream.
- Restore the exact R08-L source package, merge the R08-M analyzer and test it
  against actual `capture-security.py` output. Preserve the standalone kit.

### R08-O — Hardware evidence and protocol decision

- Build and symbol-check the exact recovered source revision on the target Mac.
- Capture CE1/CE2/CE3 diagnostics during repeated PTK/GTK rekey,
  disconnect and reconnect.
- Analyze timestamps/counters while accounting for sampling gaps and resets.
- Seek firmware-supported flush/ordering semantics. Change SEC_IND acceptance
  only after a real protocol guarantee is established.

### R09 — End-to-end driver validation

- Rebuild the exact integrated source on macOS 15.8.3 x86_64 / Xcode 26.3
  and run the Kext symbol checker.
- Perform staged load/start/stop and Ethernet traffic tests with SIP/Kext policy
  constraints documented.
- Validate RX refill/retry, BA/DELBA, peer remap, rekey and DMA quarantine on
  actual hardware.
- Do not begin Airport integration until Ethernet mode and shared hardware
  ownership are stable and reproducible.

### Architecture migration (parallel, gated)

- Preserve current directory boundaries and add narrow adapter contracts first.
- Extract Ethernet callbacks incrementally; do not claim independence while
  `Ath10kPCIDevice` owns controller lifecycle and substantial TX/RX paths.
- Extract shared hardware core only after DMA/CE/IRQ/firmware teardown ownership
  is explicit and testable.
- Prototype Airport separately against the exact target macOS SDK/private API.
  One physical device must have one active adapter owner.

## 16. Operating rules for future milestones

- State exact base revision and whether it is recovered or target-Mac build-validated.
- Report host tests, C++ sanitizer tests, patch application, ZIP integrity,
  macOS build/symbol checks, Kext load and physical hardware tests separately.
- Never infer hardware correctness from host models or source-contract tests.
- When firmware/IOKit semantics are unknown, prefer observability and explicit
  unknown states over speculative production changes.
- Keep key material and packet payload out of diagnostic logs.
- Publish exact SHA256 values; identify whether each patch is incremental or
  cumulative and the exact baseline it applies to.

## 17. Build and anomaly review — 2026-12-22

### R08-M analyzer test-runner correction

- The original seven analyzer tests were top-level pytest functions. Running
  `unittest discover` therefore reported `Ran 0 tests` without failing. This
  was a test-discovery defect, not a successful unittest run.
- Converted the seven cases to `unittest.TestCase` methods. Both
  `python3 -m unittest discover -s tests -v` and `python3 -m pytest -q` now
  discover and pass all seven cases.
- Re-ran Python bytecode compilation and the CLI JSON smoke test; both pass.
- Corrected standalone kit:
  `Ath10kMac-R08-M-SECURITY-TRACE-ANALYZER-20261222-kit-fixed.zip`
  SHA256: `e053b9cfb94c1e5b939492f694a48e18ab8e615755334fb50a53bcbf213b2ff8`.

### Source recovery update — R08-M reconstructed integration (2026-12-22)

- Recovered the full project tree from `Ath10kMac-restructured-20261221.zip`.
  The archive is a wrapper containing the project tree and an older nested ZIP;
  the project tree itself is the source input, not the nested archive.
- Reconstructed the R07-Z line by applying R07-U, R07-V, R07-W, R07-X, R07-Y,
  and R07-Z in order. Each patch passed applicability checks on the recovered
  baseline before application.
- Applied R08-A and R08-B. The original R08-C patch/full-source archive was not
  found. R08-C's documented changes were reconstructed from its report and
  source contracts: transactional RXBatch drop counters, deferred decode-failure
  IORegistry samples, and deferred RX direct/assembly/chained-buffer counters.
  This is a documented reconstruction, not a byte-identical restoration of the
  missing R08-C artifact.
- Continued through R08-D to R08-L, restoring peer reorder/defrag invalidation,
  queued peer epochs, SEC_IND audits, host INSTALL_KEY command lifecycle, and
  security event capture. Patch fuzz was needed where the recovered base had
  line drift; production methods and host fixtures were reconciled and tested.
- Integrated the R08-M security trace analyzer into `scripts/` and `tests/`.
  It remains an offline diagnostic tool; its host serial is not a firmware token,
  Phase-4 Echo is not a CE1 barrier, and periodic IORegistry snapshots are not a
  lossless event stream.

### Reconstructed source validation ledger

- `python3 -m pytest -q`: 306 passed, 26 subtests passed.
- `python3 -m unittest discover -s tests -p 'test_*.py' -q`: 278 passed.
- Host stack checks: 16 KiB passed; maximum frame 1280 bytes at O0 and 1024 bytes
  at O2.
- Focused C++ ASan/UBSan tests passed: RX pipeline, network RX, security
  disconnect, and WPA2 security. RX refill passed without sanitizers; the
  sanitizer run did not complete within the execution limit.
- The complete `PERFORMANCE_ONLY=1` runner did not finish within the 300-second
  execution limit; do not label the full runner passed.
- This Linux environment has no `xcrun` or macOS SDK. No macOS Kext compile,
  link, symbol check, load, IOKit runtime, or physical QCA hardware test is
  claimed. Rebuild and run `scripts/check-kext-symbols.py` on the target Mac.

### Remaining protocol and hardware gates

- Validate the one-TID-per-HTT-completion defrag transaction assumption against
  supported firmware descriptors/captures.
- The host peer epoch cannot identify a stale completion first delivered only
  after numeric peer-ID reuse; firmware ordering/flush evidence or hardware
  captures are still required.
- A delayed same-peer/same-phase SEC_IND still has no firmware correlation token;
  host `securityCommandSerial` is diagnostic state only.
- Validate R08-L event capture on hardware and correlate CE3/SEC_IND event order
  without treating CE2 Echo or periodic snapshots as a CE1 flush barrier.

### R09 — End-to-end driver validation (unchanged gate)

- Rebuild this exact reconstructed source on macOS 15.8.3 x86_64 / Xcode 26.3.
- Run the Kext symbol checker, then staged load/start/stop and Ethernet traffic
  tests with SIP/Kext policy constraints documented.
- Validate RX refill/retry, BA/DELBA, peer remap, rekey and DMA quarantine on
  actual hardware. Do not begin Airport integration until Ethernet mode and
  shared hardware ownership are stable and reproducible.

## 18. R08-N — Security trace capture/analyzer contract hardening (2026-12-22)

- Fixed the actual R08-L JSONL envelope mismatch: analyzer normalization now
  reads IOKit properties from nested `values` while retaining capture metadata.
- Added a unique `capture_id` per collector invocation. Analyzer transaction
  grouping now includes capture epoch, so a reused host-local serial cannot
  merge observations from different capture runs.
- Detects host monotonic regression and sample-number regression as stream
  boundaries, including when a capture ID is repeated in malformed/concatenated
  input.
- Suppresses driver timestamp subtraction for legacy flat records that lack
  capture identity and host monotonic metadata; emits an explicit
  `timestamp-epoch-unverified` finding instead.
- Keeps the analyzer offline/read-only. No production Kext code, security
  acceptance policy, key handling, or CE ordering behavior changed.
- Validation: `pytest` 311 passed + 26 subtests; `unittest` 283 passed;
  Python bytecode compilation and shell syntax checks passed; stack checks
  passed on 16 KiB host thread stack (max frame 1280 bytes O0 / 1024 bytes O2);
  nested-envelope CLI JSON smoke test passed.
- Not performed: macOS Kext build/link/symbol check, Kext load, IOKit runtime,
  QCA hardware capture, or full `scripts/run-tests.sh` completion.

### R08-N follow-up gates

- Capture and analyze an actual `capture-security.py` session from the target
  Mac; verify the IOKit property names and capture ID continuity.
- Confirm how uptimeNS behaves across driver stop/start and system sleep/wake;
  host monotonic segmentation is a conservative stream boundary, not proof of
  firmware event continuity.
- Continue treating periodic snapshots as lossy and host serial as non-wire
  metadata. No inference of CE1 flush or key-install correctness is allowed.

## 19. Source recovery and single-package policy — 2026-12-23

### Current reproducible source baseline

- Recovered the original available input archive `Ath10kMac-restructured-20261221.zip`
  (SHA-256 `d9149779a0f85fd08b4855993da0216aec9fb1ef9eb767f4c885049ad84f5050`).
- Re-applied the R07-U through R07-Z patch chain, then R08-A and R08-B, followed
  by the documented R08-B-to-R08-M reconstruction patch and R08-M-to-R08-N patch.
  Each patch passed `git apply --check` on its exact preceding tree.
- The resulting reproducible baseline is R08-N. It is a reconstructed source
  line, not a byte-identical restoration of the missing historical R08-L ZIP.
- Historical chat records describe R08-O through R08-W diagnostic-tool changes,
  but their exact source patches/full-source package are not present in the
  accessible Library. They are not silently represented as integrated in this
  R08-N tree. Reconstruct those increments from their recorded contracts before
  claiming an R08-W source baseline.

### Validation on the recovered R08-N tree

- `python3 -m py_compile scripts/*.py tests/*.py tests/generators/*.py`: PASS.
- `sh -n scripts/run-tests.sh`: PASS.
- `python3 -m pytest -q`: 311 passed, 26 subtests passed.
- `python3 -m unittest discover -s tests -p 'test_*.py' -q`: 283 passed.
- 16 KiB host stack checks: PASS; maximum frame 1280 bytes O0 / 1024 bytes O2.
- Full `scripts/run-tests.sh`, macOS Kext compile/link/symbol check, Kext load,
  IOKit runtime and physical QCA hardware tests were not performed in this recovery.

### Package retention rule

- Keep exactly one current full-source ZIP at
  `/Ath10kMac/Ath10kMac-latest-full-source.zip`.
- After each source change, validate the working tree, rebuild this ZIP, calculate
  SHA-256, and overwrite the same Library path. Do not create milestone-specific
  historical full-source ZIPs.
- Keep the development plan and validation report as separate documents; patches
  may be retained as change records, but they are not substitutes for the source ZIP.

## 20. R08-N package metadata correction — 2026-12-23

- Corrected `scripts/run-connectivity.sh` from mode `0644` to `0755`. A clean
  extraction of the previous package revealed the executable bit was not
  actually preserved, and `tests/test_app_launcher_permissions.py` correctly
  caught it. This change does not modify production C++ or runtime behavior.
- Re-ran full pytest (`311 passed`, `26 subtests`) and full unittest discovery
  (`283 passed`); both pass. Python bytecode compilation and shell syntax checks
  pass. The maintenance runner was attempted but exceeded the 300-second limit
  after the station-maintenance case; it remains incomplete, not passed.
- Continue with a conservative R08-O evidence audit before changing lifecycle
  diagnostics. `Ath10kPMDriverGeneration` is provider IORegistry identity from
  `getRegistryEntryID()`, not a driver-object generation. `publishConnection()`
  and `publishDiagnosticProperties()` perform independent property writes and
  are not atomic snapshots. Do not add or consume a synthetic generation or
  snapshot guarantee without a verified allocation/publication protocol.
- No target-Mac Kext build was performed. The permission correction alone does
  not require one; any later production C++ change will trigger a target-Mac
  build request before claiming build validation.

## 21. R08-O IORegistry capture identity guards — 2026-12-23

- Hardened `scripts/capture-intx.py` against ambiguous IORegistry output: require exactly one textual `Ath10kPCIDevice` class instance per snapshot and reject duplicate allowlisted property keys instead of silently merging/overwriting values.
- Duplicate non-allowlisted properties remain ignored to preserve the collector's minimal-data allowlist.
- Added an explicit zero-match fixture: a snapshot with no `Ath10kPCIDevice` class marker must fail closed, complementing the existing multiple-match guard.
- Added focused tests for duplicate allowlisted properties, ignored duplicate unrelated properties, multiple matching service instances, and snapshot-level rejection.
- Reaffirmed that `Ath10kPMDriverGeneration` is provider/IORegistry identity, not a driver-object generation; the collector does not use it to establish object continuity.
- No production Kext C++ changed. This is a host-side diagnostic collector change only.
- Validation: full pytest 316 passed + 26 subtests; full unittest discovery 288 passed; Python bytecode compilation, shell syntax checks, and 16 KiB host stack checks passed.
- Not performed: macOS Kext build/link/symbol check, Kext load, target `ioreg` capture, or physical QCA hardware validation. The class-marker parser still requires validation against real `ioreg` output on the target macOS release.

## 22. R08-P — INTx driver-object continuity guard — 2026-12-23

- Corrected the analyzer's legacy fallback: if `Ath10kDiagnosticGeneration`
  is absent, adjacent counter deltas are now `null` with status
  `driver_identity_unknown`; no cross-sample totals are promoted to measured.
- Incomplete generation metadata remains fail-closed (`generation_unknown`);
  changed generations remain explicit boundaries (`generation_boundary`).
- A matching counter epoch no longer permits totals when driver-object
  generation is absent. Counter epoch and snapshot sequence remain independent
  guards and cannot establish object identity.
- Markdown and JSON reports retain the generation-tracking state; findings
  now explicitly state that driver-object continuity is unknown, and Markdown
  includes a dedicated explanation section.
- Test fixtures now declare a synthetic generation for tests that intentionally
  exercise trusted same-object deltas. Legacy and epoch-only cases explicitly
  remove generation metadata and verify totals are withheld.
- Focused validation: `pytest tests/test_intx_analysis.py tests/test_intx_capture.py`
  — 39 passed.
- No production Kext C++ or collector schema changed. No target-Mac build is
  required for this analyzer-only increment; no Kext build/load or hardware
  validation is claimed.
- Full-suite validation and the rolling ZIP SHA-256 are to be appended after
  completion of the package gate.
- Final host validation for this increment: full pytest **318 passed + 26
  subtests**; full unittest discovery **290 tests OK**; Python bytecode compilation
  and all top-level shell syntax checks passed. The package preserves
  `scripts/run-connectivity.sh` mode `0755`.

## 23. R08-Q — INTx counter lifetime and publisher contract audit — 2026-12-24

- Audited the eight INTx counter fields, all mutation sites, publisher call
  sites, and `stop()` / `free()` teardown paths.
- The counters are per-`Ath10kPCIDevice` `UInt32` members initialized to zero;
  the current source contains atomic increment sites but no explicit reset
  assignments. This is a source observation, not a documented identity or
  lifecycle guarantee.
- The publisher exports each counter independently as a 32-bit IORegistry
  property. There is no producer-side sequence/bracketing protocol or atomic
  multi-property snapshot.
- Reaffirmed that provider registry identity, object generation, counter reset
  epoch, and snapshot consistency are separate contracts and must not be
  conflated.
- Added `docs/R08-Q-INTX-COUNTER-LIFETIME-AND-PUBLISHER-AUDIT.md` with the
  source findings, conservative contract decision, and prerequisites for any
  future producer implementation.
- Added an analyzer regression fixture proving that an unchanged
  `Ath10kPMDriverGeneration` provider ID cannot substitute for the absent
  `Ath10kDiagnosticGeneration` object identity.
- Validation after this regression guard: focused INTx pytest **40 passed**;
  full pytest **319 passed + 26 subtests**; unittest discovery **291 tests OK**.
- No production Kext C++ changed. No Mac build is required for this
  documentation-only audit. No target hardware behavior is inferred.


## 24. R08-R — INTx atomic access and reset audit — 2026-12-24

- Audited all INTx counter declarations, atomic increment sites, ordinary
  publisher reads, publisher call sites, and reset assignments.
- The eight INTx-specific counters are incremented in `runtimeIRQFilter()`
  while `_runtimeIRQLock` is held; no explicit reset assignment was found.
  They remain 32-bit per-object observations and can wrap.
- `publishWMIRuntimeProperties()` reads the counters through ordinary
  `volatile UInt32` loads and publishes each property independently. The
  publisher does not take `_runtimeIRQLock`; interrupt-context increments can
  overlap the read/publication sequence. `volatile` is not an atomic-load or
  snapshot protocol.
- Separated `_irqObservedCount` from the eight INTx-specific counters: it has
  two increment paths and an explicit reset in `prepareIRQParity()`, before
  IRQ registration in that preparation flow.
- Recorded the `UInt32` storage / `SInt32` OSAtomic pointer cast as an API
  contract requiring SDK verification, without asserting an unproven runtime
  defect.
- Added `docs/R08-R-INTX-ATOMIC-READ-RESET-AUDIT.md`; no production Kext C++
  changed. This increment is source/documentation-only; no Mac build is
  required and no target runtime behavior is claimed.

## 25. R08-S — OSAtomic SDK contract audit — 2026-12-24

- Inspected the vendored `MacKernelSDK/Headers/libkern/OSAtomic.h` and
  `machine/atomic.h`, plus the repository's SDK provenance and current INTx
  access sites.
- Confirmed the vendored `OSIncrementAtomic` declaration is
  `SInt32(volatile SInt32 *)`; its header documents a 4-byte-aligned atomic
  increment returning the prior value. The header does not define signed
  overflow behavior or resolve the existing `UInt32` storage / `SInt32 *`
  reinterpret-cast contract.
- Identified `OSAddAtomic(0, address)` as a possible atomic read-modify-write
  candidate because `OSAddAtomic` returns the pre-add value, but did not
  approve it as a load primitive: zero-add semantics are not separately
  documented, it retains the signed pointer contract, and the header says
  current implementations contain no memory barriers.
- Confirmed `os_atomic_load(p, m)` exists as a C11 atomic wrapper in
  `machine/atomic.h`; the current `volatile UInt32` fields cannot safely be
  treated as C11 atomic objects merely by casting their pointers.
- Added `docs/R08-S-OSATOMIC-SDK-CONTRACT-AUDIT.md` with provenance, API
  findings, candidate assessment, and target-Mac verification gates.
- No production Kext C++ changed; no target-Mac build is required for this
  documentation-only increment. No target SDK resolution, Kext build/load,
  concurrency stress, or hardware validation is claimed.

## 26. R08-T — Target-Mac atomic SDK probe — 2026-12-24

- Added `scripts/verify-osatomic-sdk.sh`, a target-macOS-only syntax probe
  using the repository Makefile's Kext-relevant compiler flags and header
  search order. It captures `clang -H` traces for the selected `OSAtomic.h`
  and `machine/atomic.h`, plus Xcode/SDK/Clang environment metadata.
- Kept the legacy OSAtomic and C11 atomic probes separate: the former checks
  `OSIncrementAtomic` / `OSAddAtomic(0, ...)` with `SInt32`; the latter checks
  `os_atomic_load` only on a genuine `atomic_uint`. No cast of existing
  `volatile UInt32` counters is proposed.
- Added host-side static regression tests for flags, fail-closed behavior,
  header trace capture, and explicit separation of atomic object models.
- A successful probe will prove compile-time acceptance and header selection
  only. It will not prove runtime wrap semantics, zero-add load semantics,
  mixed atomic-family interoperability, lost-update behavior, snapshot
  coherence, interrupt latency, or hardware behavior.
- No production Kext C++ changed. Target Mac command:
  `bash scripts/verify-osatomic-sdk.sh`. This is syntax-only; no `make kext`
  is required for the probe. The target result is a required gate before
  choosing any production counter-access strategy.

## 27. R08-U — INTx counter access matrix and strategy decision — 2026-12-24

- Revalidated the eight INTx-only fields against production declarations,
  writes, reads, reset sites, and IORegistry property publication.
- Confirmed each field has one production increment site in
  `runtimeIRQFilter()`. The filter holds `_runtimeIRQLock` across its counter
  decision paths, serializing filter writers; the publisher does not acquire
  that lock and exports the eight values through independent `setProperty`
  calls.
- Recorded the four publisher call-path families: runtime IRQ startup, WMI
  maintenance, diagnostic publication, and power-event handling. These do not
  establish exclusion against the interrupt filter.
- Kept `_irqObservedCount` separate: it has interrupt-handler and runtime
  filter increment sites plus a reset in `prepareIRQParity()`.
- Reviewed strategy candidates: ordinary volatile diagnostics, legacy
  `OSAddAtomic(0)` reads, signed storage, C11 atomic objects, lock-protected
  batch copy, publication sequence, and per-CPU counters. No production
  strategy is approved by this source-only increment.
- Correctly classified the uploaded R08-T target probe: the script's
  `set -e` ordering and generated traces show the OSAtomic translation unit
  compiled successfully before the C11 translation unit failed on missing
  vendored dependency `i386/smp.h`. The overall `probe_exit=1` is the C11
  failure; this does not prove OSAtomic runtime wrap/read semantics.
- Added `docs/R08-U-INTX-COUNTER-ACCESS-MATRIX-AND-DECISION.md` and focused
  source-contract regression tests. No production Kext C++ changed.
- Validation required: focused test, full pytest/unittest, Python and shell
  syntax checks, 16 KiB stack check, complete source ZIP, patch, report, and
  SHA-256. No target Mac `make kext` is required for this documentation/test
  increment.

## 28. R08-V — INTx snapshot locking and publisher-context audit — 2026-12-24

- Traced all `publishWMIRuntimeProperties()` call paths through deferred
  startup, WMI runtime start/maintenance/stop, and power-state work-loop
  dispatch. The deferred-startup call occurs before IRQ-lock allocation; the
  other paths are serialized by the WMI work loop while the IRQ lock remains
  alive.
- Confirmed `releaseWMIRuntime()` disarms and removes/releases the IRQ event
  source before freeing `_runtimeIRQLock`; no publisher call after lock free
  was found.
- Audited lock order: `runtimeIRQFilter()` takes `_runtimeIRQLock`, then its
  register access hook may take `_runtimeWakeLock`. The publisher takes only
  `_runtimeIRQLock`, releases it before registry operations, and does not
  acquire the wake lock or MMIO under that lock. No reverse nested wake-lock
  to IRQ-lock order was found in the audited source.
- Updated `publishWMIRuntimeProperties()` to copy all eight INTx counters
  under one `_runtimeIRQLock` acquisition and release the lock before
  `setProperty()`. The no-lock branch is limited to pre-IRQ startup, before
  the filter can run. The eight registry properties remain individually
  published and are not an atomic IORegistry transaction.
- Added `docs/R08-V-INTX-SNAPSHOT-LOCKING-AND-PUBLISHER-CONTEXT.md` and
  expanded the R08-U source-contract test for lock-bounded snapshot reads.
- This changes production Kext C++ in `src/kext/Ath10kPCIDevice.cpp`.
  Host-side tests do not validate target lock scheduling or interrupt
  latency. Target Mac `make kext` and symbol checking are now required before
  this increment can be considered build-validated; runtime latency and
  hardware tests remain separate gates.

## 29. R08-W — INTx publisher lock contention and freshness review — 2026-12-24

- Reviewed the vendored `IOLocks.h` contract for `IOSimpleLockLock`,
  `IOSimpleLockTryLock`, `IOSimpleLockLockDisableInterrupt`, and interrupt
  state restoration.
- Identified the R08-V publisher-side latency risk: it may spin with local
  interrupts disabled while `runtimeIRQFilter()` holds `_runtimeIRQLock`
  across register access, wake-lock interaction, and posted-write readback.
- Confirmed that R08-V improves source-side eight-counter coherence but does
  not make IORegistry's eight separate property updates atomic, and has no
  target-Mac contention or interrupt-off measurement yet.
- Evaluated non-blocking try-lock refresh, a dedicated counter lock, atomic
  reads/C11, per-CPU counters, and sequence protocols. A try-lock experiment
  would require exact interrupt-state restoration and an explicit stale-snapshot
  policy; a validity/sequence property must not be mistaken for an atomic
  multi-property transaction.
- Decision: retain R08-V pending target build and measurement; do not make
  another production synchronization change without evidence. If contention
  is material, prototype a fail-closed try-lock refresh that retains the last
  complete snapshot and exposes freshness explicitly.
- Added `docs/R08-W-INTX-PUBLISHER-LOCK-CONTENTION-REVIEW.md`. No production
  Kext C++ changed in R08-W; no target build is required for this review.


## 30. R08-X — INTx capture freshness and consumer contract audit — 2026-12-24

- Traced the actual capture allowlist and analyzer metadata gates. Found that
  `analyze-intx.py` already understands driver generation, counter epoch, and
  before/after snapshot sequence, but `capture-intx.py` discarded all four
  properties even if a producer supplied them.
- Added the four optional continuity/publication metadata keys to the strict
  capture allowlist. They remain optional; the current production Kext still
  does not publish them, so no new identity or snapshot validity is claimed.
- Added regression tests for metadata pass-through and compatibility with
  legacy producers that omit these fields.
- Confirmed analyzer recomputes deltas from raw values and applies identity,
  epoch, and sequence gates. Capture-side modular deltas are convenience
  fields only and are not authoritative aggregate totals.
- Reaffirmed that sequence bracketing can detect a torn publication window
  only when a serialized producer protocol exists; it cannot make independent
  source counters a single-instant snapshot.
- No production Kext C++ changed. No target `make kext` is required.

---

## 2026-12-29 QCA9377 performance/reliability audit consolidation

The complete Chinese traceable issue checklist, source locations, confirmed vs.
unverified findings, implementation subtasks and regression gates are maintained
in [`ATH10K-QCA9377-完整问题清单与实施计划.md`](ATH10K-QCA9377-完整问题清单与实施计划.md).
The concise English workstream plan is
[`ATH10K-QCA9377-PERFORMANCE-PLAN.md`](ATH10K-QCA9377-PERFORMANCE-PLAN.md).
This is documentation-only; listed work remains not started and source behavior,
Makefile flags and tests have not been changed by this plan update.
