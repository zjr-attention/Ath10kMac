# R08-J — SEC_IND / WMI command cross-CE ordering audit

## Scope and result

This revision audits whether the current CE receive drain or the WMI command
path provides a usable ordering barrier for a new PTK/GTK install relative to
an older HTT `SEC_IND`. No production C++ behavior is changed: the available
host and source evidence does not establish a firmware cross-CE ordering
contract, so adding a host-only generation or an unproven drain barrier would
create false confidence.

## Observed host transport topology

The QCA6174/QCA9377 host CE table in `src/kext/Ath10kCE.hpp` assigns:

- CE1 destination: `HTT+HTC T2H` (HTT receive endpoint, including parsed
  `SEC_IND` messages);
- CE2 destination: `WMI T2H` (WMI event / response receive endpoint);
- CE3 source: `WMI H2T` (host WMI commands, including `INSTALL_KEY`);
- CE4 source: `HTT H2T` (network data / management transmit).

`buildSecurityWMI()` builds WMI command `0x5009` for PTK/GTK install. The
connection worker submits that command through `submitNetworkCE(3, ...)`.
`SEC_IND` is parsed by `parseHTTSetup()` from the HTT endpoint and committed
immediately by `commitConnectionHTT()` after wire validation.

`drainWMIRuntime()` drains CE1 and CE2 as two independent destination rings.
It visits CE1 then CE2 in each pass, bounded by a shared 32-message budget.
This is a deterministic host polling order, not evidence that firmware generated
or delivered messages in that order. It does not attach a common sequence number
to messages from the two rings and does not establish a total order across them.

`serviceRuntime()` calls `drainWMIRuntime()` before `serviceConnection()`.
Therefore messages already visible in either receive ring at the beginning of
the poll are processed before the connection worker can submit a new key
command in that same pass. This is useful but is only a snapshot of currently
visible descriptors. Firmware may still produce or DMA an older HTT indication
after that drain and before/after the CE3 command doorbell; the host code has no
firmware queue-empty acknowledgement for CE1.

## Why existing command completion is not a SEC_IND barrier

For security phases 1 and 2, `serviceConnection()` waits for CE3 source
consumption / WMI credits and then for `securityAck`. CE3 source consumption
proves that the host command descriptor was consumed; it does not prove that
all prior HTT indications have been delivered or that a future CE1 indication
belongs to this command.

The explicit WMI Echo used in security phase 4 occurs after the key-install
phases. It is an association / RX barrier for that later phase, not a pre-key
barrier that can disambiguate a delayed same-peer, same-cipher `SEC_IND`.
Moreover, its reply is received on CE2 while `SEC_IND` is received on CE1; no
cross-CE ordering contract is encoded in the host implementation.

The runtime WorkLoop serializes host parsing and connection state changes, but
serialization cannot recover firmware event-generation order once messages
arrive on independent CE rings.

## Security consequence

The current `SEC_IND` wire record has peer/cipher/cast information but no host
`securityGeneration`, `rxKeyEpoch`, WMI command ID, CE transaction ID, or
operation token. A delayed old indication for the same still-mapped peer and
same cipher can therefore satisfy the current phase predicate after a new
command has been submitted. A local generation counter cannot distinguish it.

Do not:

- infer a cross-CE total order from the CE1-before-CE2 polling loop;
- treat CE3 source consumption or WMI credit return as an HTT queue flush;
- treat the post-install phase-4 Echo as a pre-install fence;
- synthesize a `SEC_IND` generation or token from peer ID, cipher, or phase;
- claim that an empty CE1 ring proves no older indication remains in firmware.

## Safe next evidence / design gate

A production change requires one of:

1. a documented firmware guarantee that `SEC_IND` is generated and delivered
   in a way that cannot cross a later key command for the same peer/cipher;
2. a firmware command that explicitly flushes / synchronizes the HTT indication
   path, with a documented completion relationship to CE1;
3. a documented correlation field in the indication;
4. device traces plus an implementable firmware-supported barrier that covers
   the actual CE1/CE2/CE3 paths.

Until then, preserve the existing fail-closed controlled-port rule: only the
current security state can authorize the port, and a `SEC_IND` alone never
opens the port. However, the current install acknowledgement remains an
unresolved correlation limitation, not a proven safe acknowledgement.

## Validation boundary

The added source-contract tests pin the CE mapping, WMI command route, HTT
indication route, receive-drain order, and the absence of a cross-CE sequence
or queue-flush primitive. They validate the host implementation's structure,
not firmware scheduling or PCIe delivery timing. No macOS Kext build/load or
physical QCA hardware test is claimed by this audit.
