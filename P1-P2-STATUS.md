# Ath10kMac P1/P2 remediation status

This file distinguishes host-side regression coverage from real-device validation.
A passing host test does not prove the corresponding PCI/DMA/IRQ behavior on QCA9377 hardware.

## P1: security and lifecycle

| Item | Existing regression coverage | Status |
| --- | --- | --- |
| Pairwise/Group Rekey transaction and replay state | `test_security.cpp`, `test_connection.cpp`, `test_network_rx.cpp` | Host coverage present; hardware stress pending |
| RX replay/reorder/fragment and EAPOL trust boundary | `test_rx_pipeline.cpp`, `test_network_rx.cpp`, `test_rx_security_diagnostics.cpp` | Host coverage present; hardware stress pending |
| DMA ownership/quarantine and synchronization failures | `test_dma_policy.cpp`, `test_dma_radio.cpp`, `test_power.cpp` | Host coverage present; fault-injection on real PCI hardware pending |
| IRQ/worker stop, mask/unmask and deferred handoff | `test_runtime_irq.cpp`, `test_irq_fallback.cpp`, `test_target_init_irq.cpp` | Host coverage present; repeated sleep/rematch stress pending |
| IOUserClient bounds, authorization and ownership | `test_control.cpp`, `test-user-access.py`, `test_kernel_stack.py` | Host coverage present; cross-process runtime testing on macOS pending |

## P2: stability and diagnostics

| Item | Work/status |
| --- | --- |
| Sleep/wake lifecycle | Existing power/wake state-machine tests cover notification order, cancellation, duplicate events, quarantine and wake recovery. Real-device repeated-cycle validation remains pending. WoWLAN remains unsupported by design. |
| DFS | Disabled by default in both shipped personalities and `configure-regulatory.py`; explicit `--station-dfs` opt-in remains available. Radar/CAC behavior has not been demonstrated by the current code/test set. |
| Connection failure classification | Tightened: only the explicit `handshake-rejected` reason-15 fingerprint or the supplicant's explicit initial invalid-MIC diagnosis can trigger the saved-password prompt. Generic WPA2 handshake timeout, transport failure, AP rejection and later MIC/rekey failures no longer imply a wrong password. |
| Runtime diagnostics | Existing PM trace, runtime stop reason, connection-stage and health counters remain in place. A unified exportable diagnostic bundle is not yet implemented. |
| Hidden SSID | Still unsupported. The BSS parser deliberately drops hidden entries; the connection-side hidden-SSID state alone is insufficient to expose a safe, selectable hidden-network workflow. |

## Changes in this remediation pass

- `src/kext/Ath10kUserClient.cpp`: keep the exclusive control-port reservation until the WorkLoop has completed the closing client's ownership cleanup; log an unexpected cleanup return before releasing the reservation.
- `templates/Ath10kMac.kext/Contents/Info.plist` and `scripts/configure-regulatory.py`: disable station DFS by default; add explicit `--station-dfs` opt-in while retaining `--no-station-dfs` compatibility.
- `scripts/run-maintenance-tests.sh`: generate the payload header and include `build/` before dependent C++ test builds, matching the full regression runner.
- `Ath10kControlAdminOnly` is captured on each UserClient before initialization and rechecked by both `initWithTask` and every `externalMethod`; the regression covers local-user rejection and administrator-only acceptance. The shipped menu-bar App remains on the local-user policy because it has no privileged helper. This is not an app-signature allowlist; protecting against arbitrary same-user executables still requires a separately designed privileged broker/helper.
- `app/Main.mm`: added an explicit credential-failure classifier so unrelated pre-authorization failures do not prompt users to replace a saved password.
- `app/en.lproj/Localizable.strings` and `app/zh-Hans.lproj/Localizable.strings`: localized the reason-15 handshake rejection.
- `tests/test_app_contract.py`: added a regression requiring explicit credential evidence before showing the password prompt.
- `scripts/run-tests.sh`: generate `build/Ath10kPayload.hpp` before dependent host tests and add `build/` to include paths consistently. This fixes the earlier `Ath10kPayload.hpp` not found failures in both the PLL-memory and regulatory/WMI test groups.

## Validation boundary

Python contract suite and selected C++ host regressions are run in the current Linux environment with ASan/UBSan where applicable. Xcode/macOS build, IOUserClient cross-process runtime checks, real PCI DMA/IRQ fault injection, DFS radar behavior, and repeated hardware sleep/wake cycles require the target macOS/QCA9377 machine.
