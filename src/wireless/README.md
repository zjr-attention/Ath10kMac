# Wireless (staged)

This directory contains the incrementally extracted, host-testable shared
Station Engine policies for scan/connect admission, BSS identity matching,
and HT/VHT capability negotiation. The live connection state, WMI operations,
regulatory/channel checks, association side effects, and commit remain in
`src/kext/Ath10kConnection.hpp` until their field ownership and WorkLoop/gate
rules can be separated without changing behavior. This is a staged extraction,
not yet a complete independent station state machine.

## First extracted seam: request admission

`Ath10kStationEngine.hpp` contains the host-testable admission policy used by
`Ath10kUserClient::controlAction()` for Connect and secure-session operations.
It classifies radio block, existing session ownership, network disablement,
scan failure, scan preemption/pending state, and the final ready state. The
control layer still owns IOKit return codes, the control-client lease, scan
cancellation side effects, BSS validation/commit, and publication. This is
intentionally the first narrow extraction, not a claim that the station state
machine or WMI scan/association transport has moved out of the PCI device.


## Scan and connect request policy extraction

`Ath10kStationEngine.hpp` now owns the side-effect-free admission ordering for
normal/quick scans and validates the compact Connect request envelope before
the control layer constructs the hardware-specific `BSSSelection`. The control
layer still owns scan generation/cache mutation, regulatory-country parsing,
WMI scan execution/cancellation, BSS cache lookup, PHY negotiation, and the
transactional commit into `ConnectionState`. Those operations remain close to
the hardware and connection data types until their dependencies can be split
without duplicating validation rules.


The scan admission policy preserves the control API's prior rejection order:
network disabled, quick-scan precondition, RF kill, then runtime busy. Connect
request-envelope validation is also centralized here; malformed payloads are
rejected before any BSS candidate or connection state is mutated.


## BSS identity matching extraction

`Ath10kStationEngine.hpp` now owns the side-effect-free identity match between a
requested BSSID/SSID and a cached BSS, including explicitly allowed hidden-SSID
matching and unicast/nonzero BSSID validation. `validateBSSSelection()` uses this
shared matcher before applying security, infrastructure, channel/DFS, legacy-rate,
PHY capability and power checks. Those checks and the transactional commit remain
in `Ath10kConnection.hpp`; no security or regulatory rule was duplicated or moved
in this stage.

## VHT MCS policy extraction

`VHTMCSMapPolicy` now owns the pure VHT MCS-map rules used by association
negotiation and peer-rate updates: two-bit per-NSS field decoding, local/peer
map intersection, legacy zero Basic-MCS-map handling, required-NSS calculation,
and Basic-MCS validation. `Ath10kConnection.hpp` delegates these calculations
to the shared policy while retaining firmware capability inputs, RF-chain
limits, channel/DFS validation, width selection, and the transactional
`ConnectionState` commit. The connection layer also retains the existing
`phyReason` diagnostics and their first-failure ordering. This is a policy
extraction, not yet a move of the complete HT/VHT negotiation state machine.

### PHY policy extraction (current stage)

`HTMCSMapPolicy` now owns HT Basic-MCS validation and common HT-rate extraction.
`PHYCapabilityPolicy` owns width-independent Short-GI intersections and the
negotiated 20/40/80 MHz capability ceiling. The connection transaction still
owns firmware capability gating, RF-chain limits, regulatory/DFS channel
validation, VHT operation parsing, and final association commit. These inputs
must remain authoritative; the shared policy must not infer channel legality
or hardware capability on its own.


## Legacy rate policy extraction

`LegacyRatePolicy` centralizes the supported legacy-rate set and the distinction
between unsupported optional rates (ignored) and unsupported basic rates
(rejected). Both initial BSS candidate validation and association-response IE
validation use the same classifier. The connection layer retains IE framing,
per-band selection from the validated operating channel, error reporting, and
association state transitions. This avoids two subtly different rate filters
while keeping channel/regulatory decisions outside the shared policy.


## RSN compatibility boundary

`Ath10kSecurity.hpp` remains the single bounded RSN IE parser and exposes an
`RSNCapabilities` summary through `inspectWPA2()`. `RSNCompatibilityPolicy`
in this Station Engine consumes only that parsed summary to decide whether a
BSS is compatible with the driver's current WPA2-Personal profile (CCMP
pairwise, PSK AKM, CCMP/TKIP group, and no required PMF, PeerKey, or extended
key ID). The supplicant, EAPOL processing, MIC verification, firmware key
installation, and kernel-controlled data-port authorization remain in the
existing security execution path; this policy does not handle key material.


## BSS selection transaction boundary

`BSSSelectionTransaction::validateAndCommit()` now expresses the shared
validate-before-commit contract without importing IOKit or connection-layer
types into Station Engine. `selectOpenBSS()` prepares a private `BSSSelection`
snapshot, lets the existing ordered validator refine that snapshot, and invokes
`commitBSSSelection()` only after validation returns success. A rejection leaves
the live `ConnectionState` untouched. Validation ordering and error strings are
intentionally retained in `Ath10kConnection.hpp`; this stage formalizes the
transaction boundary rather than moving regulatory, PHY, or power execution
logic into a new subsystem.


### BSS channel eligibility policy

`BSSChannelPolicy` centralizes the selected-BSS channel decision while the
connection layer remains responsible for querying the regulatory/channel
database. It preserves the existing rejection precedence: unsupported primary
or receive channel, band mismatch, then unsupported DFS requirement. It does
not infer regulatory permissions or replace the authoritative channel helpers.


### BSS power-limit policy

`BSSPowerPolicy` owns the final arithmetic for applying the AP Country IE
maximum and Power Constraint to the host regulatory maximum and configured
host ceiling. Regulatory database lookup and AP Country IE parsing remain in
the connection/regulatory layer; inputs and outputs retain the driver's
half-dBm units. This extraction does not alter runtime power programming.


### Typed BSS selection result

`BSSSelectionResult` now carries a platform-neutral error category together
with the exact legacy diagnostic string. The selected-BSS validator returns
this result, and the transaction commits its staged candidate only when
`result.succeeded()` is true. The control client branches on the typed success
state while continuing to publish the unchanged diagnostic text. This is a
compatibility bridge: existing logs and external control behavior retain their
reason strings, while future adapters can consume stable error categories
without parsing text.

`selectOpenBSSResult()` exposes the typed result to new adapter code. The
existing `selectOpenBSS()` string-returning wrapper remains available for the
Ethernet integration and older tests until those call sites are migrated.


### BSS candidate lookup boundary

`BSSSelectionEngine::findCandidateIndex()` performs identity matching over a
caller-owned bounded range. The adapter supplies a projection callback that
converts one hardware cache record into the value-only `BSSCandidateSnapshot`
(BSSID, SSID, length, and hidden flag). The engine never names or reads WMI types,
and it returns the original record index so the adapter can continue using the
full record without copying its large IE buffers. Projection is performed one
entry at a time; no array of snapshots is allocated on the kernel stack.
First-match semantics, including hidden-SSID opt-in, are preserved. Security,
regulatory, PHY negotiation, and commit side effects remain in the existing
connection validation/execution layer.


### BSS basic snapshot policy

`BSSBasicSnapshot` carries only the selected record's capability bits, beacon
interval, advertised/receive channel, rate count, and rate-validity flag. The
`BSSBasicPolicy` preserves infrastructure and mandatory basic-information
checks and their existing precedence. IE buffers, RSN payloads, PHY elements,
and WMI cache ownership remain in the hardware adapter; no full BSS record is
copied into Station Engine.
### BSS security snapshot boundary

The shared security parser (`AthSecurity::inspectWPA2`) remains authoritative for
RSN IE byte parsing and bounds validation. Hardware-facing code projects its
result into `BSSSecuritySnapshot`; Station Engine consumes only that value-only
summary through `RSNCompatibilityPolicy`. Raw IE storage, EAPOL, MIC/replay
validation, PTK/GTK installation, and controlled-port authorization remain
outside Station Engine.


### PHY snapshot boundary

`BSSPHYSnapshot` is the bounded, platform-neutral input to HT/VHT negotiation.
The WMI adapter projects the fixed-size HT/VHT capability and operation fields
and the WMM-presence bit from `WMIBSS`; negotiation consumes only that snapshot.
The original WMI record remains the owner of its IE storage, while the snapshot
contains copied value bytes and no pointers. This is an extraction boundary, not
a rewrite of HT/VHT negotiation semantics or regulatory channel validation.
### PHY negotiation result boundary

HT/VHT negotiation now returns a fixed-size `BSSPHYNegotiationResult` value
without mutating `ConnectionState`. The connection adapter applies that result
through `applyPHYNegotiationResult()` only after the calculation returns. The
result carries negotiated HT rates, VHT maps, NSS, width, center channel, local
and peer capabilities, Short GI, and the diagnostic reason. Association-response
validation still performs its existing post-negotiation intersection and channel
consistency checks; this extraction does not move firmware or channel-programming
side effects into Station Engine.



### Local VHT map construction

`VHTMCSMapPolicy::localMap()` now builds the local per-NSS VHT MCS map from
a validated stream count and the hardware-selected MCS ceiling. The connection
layer supplies those authoritative limits and retains firmware gating, channel
selection, peer-map validation, and state application. Invalid policy inputs
produce an all-unsupported map; no hardware or regulatory facts are inferred
by the Station Engine.

### HT capability projection

`HTCapabilityPolicy` owns the pure mapping from firmware feature flags and the
adapter-selected maximum width to the station's advertised HT capability bits.
It also centralizes the peer capability mask and width-specific Short GI
intersection. Firmware availability, RF-chain limits, channel eligibility,
and the decision to enable HT remain inputs or decisions in the connection
adapter; the policy does not access hardware or regulatory services.

### HT stream ceiling selection

`HTMCSMapPolicy::negotiatedStreams()` now resolves the local HT stream ceiling
from RF-chain count and the adapter's maximum NSS, then applies the peer TX
stream count only when its HT TX-Info SMPS field is `disabled`. Other SMPS modes
do not erase advertised AP MCS capability; the existing post-association TX
restriction remains in the connection path. The legacy one-stream fallback
for a zero RF-chain report is preserved. Hardware limits remain caller inputs.

### VHT negotiated NSS selection

`VHTMCSMapPolicy::negotiatedNSS()` derives the final spatial-stream count from
the negotiated common MCS map, bounded by the caller-provided local stream
ceiling. It preserves the historical one-stream fallback when no stream is
marked supported; firmware and RF-chain limits remain owned by the adapter.

### Association-response capability requirements

`AssociationResponsePolicy` owns the requirement check for the Association
Response's HT, QoS (WMM or EDCA), and conditionally required VHT confirmation.
The adapter remains responsible for parsing and validating IE byte layouts,
then passes presence booleans into the policy. Existing diagnostic mapping and
failure-stage behavior remain adapter-owned.

### Association-response PHY constraint policy

`AssociationPHYPolicy` now owns the pure post-negotiation constraint step for an
Association Response. It intersects the response-derived HT rate list and VHT
RX/TX maps with the exact capabilities previously offered to the AP, derives
NSS from the constrained result, and reports channel-definition expansion
before general capability loss to preserve the existing failure precedence.
The connection adapter supplies value-only inputs, maps the typed result to the
existing diagnostic strings, and applies the constrained PHY result only after
validation. IE parsing, channel/DFS eligibility, VDEV programming, and state
transition side effects remain in the adapter.

### Association response snapshot commit boundary

Association Response IE-derived rate, HT, VHT, and operation fields are now
applied to a local `WMIBSS` staging copy. The connection adapter projects and
negotiates PHY capabilities from that staged value, then commits the BSS copy
only after the typed Association PHY policy accepts the narrowed capability
set. Malformed or capability-expanding responses therefore cannot partially
replace the selected BSS capability snapshot. WMM/EDCA and later connection
state updates retain their existing adapter-side ownership and ordering.

### Association transaction acceptance

`AssociationTransaction` combines the parsed HT/QoS/VHT response requirement
result with the constrained PHY result into one typed acceptance decision. It
preserves the legacy precedence of missing required response capabilities
before channel-definition expansion and general PHY capability loss. The
connection adapter still owns IE parsing, diagnostics, failure-stage changes,
application of the validated PHY result, and the final staged BSS/state commit.


### Association response snapshot

`AssociationResponseSnapshot` is the platform-neutral transaction input. RSN compatibility is evaluated by `RSNCompatibilityPolicy::associationAccepted()` inside the transaction using the secured-session requirement, RSN presence, and parsed `BSSSecuritySnapshot`; the adapter only parses the IE and projects its bounded fields. The
connection adapter still parses raw information elements and rejects malformed
IE encodings; it projects the validated Legacy Rate, RSN, QoS/EDCA, operating
mode, required-IE, and constrained-PHY outcomes into the snapshot.
`AssociationTransaction::validate(snapshot)` then owns the final typed
acceptance decision. This is an incremental boundary: byte parsing and the
current early-rejection paths have not yet moved out of the adapter.

### Association-response Legacy Rate filtering

`LegacyRatePolicy::filter()` now owns filtering of the combined Supported Rates
and Extended Supported Rates values in an Association Response. Unsupported
optional rates are discarded, while an unsupported basic rate rejects the
whole rate set with a typed result. The adapter retains IE framing, duplicate
IE detection, the existing empty-list rule, and legacy error/log mapping; it
passes the bounded raw rate list to Station Engine and stages only the filtered
accepted rates. This is distinct from full RSN/QoS transaction extraction,
which remains incremental and adapter-owned.

### Association-response EDCA validation

`AssociationQoSSnapshot` carries the normalized four-access-category EDCA
parameters copied from a parsed WMM or EDCA IE. `AssociationQoSPolicy` checks
the ACI-to-slot mapping, reserved bit, nonzero AIFSN, and ECWmin/ECWmax
ordering before `AssociationTransaction` accepts the response. IE framing,
WMM vendor identification, and byte extraction remain in the adapter; the
policy does not reinterpret TXOP values or alter the existing EDCA commit path.
The former always-true `qosParametersAccepted` placeholder is removed.


### Association Operating Mode

`AssociationOperatingModePolicy` owns the normalized VHT Operating Mode
Notification interpretation used by Association Response validation and by
the existing peer-operating-mode update path. It preserves the legacy behavior
for non-VHT peers and reserved-bit notifications, clamps peer receive NSS to
the negotiated NSS, and maps width codes to the driver's supported 20/40/80 MHz
peer-width representation. The adapter remains responsible for IE framing and
for applying the resulting peer constraints to runtime state.

Association transaction results carry the already validated operating-mode
projection. The adapter applies that projection after the BSS/PHY validation
commit instead of re-evaluating the raw notification during the association
response path; runtime Operating Mode action frames continue to use the same
policy entry point.


### Association fixed-header admission

`AssociationAdmissionPolicy` validates the fixed Association Response status and
AID fields before the adapter walks variable-length IEs. It masks the two flag
bits from the received AID, preserves status-code rejection precedence, and
accepts only AIDs 1 through 2007. The adapter remains responsible for frame
length checks, state/error reporting, and committing the accepted AID after the
remaining response validation succeeds.
