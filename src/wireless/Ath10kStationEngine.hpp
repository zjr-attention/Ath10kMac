#pragma once

// Host-testable station admission policy. This header deliberately has no
// IOKit, Ethernet, WMI, or PCI dependencies: callers translate the decision
// into their own platform return codes and serialized side effects.
namespace Ath10kWireless {

enum class ScanAdmission {
    NetworkDisabled,
    QuickScanUnavailable,
    RadioBlocked,
    Busy,
    Ready
};

enum class ConnectAdmission {
    RadioBlocked,
    SessionBusy,
    NetworkDisabled,
    ScanFailed,
    ScanPending,
    Ready
};

// Platform-neutral, value-only identity snapshot. Hardware adapters translate
// their cache records into this shape; the engine never inspects WMI structures.
struct BSSCandidateSnapshot {
    unsigned char bssid[6] {};
    unsigned char ssid[32] {};
    unsigned char ssidLength = 0;
    bool hidden = false;
};

// Small, platform-neutral summary of the non-security BSS fields needed by
// selection. IE payloads remain in the hardware cache and are never copied.
struct BSSBasicSnapshot {
    unsigned short capabilities = 0;
    unsigned short beaconInterval = 0;
    unsigned char advertisedChannel = 0;
    unsigned int receiveChannel = 0;
    unsigned char rateCount = 0;
    bool ratesValid = false;
};

// Bounded PHY information projected from a hardware BSS record. Raw IE bytes
// are reduced to the fixed-size HT/VHT capability and operation payloads; the
// Station Engine does not know the source record type or its storage lifetime.
struct BSSPHYSnapshot {
    bool htPresent = false;
    bool htOperation = false;
    bool vhtPresent = false;
    bool vhtOperation = false;
    bool wmmPresent = false;
    unsigned char ht[26] {};
    unsigned char htOp[22] {};
    unsigned char vht[12] {};
    unsigned char vhtOp[5] {};
};

// Pure value output of PHY negotiation. The engine computes a complete result
// without mutating ConnectionState; the hardware-facing caller applies it only
// after the negotiation decision has finished.
struct BSSPHYNegotiationResult {
    bool htEnabled = false;
    bool vhtEnabled = false;
    unsigned char htRateCount = 0;
    unsigned short vhtMap = 0xffff;
    unsigned short vhtRxMap = 0xffff;
    unsigned short vhtTxMap = 0xffff;
    unsigned char nss = 1;
    unsigned char width = 20;
    unsigned char centerChannel = 0;
    unsigned short localHT = 0;
    unsigned short peerHT = 0;
    unsigned int localVHT = 0;
    unsigned int peerVHT = 0;
    bool shortGI = false;
    const char *phyReason = "ht-vht-disabled";
    unsigned char htRates[16] {};
};

struct BSSBasicPolicy {
    enum class Result { Supported, NotInfrastructure, MissingValidRates };

    static constexpr Result classify(const BSSBasicSnapshot &bss)
    {
        if (!(bss.capabilities & 1u) || (bss.capabilities & 2u))
            return Result::NotInfrastructure;
        if (!bss.beaconInterval || !bss.rateCount || !bss.ratesValid)
            return Result::MissingValidRates;
        return Result::Supported;
    }
};

struct BSSCandidateQuery {
    const unsigned char *bssid;
    const unsigned char *ssid;
    unsigned ssidLength;
    bool allowHiddenSSID;
};

inline bool matchesBSSCandidate(const BSSCandidateQuery &query,
                                const BSSCandidateSnapshot &candidate)
{
    if (!query.bssid || !query.ssid || query.ssidLength == 0 || query.ssidLength > 32)
        return false;
    unsigned nonzero = 0;
    for (unsigned i = 0; i < 6; ++i) {
        nonzero |= query.bssid[i];
        if (candidate.bssid[i] != query.bssid[i])
            return false;
    }
    if (!nonzero || (query.bssid[0] & 1u))
        return false;
    const bool hiddenMatch = query.allowHiddenSSID && candidate.hidden;
    if (!hiddenMatch && candidate.ssidLength != query.ssidLength)
        return false;
    if (hiddenMatch)
        return true;
    for (unsigned i = 0; i < query.ssidLength; ++i)
        if (candidate.ssid[i] != query.ssid[i])
            return false;
    return true;
}

// The projection callback is the only adapter-specific seam. It converts one
// cache record into a small value snapshot; no array of snapshots is allocated
// on the kernel stack, and the returned index preserves the source record.
struct BSSSelectionEngine {
    static constexpr unsigned NotFound = static_cast<unsigned>(-1);

    template <typename Entry, typename Project>
    static unsigned findCandidateIndex(const BSSCandidateQuery &query,
                                       const Entry *entries,
                                       unsigned count,
                                       Project project)
    {
        if (!entries || !count)
            return NotFound;
        for (unsigned i = 0; i < count; ++i) {
            const BSSCandidateSnapshot candidate = project(entries[i]);
            if (matchesBSSCandidate(query, candidate))
                return i;
        }
        return NotFound;
    }
};

// Legacy 802.11 rate policy shared by BSS selection and association-response
// validation. The basic-rate bit is preserved in accepted values; unsupported
// optional rates may be ignored, but unsupported basic rates must fail.
struct LegacyRatePolicy {
    enum class Result { Supported, UnsupportedOptional, UnsupportedBasic };
    enum class SetError { None, InvalidInput, UnsupportedBasicRate };

    struct SetResult {
        SetError error = SetError::None;
        unsigned char count = 0;
        unsigned char rates[32] {};
        bool accepted() const { return error == SetError::None; }
    };

    static constexpr unsigned char value(unsigned char encoded)
    {
        return encoded & 0x7fu;
    }

    static constexpr bool supported(unsigned char encoded, bool fiveGHz)
    {
        const unsigned char rate = value(encoded);
        return (!fiveGHz && (rate == 2 || rate == 4 || rate == 11 || rate == 22)) ||
               rate == 12 || rate == 18 || rate == 24 || rate == 36 ||
               rate == 48 || rate == 72 || rate == 96 || rate == 108;
    }

    static constexpr Result classify(unsigned char encoded, bool fiveGHz)
    {
        if (supported(encoded, fiveGHz))
            return Result::Supported;
        return (encoded & 0x80u) ? Result::UnsupportedBasic : Result::UnsupportedOptional;
    }

    // Filter the combined Supported Rates and Extended Supported Rates list.
    // Unsupported optional rates are ignored; an unsupported basic rate
    // rejects the whole response. The adapter remains responsible for IE
    // framing, duplicate detection, and the legacy empty-list rule.
    static inline SetResult filter(const unsigned char *encodedRates,
                                   unsigned count,
                                   bool fiveGHz)
    {
        SetResult result {};
        if ((!encodedRates && count) || count > 32) {
            result.error = SetError::InvalidInput;
            return result;
        }
        for (unsigned i = 0; i < count; ++i) {
            const Result rate = classify(encodedRates[i], fiveGHz);
            if (rate == Result::UnsupportedBasic) {
                result.error = SetError::UnsupportedBasicRate;
                result.count = 0;
                return result;
            }
            if (rate == Result::Supported)
                result.rates[result.count++] = encodedRates[i];
        }
        return result;
    }
};

// HT basic-MCS validation and common-rate extraction. The AP's Basic Set
// must be a subset of the AP's advertised MCS set and fit the negotiated
// local stream ceiling. The caller supplies already-bounded stream count.
struct HTMCSMapPolicy {
    struct RateSet {
        unsigned char rates[16] {};
        unsigned char count = 0;
        unsigned char nss = 1;
    };

    // Resolve the local HT stream ceiling and the peer's advertised TX-stream
    // restriction. txParams is the HT TX-Info byte: SMPS=disabled (3) means
    // the TX MCS Set fields are authoritative; other SMPS modes do not reduce
    // the AP's advertised MCS set. A zero local ceiling preserves the legacy
    // one-stream fallback used by the connection path.
    static constexpr unsigned negotiatedStreams(unsigned rfChains,
                                                unsigned maxNSS,
                                                unsigned txParams)
    {
        unsigned streams = rfChains > maxNSS ? maxNSS : rfChains;
        if (!streams)
            streams = 1;
        if ((txParams & 3u) == 3u) {
            const unsigned peerTXStreams = ((txParams >> 2) & 3u) + 1u;
            if (peerTXStreams < streams)
                streams = peerTXStreams;
        }
        return streams;
    }

    static inline bool validateBasic(const unsigned char *apMCS,
                                     const unsigned char *basicMCS,
                                     unsigned streams)
    {
        if (!apMCS || !basicMCS || streams == 0 || streams > 2)
            return false;
        for (unsigned i = 0; i < 16; ++i) {
            if ((i >= streams && basicMCS[i] != 0) ||
                (i < streams && (basicMCS[i] & apMCS[i]) != basicMCS[i]))
                return false;
        }
        return true;
    }

    static inline RateSet commonRates(const unsigned char *apMCS, unsigned streams)
    {
        RateSet result {};
        if (!apMCS || streams == 0 || streams > 2)
            return result;
        for (unsigned n = 0; n < streams; ++n) {
            for (unsigned bit = 0; bit < 8; ++bit) {
                if (apMCS[n] & (1u << bit)) {
                    result.rates[result.count++] = static_cast<unsigned char>(8u * n + bit);
                    result.nss = static_cast<unsigned char>(n + 1);
                }
            }
        }
        return result;
    }
};

// Platform-neutral security capability snapshot. The shared RSN parser owns
// byte-level IE validation; adapters project only these bounded booleans and
// cipher identifier into Station Engine. No IE bytes or key material cross.
struct BSSSecuritySnapshot {
    bool valid = false;
    bool ccmpPairwise = false;
    bool pskAKM = false;
    bool managementFrameProtectionRequired = false;
    bool peerKeyEnabled = false;
    bool extendedKeyID = false;
    unsigned char groupCipher = 0;
};

// Connection compatibility policy consumes only the platform-neutral summary.
// It does not parse RSN IEs or install/authorize keys.
struct RSNCompatibilityPolicy {
    static constexpr bool supportsWPA2PSKCCMP(const BSSSecuritySnapshot &rsn)
    {
        return rsn.valid && rsn.groupCipher != 0 && rsn.ccmpPairwise && rsn.pskAKM &&
               !rsn.managementFrameProtectionRequired && !rsn.peerKeyEnabled &&
               !rsn.extendedKeyID;
    }

    // Preserve the driver's existing response semantics: an RSN element is
    // checked when present on a secured connection; absence alone is not a new
    // rejection condition. Open connections do not require WPA2 compatibility.
    static constexpr bool associationAccepted(bool securityRequired,
                                              bool rsnPresent,
                                              const BSSSecuritySnapshot &rsn)
    {
        return !securityRequired || !rsnPresent || supportsWPA2PSKCCMP(rsn);
    }
};

// Channel eligibility decision for a selected BSS. The caller supplies
// regulatory facts from the authoritative channel database; this policy only
// preserves validation precedence and maps those facts to a stable result.
struct BSSChannelPolicy {
    enum class Result { Supported, UnsupportedChannel, BandMismatch, DFSUnsupported };

    static constexpr Result classify(bool primaryAllowed,
                                     bool receiveChannelAllowed,
                                     bool sameBand,
                                     bool requiresDFS,
                                     bool stationSupportsDFS)
    {
        if (!primaryAllowed || !receiveChannelAllowed)
            return Result::UnsupportedChannel;
        if (!sameBand)
            return Result::BandMismatch;
        if (requiresDFS && !stationSupportsDFS)
            return Result::DFSUnsupported;
        return Result::Supported;
    }
};

// Applies the AP country/Power Constraint limit on top of the host regulatory
// ceiling. Inputs are already resolved by the caller; this policy deliberately
// does not parse Country IEs or query regulatory databases. Values use the
// driver's existing half-dBm representation.
struct BSSPowerPolicy {
    static constexpr unsigned char limit(unsigned char regulatoryMaximumHalfDbm,
                                         int apMaximumHalfDbm,
                                         unsigned char powerConstraintDb,
                                         unsigned char hostCeilingHalfDbm)
    {
        const unsigned base = apMaximumHalfDbm >= 0
            ? static_cast<unsigned>(apMaximumHalfDbm)
            : static_cast<unsigned>(regulatoryMaximumHalfDbm);
        const unsigned reduction = 2u * static_cast<unsigned>(powerConstraintDb);
        const unsigned char constrained = static_cast<unsigned char>(
            base > reduction ? base - reduction : 0u);
        const unsigned char regulatoryLimited = constrained > regulatoryMaximumHalfDbm
            ? regulatoryMaximumHalfDbm : constrained;
        return regulatoryLimited < hostCeilingHalfDbm
            ? regulatoryLimited : hostCeilingHalfDbm;
    }
};

// Stable, platform-neutral failure taxonomy for selected-BSS validation.
// The legacy message remains attached so existing logs and callers retain
// their exact diagnostic text while new callers can branch on a typed reason.
struct BSSSelectionResult {
    enum class Error {
        None,
        WPA2ProfileRequired,
        ProtectedNetworkUnsupported,
        InfrastructureBSSRequired,
        MissingValidRates,
        UnsupportedChannel,
        ChannelBandMismatch,
        DFSUnsupported,
        UnsupportedBasicRate,
        NoCommonRate,
        InvalidChannelDefinition,
        InvalidTransmitPower,
        ConfiguredBSSNotFound
    };

    Error error = Error::None;
    const char *legacyReason = nullptr;

    constexpr bool succeeded() const { return error == Error::None; }

    static constexpr BSSSelectionResult success()
    {
        return {Error::None, nullptr};
    }

    static constexpr BSSSelectionResult failure(Error error, const char *reason)
    {
        return {error, reason};
    }
};

// Coordinates the final boundary between a mutable candidate and the live
// connection state. Validation may refine the staged candidate, but the commit
// callback is invoked only when every validation step has succeeded. Keeping
// this tiny and callback-based avoids pulling ConnectionState or IOKit types
// into the host-testable Station Engine.
struct BSSSelectionTransaction {
    template <typename Candidate, typename Validate, typename Commit>
    static const char *validateAndCommit(Candidate &candidate,
                                         Validate validate,
                                         Commit commit)
    {
        const char *error = validate(candidate);
        if (error)
            return error;
        commit(candidate);
        return nullptr;
    }

    template <typename Candidate, typename Validate, typename Commit>
    static BSSSelectionResult validateAndCommitResult(Candidate &candidate,
                                                       Validate validate,
                                                       Commit commit)
    {
        const BSSSelectionResult result = validate(candidate);
        if (!result.succeeded())
            return result;
        commit(candidate);
        return BSSSelectionResult::success();
    }
};

// Width-independent PHY capability intersections. Regulatory/channel
// eligibility remains a caller-supplied decision, never inferred here.
struct PHYCapabilityPolicy {
    static constexpr bool shortGIHT(unsigned apCapabilities,
                                    unsigned localCapabilities,
                                    unsigned widthMHz)
    {
        const unsigned mask = widthMHz >= 40 ? 0x40u : 0x20u;
        return (apCapabilities & localCapabilities & mask) != 0;
    }

    static constexpr bool shortGIVHT(unsigned localCapabilities,
                                     unsigned peerCapabilities)
    {
        return (localCapabilities & peerCapabilities & (1u << 5)) != 0;
    }

    static constexpr unsigned negotiatedWidth(bool htEnabled,
                                               bool apAllows40,
                                               bool vhtEnabled,
                                               unsigned maxWidthMHz)
    {
        if (!htEnabled || !apAllows40 || maxWidthMHz < 40)
            return 20;
        return vhtEnabled && maxWidthMHz >= 80 ? 80 : 40;
    }
};

// HT capability construction and peer projection. Firmware feature bits are
// supplied by the adapter; this policy owns only the 802.11 capability-bit
// mapping and deliberately does not inspect firmware or regulatory state.
struct HTCapabilityPolicy {
    static constexpr unsigned localCapabilities(unsigned firmwareFlags,
                                                unsigned maxWidthMHz)
    {
        return 12u | (maxWidthMHz >= 40 ? 2u : 0u) |
               ((firmwareFlags & 2u) ? 0x20u : 0u) |
               ((maxWidthMHz >= 40 && (firmwareFlags & 0x800u)) ? 0x40u : 0u);
    }

    static constexpr unsigned peerCapabilities(unsigned advertised)
    {
        // Do not echo peer SMPS, greenfield, or reserved capability bits.
        return advertised & ~(0x0100u | 0x0300u | 1u);
    }

    static constexpr bool shortGI(unsigned peer, unsigned local, unsigned widthMHz)
    {
        return PHYCapabilityPolicy::shortGIHT(peer, local, widthMHz);
    }
};

// Pure VHT MCS-map operations shared by association negotiation and
// runtime peer-rate updates. A two-bit NSS field encodes 0..7 or unsupported.
struct VHTMCSMapPolicy {
    enum class BasicResult { Supported, RequiresMoreStreams, InvalidAPMap, APInsufficient, LocalInsufficient };

    static constexpr unsigned field(unsigned map, unsigned nssIndex)
    {
        return (map >> (2u * nssIndex)) & 3u;
    }

    static constexpr unsigned requiredNSS(unsigned basicMap)
    {
        if (!basicMap)
            return 1; // Preserve legacy zero-map compatibility baseline.
        unsigned required = 0;
        for (unsigned n = 0; n < 8; ++n)
            if (field(basicMap, n) != 3)
                required = n + 1;
        return required;
    }

    // Return the highest usable spatial stream in a negotiated map, bounded
    // by the local stream ceiling. Preserve the connection path's one-stream
    // fallback for an all-unsupported map.
    static constexpr unsigned negotiatedNSS(unsigned commonMap, unsigned streamLimit)
    {
        if (!streamLimit)
            return 1;
        if (streamLimit > 8)
            streamLimit = 8;
        unsigned nss = 1;
        for (unsigned n = 0; n < streamLimit; ++n)
            if (field(commonMap, n) != 3)
                nss = n + 1;
        return nss;
    }

    static constexpr unsigned intersect(unsigned a, unsigned b)
    {
        unsigned result = 0;
        for (unsigned n = 0; n < 8; ++n) {
            const unsigned x = field(a, n), y = field(b, n);
            const unsigned common = (x == 3 || y == 3) ? 3 : (x < y ? x : y);
            result |= common << (2u * n);
        }
        return result;
    }

    // Build the station's advertised map from its already-authoritative
    // stream and per-stream MCS ceilings. Invalid inputs fail closed.
    static constexpr unsigned localMap(unsigned streams, unsigned mcsCeiling)
    {
        if (!streams || streams > 8 || mcsCeiling > 2)
            return 0xffffu;
        unsigned result = 0xffffu;
        for (unsigned n = 0; n < streams; ++n)
            result = (result & ~(3u << (2u * n))) | (mcsCeiling << (2u * n));
        return result;
    }

    static constexpr BasicResult validateBasic(unsigned basicMap, unsigned apRxMap,
                                               unsigned apTxMap, unsigned commonMap,
                                               unsigned localNSS)
    {
        if (!basicMap)
            return BasicResult::Supported;
        for (unsigned n = 0; n < 8; ++n) {
            const unsigned required = field(basicMap, n);
            if (required == 3)
                continue;
            if (n >= localNSS)
                return BasicResult::RequiresMoreStreams;
            const unsigned apRx = field(apRxMap, n);
            const unsigned apTx = field(apTxMap, n);
            if (apRx == 3 || apTx == 3)
                return BasicResult::InvalidAPMap;
            const unsigned apAvailable = apRx < apTx ? apRx : apTx;
            if (required > apAvailable)
                return BasicResult::APInsufficient;
            const unsigned localAvailable = field(commonMap, n);
            if (localAvailable == 3 || required > localAvailable)
                return BasicResult::LocalInsufficient;
        }
        return BasicResult::Supported;
    }
};

// Association Response may narrow, but must never expand, the PHY capability
// set that was advertised and used to start the VDEV. The policy computes a
// complete constrained value so callers do not partially mutate live state.
struct AssociationPHYInput {
    bool htEnabled = false;
    bool vhtEnabled = false;
    bool wantedVHT = false;
    unsigned char width = 20;
    unsigned char centerChannel = 0;
    unsigned char offeredWidth = 20;
    unsigned char offeredCenterChannel = 0;
    unsigned char offeredNSS = 1;
    unsigned char htRateCount = 0;
    unsigned char htRates[16] {};
    unsigned short vhtMap = 0xffff;
    unsigned short vhtRxMap = 0xffff;
    unsigned short vhtTxMap = 0xffff;
    unsigned short offeredVHTMap = 0xffff;
    unsigned short offeredVHTRxMap = 0xffff;
    unsigned short offeredVHTTxMap = 0xffff;
    unsigned short offeredHTMask = 0;
};

struct AssociationPHYResult {
    enum class Error { None, ChannelCapabilityChanged, CapabilityChanged };
    Error error = Error::None;
    bool vhtEnabled = false;
    unsigned char nss = 1;
    unsigned char htRateCount = 0;
    unsigned char htRates[16] {};
    unsigned short vhtMap = 0xffff;
    unsigned short vhtRxMap = 0xffff;
    unsigned short vhtTxMap = 0xffff;
};

// Required Association Response capabilities are evaluated independently of
// IE parsing. The adapter reports which IEs were present; this policy owns
// the station-side requirement that HT, QoS (WMM/EDCA), and optional VHT
// confirmation must be present before PHY state can be accepted.
struct AssociationResponsePolicy {
    enum class Error { None, HTNotConfirmed, QoSNotConfirmed, VHTNotConfirmed };

    struct Result {
        Error error = Error::None;
        bool succeeded() const { return error == Error::None; }
    };

    static constexpr Result validate(bool htPresent,
                                     bool qosPresent,
                                     bool vhtPresent,
                                     bool wantedVHT)
    {
        if (!htPresent)
            return {Error::HTNotConfirmed};
        if (!qosPresent)
            return {Error::QoSNotConfirmed};
        if (wantedVHT && !vhtPresent)
            return {Error::VHTNotConfirmed};
        return {Error::None};
    }
};

struct AssociationPHYPolicy {
    static inline AssociationPHYResult constrain(const AssociationPHYInput &input)
    {
        AssociationPHYResult result {};
        result.vhtEnabled = input.vhtEnabled;
        result.vhtMap = input.vhtMap;
        result.vhtRxMap = input.vhtRxMap;
        result.vhtTxMap = input.vhtTxMap;

        if (!input.wantedVHT) {
            result.vhtEnabled = false;
            result.vhtMap = 0xffff;
        } else if (input.vhtEnabled) {
            result.vhtRxMap = static_cast<unsigned short>(VHTMCSMapPolicy::intersect(
                input.vhtRxMap, input.offeredVHTRxMap));
            result.vhtTxMap = static_cast<unsigned short>(VHTMCSMapPolicy::intersect(
                input.vhtTxMap, input.offeredVHTTxMap));
            result.vhtMap = static_cast<unsigned short>(VHTMCSMapPolicy::intersect(
                VHTMCSMapPolicy::intersect(result.vhtRxMap, result.vhtTxMap),
                input.offeredVHTMap));
            result.vhtRxMap = static_cast<unsigned short>(VHTMCSMapPolicy::intersect(
                result.vhtRxMap, result.vhtMap));
            result.vhtTxMap = static_cast<unsigned short>(VHTMCSMapPolicy::intersect(
                result.vhtTxMap, result.vhtMap));
        }

        for (unsigned i = 0; i < input.htRateCount && i < 16; ++i) {
            const unsigned rate = input.htRates[i];
            if (rate < 16 && (input.offeredHTMask & (1u << rate)))
                result.htRates[result.htRateCount++] = static_cast<unsigned char>(rate);
        }
        if (result.vhtEnabled)
            result.nss = static_cast<unsigned char>(VHTMCSMapPolicy::negotiatedNSS(
                result.vhtMap, input.offeredNSS));
        else {
            for (unsigned i = 0; i < result.htRateCount; ++i) {
                const unsigned streams = result.htRates[i] / 8u + 1u;
                if (streams > result.nss)
                    result.nss = static_cast<unsigned char>(streams);
            }
        }

        // Preserve legacy validation precedence: channel/NSS expansion first.
        if (input.width != input.offeredWidth ||
            input.centerChannel != input.offeredCenterChannel ||
            result.nss > input.offeredNSS) {
            result.error = AssociationPHYResult::Error::ChannelCapabilityChanged;
            return result;
        }
        if (!input.htEnabled || !result.htRateCount ||
            (input.wantedVHT && (!result.vhtEnabled || (result.vhtMap & 3u) == 3u)))
            result.error = AssociationPHYResult::Error::CapabilityChanged;
        return result;
    }
};

// Platform-neutral EDCA parameters extracted from an Association Response.
// The adapter owns IE framing and byte parsing; this policy independently
// validates the normalized four-AC representation before it can be committed.
struct AssociationQoSSnapshot {
    bool present = false;
    bool vendor = false;
    unsigned char parameterSetCount = 0;
    unsigned char accessCategories[16] {};
};

struct AssociationQoSPolicy {
    enum class Error { None, InvalidParameters };
    struct Result {
        Error error = Error::None;
        bool succeeded() const { return error == Error::None; }
    };

    static constexpr Result validate(const AssociationQoSSnapshot &qos)
    {
        if (!qos.present)
            return {Error::None}; // Presence is checked by AssociationResponsePolicy.
        if (qos.parameterSetCount > 15)
            return {Error::InvalidParameters};
        for (unsigned aci = 0; aci < 4; ++aci) {
            const unsigned offset = aci * 4;
            const unsigned char aciAifsn = qos.accessCategories[offset];
            const unsigned char ecw = qos.accessCategories[offset + 1];
            if ((aciAifsn & 0x80u) || ((aciAifsn >> 5) & 3u) != aci ||
                !(aciAifsn & 0x0fu) || (ecw & 0x0fu) > (ecw >> 4))
                return {Error::InvalidParameters};
        }
        return {Error::None};
    }
};

// Operating Mode Notification is normalized here rather than interpreted
// independently by the connection adapter. Reserved-bit notifications and
// non-VHT peers retain the legacy ignore behavior; supported notifications
// cap the peer receive NSS to the negotiated station NSS.
struct AssociationOperatingModePolicy {
    struct Result {
        bool accepted = true;
        bool applicable = false;
        unsigned char peerNSS = 1;
        unsigned char peerWidth = 20;
    };

    static constexpr Result evaluate(unsigned char mode, bool vhtEnabled,
                                     unsigned char negotiatedNSS)
    {
        if (!vhtEnabled || (mode & 0x88u))
            return {};
        if (!negotiatedNSS)
            return {false, false, 1, 20};
        const unsigned char requestedNSS =
            static_cast<unsigned char>(((mode >> 4) & 7u) + 1u);
        const unsigned char peerNSS = requestedNSS < negotiatedNSS
            ? requestedNSS : negotiatedNSS;
        const unsigned char widthCode = mode & 3u;
        const unsigned char peerWidth = widthCode == 0 ? 20 : (widthCode == 1 ? 40 : 80);
        return {true, true, peerNSS, peerWidth};
    }
};

// Validate the fixed Association Response fields before parsing variable IEs.
// The status code takes precedence over AID validation, matching the adapter
// rejection order used by the 802.11 management-frame path.
struct AssociationAdmissionPolicy {
    enum class Error { None, StatusRejected, InvalidAID };

    struct Result {
        Error error;
        unsigned short aid;
        constexpr Result(Error value = Error::None, unsigned short associationID = 0)
            : error(value), aid(associationID) {}
        constexpr bool accepted() const { return error == Error::None; }
    };

    static constexpr Result evaluate(unsigned short status, unsigned short rawAID)
    {
        const unsigned short aid = rawAID & 0x3fffu;
        if (status)
            return {Error::StatusRejected, aid};
        if (!aid || aid > 2007)
            return {Error::InvalidAID, aid};
        return {Error::None, aid};
    }
};

// Platform-neutral summary of a parsed Association Response. The adapter
// owns byte-level IE parsing; this value carries normalized facts into the
// station transaction, keeping protocol acceptance independent of WMIBSS.
struct AssociationResponseSnapshot {
    AssociationResponsePolicy::Result requirements {};
    AssociationPHYResult phy {};
    BSSSecuritySnapshot security {};
    AssociationQoSSnapshot qos {};
    bool securityRequired = false;
    bool rsnPresent = false;
    bool legacyRatesAccepted = true;
    bool operatingModePresent = false;
    unsigned char operatingMode = 0;
};

// Final association acceptance is a single typed decision over the parsed
// response snapshot. Parsing and side effects remain in the adapter; this
// policy preserves rejection order and can be tested without IOKit/WMI.
struct AssociationTransaction {
    enum class Error {
        None,
        HTNotConfirmed,
        QoSNotConfirmed,
        VHTNotConfirmed,
        SecurityRejected,
        QoSParametersRejected,
        ChannelCapabilityChanged,
        CapabilityChanged
    };

    struct Result {
        Error error;
        AssociationOperatingModePolicy::Result operatingMode;
        constexpr Result(Error value = Error::None,
                         AssociationOperatingModePolicy::Result mode =
                             AssociationOperatingModePolicy::Result())
            : error(value), operatingMode(mode) {}
        bool succeeded() const { return error == Error::None; }
    };

    static constexpr Result validate(const AssociationResponseSnapshot &response)
    {
        const AssociationOperatingModePolicy::Result operatingMode =
            response.operatingModePresent
                ? AssociationOperatingModePolicy::evaluate(
                      response.operatingMode, response.phy.vhtEnabled,
                      response.phy.nss)
                : AssociationOperatingModePolicy::Result();
        if (!response.legacyRatesAccepted)
            return {Error::CapabilityChanged};
        if (!operatingMode.accepted)
            return {Error::CapabilityChanged};
        if (!AssociationQoSPolicy::validate(response.qos).succeeded())
            return {Error::QoSParametersRejected};
        if (!RSNCompatibilityPolicy::associationAccepted(
                response.securityRequired, response.rsnPresent, response.security))
            return {Error::SecurityRejected};
        if (response.requirements.error == AssociationResponsePolicy::Error::HTNotConfirmed)
            return {Error::HTNotConfirmed};
        if (response.requirements.error == AssociationResponsePolicy::Error::QoSNotConfirmed)
            return {Error::QoSNotConfirmed};
        if (response.requirements.error == AssociationResponsePolicy::Error::VHTNotConfirmed)
            return {Error::VHTNotConfirmed};
        if (response.phy.error == AssociationPHYResult::Error::ChannelCapabilityChanged)
            return {Error::ChannelCapabilityChanged};
        if (response.phy.error == AssociationPHYResult::Error::CapabilityChanged)
            return {Error::CapabilityChanged};
        return {Error::None, operatingMode};
    }

    // Compatibility overload for callers/tests that have only PHY and
    // required-IE results. New integration should pass a complete snapshot.
    static constexpr Result validate(const AssociationResponsePolicy::Result &requirements,
                                     const AssociationPHYResult &phy)
    {
        return validate(AssociationResponseSnapshot {requirements, phy});
    }
};

struct StationEnginePolicy {
    static constexpr ScanAdmission scanAdmission(bool networkEnabled,
                                                 bool quickScanAllowed,
                                                 bool radioBlocked,
                                                 bool runtimeBusy)
    {
        if (!networkEnabled)
            return ScanAdmission::NetworkDisabled;
        if (!quickScanAllowed)
            return ScanAdmission::QuickScanUnavailable;
        if (radioBlocked)
            return ScanAdmission::RadioBlocked;
        if (runtimeBusy)
            return ScanAdmission::Busy;
        return ScanAdmission::Ready;
    }

    static constexpr bool validConnectRequest(unsigned index,
                                              unsigned length,
                                              const unsigned char *data)
    {
        return data && index <= 1 && length >= 9 && data[0] != 0 &&
               data[0] <= 32 && length == 8u + data[0] && data[1] <= 1 &&
               (data[2] & 1u) == 0;
    }

    static constexpr ConnectAdmission connectAdmission(bool radioBlocked,
                                                        bool sessionOwned,
                                                        bool stationIdle,
                                                        bool scanFailed,
                                                        bool networkEnabled,
                                                        bool scanCompleted,
                                                        bool scanCancelled)
    {
        if (radioBlocked)
            return ConnectAdmission::RadioBlocked;
        if (sessionOwned || !stationIdle)
            return ConnectAdmission::SessionBusy;
        if (scanFailed)
            return ConnectAdmission::ScanFailed;
        if (!networkEnabled)
            return ConnectAdmission::NetworkDisabled;
        if (!scanCompleted || scanCancelled)
            return ConnectAdmission::ScanPending;
        return ConnectAdmission::Ready;
    }

    static constexpr bool securityOperationAllowed(bool networkEnabled,
                                                   bool cancelRequested,
                                                   bool secureSession,
                                                   bool stationConnected)
    {
        return networkEnabled && !cancelRequested && secureSession && stationConnected;
    }
};

} // namespace Ath10kWireless
