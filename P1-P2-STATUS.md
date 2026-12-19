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
| DFS | Regulatory/channel filtering exists, but radar/CAC behavior has not been demonstrated by the current code/test set. Do not treat DFS as production-validated; complete event-path review and hardware testing before claiming support. |
| Connection failure classification | Tightened: only the explicit `handshake-rejected` reason-15 fingerprint or the supplicant's explicit initial invalid-MIC diagnosis can trigger the saved-password prompt. Generic WPA2 handshake timeout, transport failure, AP rejection and later MIC/rekey failures no longer imply a wrong password. |
| Runtime diagnostics | Existing PM trace, runtime stop reason, connection-stage and health counters remain in place. A unified exportable diagnostic bundle is not yet implemented. |
| Hidden SSID | Still unsupported. The BSS parser deliberately drops hidden entries; the connection-side hidden-SSID state alone is insufficient to expose a safe, selectable hidden-network workflow. |

## Changes in this remediation pass

- `app/Main.mm`: added an explicit credential-failure classifier so unrelated pre-authorization failures do not prompt users to replace a saved password.
- `app/en.lproj/Localizable.strings` and `app/zh-Hans.lproj/Localizable.strings`: localized the reason-15 handshake rejection.
- `tests/test_app_contract.py`: added a regression requiring explicit credential evidence before showing the password prompt.
- `scripts/run-tests.sh`: generate `build/Ath10kPayload.hpp` before dependent host tests and add `build/` to include paths consistently. This fixes the earlier `Ath10kPayload.hpp` not found failures in both the PLL-memory and regulatory/WMI test groups.

## Validation boundary

Python contract suite and selected C++ host regressions are run in the current Linux environment with ASan/UBSan where applicable. Xcode/macOS build, IOUserClient cross-process runtime checks, real PCI DMA/IRQ fault injection, DFS radar behavior, and repeated hardware sleep/wake cycles require the target macOS/QCA9377 machine.
