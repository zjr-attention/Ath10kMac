# Reference full-chain source comparison — 2026-12-26

## Reference identity and hardware evidence

- Reference archive: `参考源码包.zip`
- Reference archive SHA256: `ae75d22cf3e8a2c5e610e00a39cecfcd22b560df7f7a0f7723b462ff632e4cbb`
- Reference README reports hardware validation on Samsung NP800G5M-X06CN, QCA9377 `168c:0042`, subsystem `144d:4133`, hw1.1, firmware `WLAN.TF.2.1-00021-QCARMSWP-1`, macOS 15.7.5. Reported validation includes 2.4/5 GHz scan, WPA2-Personal association, DHCP and bidirectional traffic.
- The active R10 tree carries the same QCA9377 `board-2.bin` SHA256 `0fdcc7838f478da81704de88f7b33e28862110c6d5decf7818543f8e37e6cd98` and firmware-6.bin SHA256 `8f8b002fccfe81d42238f27dd1f56d189604f180bd4772c7c8e75ae1fef16f01`.

## Compared paths

The following hardware-facing logic is materially the same in the reference and R10:

1. Six-stage HTT RX setup frame construction, including RX ring configuration, ring size, buffer size, posted count and descriptor offsets (`Ath10kRxSetup.hpp`).
2. Runtime CE1/CE2 destination-ring drain, HTC endpoint selection and dispatch to `parseHTTSetup` versus `parseWMIInitResponse` (`drainWMIRuntime` in `Ath10kPCIDevice.cpp`).
3. HTT VERSION_CONF / RX_IND / RX_PADDR_IND wire layouts and ownership validation (`parseHTTSetup` in `Ath10kRxSetup.hpp`).
4. WMI VDEV_CREATE CE3 submission, TX-consumption and credit-return checks (`serviceWMIVdevCreate`). The `transport-complete-no-create-response` terminal status is intentional in both trees; it is not proof of semantic VDEV creation.
5. Firmware and board calibration payloads for the validated QCA9377 hw1.1 profile.
6. The Ethernet RX delivery implementation is structurally the same. R10 moved it to `src/network/ethernet/Ath10kNetwork.cpp` and placed enable/link/queue ownership behind `EthernetAdapter`; the packet acceptance, EAPOL, multicast and `inputPacket` path remains present.

## Deliberate R10 differences retained

R10 contains additional correctness protections not present in the reference snapshot:

- HTT completion processing stages packet delivery and defragmentation state until DMA refill, ring writeback and host-index publication succeed. This prevents duplicate packet delivery when a completion is retried after a refill failure.
- Peer identity generations invalidate queued completions and fragment state across peer unmap/remap.
- RX scratch, queued plaintext and descriptors are wiped on abort/reset paths.
- Runtime MMIO access distinguishes granted, deferred, denied and fault outcomes; transient wake contention is not collapsed into a fatal MMIO failure.

These changes are not reverted merely to make R10 textually resemble the reference. In particular, the current hardware evidence reports zero HTT RX indications, so changes below the HTT parser (defragmentation, security acceptance or Ethernet `inputPacket`) cannot explain the first missing indication.

## Additional CE-specific HTT evidence in this revision

`WMIRuntimeState` now retains aggregate and per-CE HTT frame/reject counters, plus the last HTT frame's CE, endpoint, byte length, payload length and message type. The values are published as:

- `Ath10kHTTRuntimeFramesCE1`, `Ath10kHTTRuntimeFramesCE2`
- `Ath10kHTTRuntimeRejectedCE1`, `Ath10kHTTRuntimeRejectedCE2`
- `Ath10kHTTRuntimeLastCE`, `Ath10kHTTRuntimeLastEndpoint`
- `Ath10kHTTRuntimeLastBytes`, `Ath10kHTTRuntimeLastPayloadBytes`

This is specifically intended to separate: (a) no CE1 delivery, (b) CE1 delivery on an unexpected HTC endpoint, (c) HTT frames reaching the parser but being rejected, and (d) accepted HTT control messages with no RX_IND. It is observational only and does not change routing or DMA ownership.

## Validation limits

The Python regression suite passes 308 tests. The full host C++ suite did not complete within the execution limit in this environment; the targeted WMI runtime C++ test compile also exceeded the available execution window. Native macOS Kernel SDK kext compilation and hardware validation must be performed on the target Mac.
