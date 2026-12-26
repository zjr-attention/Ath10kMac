#include "../src/wireless/Ath10kStationEngine.hpp"
#include <cassert>
#include <string>

using Ath10kWireless::ConnectAdmission;
using Ath10kWireless::BSSCandidateQuery;
using Ath10kWireless::ScanAdmission;
using Ath10kWireless::StationEnginePolicy;

int main()
{
    // BSSSelectionEngine searches a caller-owned snapshot without knowing its
    // cache implementation, and preserves first-match semantics.
    using CandidateBSS = Ath10kWireless::BSSCandidateSnapshot;
    CandidateBSS bssEntries[3] {};
    bssEntries[0].bssid[5] = 1;
    bssEntries[0].ssid[0] = 'x';
    bssEntries[0].ssidLength = 1;
    bssEntries[1].bssid[5] = 2;
    bssEntries[1].ssid[0] = 'n';
    bssEntries[1].ssidLength = 3;
    bssEntries[1].ssid[1] = 'e';
    bssEntries[1].ssid[2] = 't';
    bssEntries[2] = bssEntries[1];
    unsigned char wantedBSSID[6] {};
    wantedBSSID[5] = 2;
    const unsigned char wantedSSID[] = {'n', 'e', 't'};
    const BSSCandidateQuery wanted {wantedBSSID, wantedSSID, 3, false};
    const unsigned selected = Ath10kWireless::BSSSelectionEngine::findCandidateIndex(
        wanted, bssEntries, 3, [](const CandidateBSS &entry) { return entry; });
    assert(selected == 1);
    assert(Ath10kWireless::BSSSelectionEngine::findCandidateIndex(
        wanted, static_cast<const CandidateBSS *>(nullptr), 3,
        [](const CandidateBSS &entry) { return entry; }) == Ath10kWireless::BSSSelectionEngine::NotFound);
    assert(Ath10kWireless::BSSSelectionEngine::findCandidateIndex(
        wanted, bssEntries, 0,
        [](const CandidateBSS &entry) { return entry; }) == Ath10kWireless::BSSSelectionEngine::NotFound);
    struct HardwareBSSRecord {
        unsigned char address[6] {};
        unsigned char networkName[32] {};
        unsigned char nameLength = 0;
        bool isHidden = false;
    };
    HardwareBSSRecord hardwareEntries[2] {};
    hardwareEntries[0].address[5] = 2;
    hardwareEntries[0].networkName[0] = 'n';
    hardwareEntries[0].networkName[1] = 'e';
    hardwareEntries[0].networkName[2] = 't';
    hardwareEntries[0].nameLength = 3;
    const unsigned projected = Ath10kWireless::BSSSelectionEngine::findCandidateIndex(
        wanted, hardwareEntries, 2, [](const HardwareBSSRecord &entry) {
            Ath10kWireless::BSSCandidateSnapshot snapshot {};
            for (unsigned i = 0; i < 6; ++i) snapshot.bssid[i] = entry.address[i];
            for (unsigned i = 0; i < 32; ++i) snapshot.ssid[i] = entry.networkName[i];
            snapshot.ssidLength = entry.nameLength;
            snapshot.hidden = entry.isHidden;
            return snapshot;
        });
    assert(projected == 0); // Projection accepts a hardware record with a different layout.

    using PHYSnapshot = Ath10kWireless::BSSPHYSnapshot;
    PHYSnapshot phySnapshot {};
    phySnapshot.htPresent = true;
    phySnapshot.htOperation = true;
    phySnapshot.vhtPresent = true;
    phySnapshot.vhtOperation = true;
    phySnapshot.wmmPresent = true;
    phySnapshot.ht[0] = 0x34;
    phySnapshot.htOp[1] = 0x05;
    phySnapshot.vht[4] = 0x02;
    phySnapshot.vhtOp[0] = 0x01;
    assert(phySnapshot.htPresent && phySnapshot.htOperation);
    assert(phySnapshot.vhtPresent && phySnapshot.vhtOperation && phySnapshot.wmmPresent);
    assert(phySnapshot.ht[0] == 0x34 && phySnapshot.htOp[1] == 0x05);
    assert(phySnapshot.vht[4] == 0x02 && phySnapshot.vhtOp[0] == 0x01);

    using PHYResult = Ath10kWireless::BSSPHYNegotiationResult;
    PHYResult defaultPHYResult {};
    assert(!defaultPHYResult.htEnabled && !defaultPHYResult.vhtEnabled);
    assert(defaultPHYResult.htRateCount == 0);
    assert(defaultPHYResult.vhtMap == 0xffff && defaultPHYResult.vhtRxMap == 0xffff &&
           defaultPHYResult.vhtTxMap == 0xffff);
    assert(defaultPHYResult.nss == 1 && defaultPHYResult.width == 20);
    assert(defaultPHYResult.phyReason && std::string(defaultPHYResult.phyReason) == "ht-vht-disabled");
    defaultPHYResult.htEnabled = true;
    defaultPHYResult.htRateCount = 2;
    defaultPHYResult.htRates[0] = 0;
    defaultPHYResult.htRates[1] = 8;
    defaultPHYResult.width = 40;
    defaultPHYResult.centerChannel = 38;
    assert(defaultPHYResult.htEnabled && defaultPHYResult.htRateCount == 2);
    assert(defaultPHYResult.htRates[0] == 0 && defaultPHYResult.htRates[1] == 8);
    assert(defaultPHYResult.width == 40 && defaultPHYResult.centerChannel == 38);

    using BasicBSS = Ath10kWireless::BSSBasicSnapshot;
    using BasicPolicy = Ath10kWireless::BSSBasicPolicy;
    BasicBSS basicBSS {1, 100, 36, 36, 4, true};
    assert(BasicPolicy::classify(basicBSS) == BasicPolicy::Result::Supported);
    basicBSS.capabilities = 0;
    assert(BasicPolicy::classify(basicBSS) == BasicPolicy::Result::NotInfrastructure);
    basicBSS.capabilities = 1 | 2;
    assert(BasicPolicy::classify(basicBSS) == BasicPolicy::Result::NotInfrastructure);
    basicBSS.capabilities = 1;
    basicBSS.beaconInterval = 0;
    assert(BasicPolicy::classify(basicBSS) == BasicPolicy::Result::MissingValidRates);
    basicBSS.beaconInterval = 100;
    basicBSS.rateCount = 0;
    assert(BasicPolicy::classify(basicBSS) == BasicPolicy::Result::MissingValidRates);
    basicBSS.rateCount = 4;
    basicBSS.ratesValid = false;
    assert(BasicPolicy::classify(basicBSS) == BasicPolicy::Result::MissingValidRates);

    using LegacyRates = Ath10kWireless::LegacyRatePolicy;
    using LegacyResult = LegacyRates::Result;
    assert(LegacyRates::supported(2, false));
    assert(LegacyRates::supported(4, false));
    assert(LegacyRates::supported(11, false));
    assert(LegacyRates::supported(22, false));
    assert(!LegacyRates::supported(2, true));
    assert(LegacyRates::supported(12, true));
    assert(LegacyRates::supported(108, false));
    assert(!LegacyRates::supported(110, false));
    assert(LegacyRates::classify(0x8c, true) == LegacyResult::Supported);
    assert(LegacyRates::classify(0x80 | 2, true) == LegacyResult::UnsupportedBasic);
    assert(LegacyRates::classify(2, true) == LegacyResult::UnsupportedOptional);
    assert(LegacyRates::value(0x8c) == 12);
    const unsigned char mixedRates[] = {0x82, 0x84, 0x8b, 0x8c, 0x7f};
    const auto filteredRates = LegacyRates::filter(mixedRates, 5, false);
    assert(filteredRates.accepted() && filteredRates.count == 4);
    assert(filteredRates.rates[0] == 0x82 && filteredRates.rates[3] == 0x8c);
    const unsigned char unsupportedBasic[] = {0x8c, 0x82};
    const auto rejectedRates = LegacyRates::filter(unsupportedBasic, 2, true);
    assert(!rejectedRates.accepted());
    assert(rejectedRates.error == LegacyRates::SetError::UnsupportedBasicRate);
    assert(rejectedRates.count == 0);
    const unsigned char unsupportedOptional[] = {0x02, 0x0c};
    const auto optionalRates = LegacyRates::filter(unsupportedOptional, 2, true);
    assert(optionalRates.accepted() && optionalRates.count == 1 && optionalRates.rates[0] == 0x0c);
    const auto invalidRateSet = LegacyRates::filter(nullptr, 1, false);
    assert(invalidRateSet.error == LegacyRates::SetError::InvalidInput);
    assert(LegacyRates::filter(nullptr, 0, false).accepted());

    using RSNPolicy = Ath10kWireless::RSNCompatibilityPolicy;
    using SecuritySnapshot = Ath10kWireless::BSSSecuritySnapshot;
    SecuritySnapshot supportedRSN {true, true, true, false, false, false, 4};
    assert(RSNPolicy::supportsWPA2PSKCCMP(supportedRSN));
    supportedRSN.managementFrameProtectionRequired = true;
    assert(!RSNPolicy::supportsWPA2PSKCCMP(supportedRSN));
    supportedRSN.managementFrameProtectionRequired = false;
    supportedRSN.peerKeyEnabled = true;
    assert(!RSNPolicy::supportsWPA2PSKCCMP(supportedRSN));
    supportedRSN.peerKeyEnabled = false;
    supportedRSN.extendedKeyID = true;
    assert(!RSNPolicy::supportsWPA2PSKCCMP(supportedRSN));
    supportedRSN.extendedKeyID = false;
    supportedRSN.ccmpPairwise = false;
    assert(!RSNPolicy::supportsWPA2PSKCCMP(supportedRSN));
    supportedRSN.ccmpPairwise = true;
    supportedRSN.pskAKM = false;
    assert(!RSNPolicy::supportsWPA2PSKCCMP(supportedRSN));
    supportedRSN.pskAKM = true;
    supportedRSN.valid = false;
    assert(!RSNPolicy::supportsWPA2PSKCCMP(supportedRSN));
    supportedRSN.valid = true;
    supportedRSN.groupCipher = 0;
    assert(!RSNPolicy::supportsWPA2PSKCCMP(supportedRSN));
    assert(RSNPolicy::associationAccepted(false, true, supportedRSN));
    assert(RSNPolicy::associationAccepted(true, false, supportedRSN));
    assert(!RSNPolicy::associationAccepted(true, true, supportedRSN));
    supportedRSN = SecuritySnapshot {true, true, true, false, false, false, 4};
    assert(RSNPolicy::associationAccepted(true, true, supportedRSN));

    using BSSPower = Ath10kWireless::BSSPowerPolicy;
    // AP limits may reduce, but never relax, the host regulatory ceiling.
    assert(BSSPower::limit(20, 18, 0, 255) == 18);
    assert(BSSPower::limit(20, 18, 3, 255) == 12);
    assert(BSSPower::limit(20, -1, 3, 255) == 14);
    assert(BSSPower::limit(10, 18, 0, 255) == 10);
    assert(BSSPower::limit(20, 18, 20, 255) == 0);
    assert(BSSPower::limit(20, -1, 0, 8) == 8);
    assert(BSSPower::limit(20, -1, 255, 255) == 0);

    using ChannelPolicy = Ath10kWireless::BSSChannelPolicy;
    using ChannelResult = ChannelPolicy::Result;
    assert(ChannelPolicy::classify(true, true, true, false, false) == ChannelResult::Supported);
    assert(ChannelPolicy::classify(false, true, true, false, true) == ChannelResult::UnsupportedChannel);
    assert(ChannelPolicy::classify(true, false, true, false, true) == ChannelResult::UnsupportedChannel);
    // Unsupported-channel rejection retains precedence over band and DFS checks.
    assert(ChannelPolicy::classify(false, true, false, true, false) == ChannelResult::UnsupportedChannel);
    assert(ChannelPolicy::classify(true, true, false, true, false) == ChannelResult::BandMismatch);
    assert(ChannelPolicy::classify(true, true, true, true, false) == ChannelResult::DFSUnsupported);
    assert(ChannelPolicy::classify(true, true, true, true, true) == ChannelResult::Supported);

    // The BSS transaction must never commit a partially validated candidate.
    struct CandidateState { int value; };
    CandidateState staged {7};
    int committedValue = 0;
    const char *rejected = Ath10kWireless::BSSSelectionTransaction::validateAndCommit(
        staged,
        [](CandidateState &candidate) -> const char * {
            candidate.value = 99; // staged mutations are discarded on failure
            return "candidate-rejected";
        },
        [&committedValue](const CandidateState &candidate) {
            committedValue = candidate.value;
        });
    assert(rejected && committedValue == 0);
    const char *accepted = Ath10kWireless::BSSSelectionTransaction::validateAndCommit(
        staged,
        [](CandidateState &candidate) -> const char * {
            candidate.value = 42;
            return nullptr;
        },
        [&committedValue](const CandidateState &candidate) {
            committedValue = candidate.value;
        });
    assert(!accepted && committedValue == 42);

    using SelectionResult = Ath10kWireless::BSSSelectionResult;
    using SelectionError = SelectionResult::Error;
    CandidateState typedCandidate {11};
    committedValue = 0;
    const SelectionResult typedRejected =
        Ath10kWireless::BSSSelectionTransaction::validateAndCommitResult(
            typedCandidate,
            [](CandidateState &candidate) {
                candidate.value = 77;
                return SelectionResult::failure(SelectionError::UnsupportedChannel,
                                                 "bss-channel-unsupported");
            },
            [&committedValue](const CandidateState &candidate) {
                committedValue = candidate.value;
            });
    assert(!typedRejected.succeeded());
    assert(typedRejected.error == SelectionError::UnsupportedChannel);
    assert(typedRejected.legacyReason &&
           std::string(typedRejected.legacyReason) == "bss-channel-unsupported");
    assert(committedValue == 0);
    const SelectionResult typedAccepted =
        Ath10kWireless::BSSSelectionTransaction::validateAndCommitResult(
            typedCandidate,
            [](CandidateState &candidate) {
                candidate.value = 88;
                return SelectionResult::success();
            },
            [&committedValue](const CandidateState &candidate) {
                committedValue = candidate.value;
            });
    assert(typedAccepted.succeeded() && typedAccepted.error == SelectionError::None);
    assert(committedValue == 88);

    using HTMCS = Ath10kWireless::HTMCSMapPolicy;
    using PHY = Ath10kWireless::PHYCapabilityPolicy;
    // Local chains are bounded by the hardware NSS ceiling. Peer TX stream
    // fields apply only when SMPS is explicitly disabled (mode 3).
    assert(HTMCS::negotiatedStreams(2, 2, 0x0f) == 2); // peer advertises four
    assert(HTMCS::negotiatedStreams(2, 2, 0x07) == 2); // peer advertises two
    assert(HTMCS::negotiatedStreams(2, 2, 0x03) == 1); // peer advertises one
    assert(HTMCS::negotiatedStreams(2, 1, 0x0f) == 1); // local ceiling
    assert(HTMCS::negotiatedStreams(0, 2, 0x0f) == 1); // legacy zero-chain fallback
    assert(HTMCS::negotiatedStreams(2, 2, 0x0c) == 2); // SMPS mode is not an MCS cap
    unsigned char htMCS[16] {};
    unsigned char htBasic[16] {};
    htMCS[0] = 0xff;
    htMCS[1] = 0x0f;
    htBasic[0] = 0x03;
    htBasic[1] = 0x01;
    assert(HTMCS::validateBasic(htMCS, htBasic, 2));
    assert(!HTMCS::validateBasic(htMCS, htBasic, 1));
    htBasic[0] = 0x80;
    htMCS[0] = 0x03;
    assert(!HTMCS::validateBasic(htMCS, htBasic, 2));
    htMCS[0] = 0xff;
    htBasic[0] = 0x03;
    htBasic[2] = 0x01;
    assert(!HTMCS::validateBasic(htMCS, htBasic, 2));
    htBasic[2] = 0;
    const auto htRates = HTMCS::commonRates(htMCS, 2);
    assert(htRates.count == 12 && htRates.nss == 2);
    assert(htRates.rates[0] == 0 && htRates.rates[7] == 7 && htRates.rates[8] == 8);
    assert(HTMCS::commonRates(nullptr, 2).count == 0);
    assert(!HTMCS::validateBasic(htMCS, htBasic, 3));

    assert(PHY::shortGIHT(0x60, 0x60, 20));
    assert(!PHY::shortGIHT(0x40, 0x60, 20));
    assert(PHY::shortGIHT(0x40, 0x60, 40));
    assert(PHY::shortGIVHT(1u << 5, 1u << 5));
    assert(!PHY::shortGIVHT(0, 1u << 5));
    assert(PHY::negotiatedWidth(true, true, true, 80) == 80);
    assert(PHY::negotiatedWidth(true, true, true, 40) == 40);
    assert(PHY::negotiatedWidth(true, false, true, 80) == 20);
    assert(PHY::negotiatedWidth(false, true, true, 80) == 20);
    assert(PHY::negotiatedWidth(true, true, false, 80) == 40);

    using HTCap = Ath10kWireless::HTCapabilityPolicy;
    assert(HTCap::localCapabilities(0, 20) == 12u);
    assert(HTCap::localCapabilities(2, 20) == 0x2cu);
    assert(HTCap::localCapabilities(0x802, 80) == 0x6eu);
    assert(HTCap::localCapabilities(0x802, 20) == 0x2cu);
    assert(HTCap::peerCapabilities(0xffffu) == (0xffffu & ~(0x0100u | 0x0300u | 1u)));
    assert(HTCap::shortGI(0x40u, 0x60u, 40));
    assert(!HTCap::shortGI(0x40u, 0x60u, 20));

    using MCS = Ath10kWireless::VHTMCSMapPolicy;
    assert(MCS::localMap(1, 1) == 0xfffdu);
    assert(MCS::localMap(2, 2) == 0xfffau);
    assert(MCS::localMap(0, 2) == 0xffffu);
    assert(MCS::localMap(9, 2) == 0xffffu);
    assert(MCS::localMap(2, 3) == 0xffffu);
    // Each two-bit field is one NSS: lower supported MCS ceiling wins.
    assert(MCS::intersect(0xfffa, 0xfffe) == 0xfffe);
    assert(MCS::intersect(0xfffe, 0xfffa) == 0xfffe);
    assert(MCS::intersect(0xffff, 0xffff) == 0xffff);
    assert(MCS::requiredNSS(0xfffa) == 2);
    assert(MCS::requiredNSS(0xfffc) == 1);
    assert(MCS::requiredNSS(0xffff) == 0);
    assert(MCS::requiredNSS(0) == 1);
    assert(MCS::negotiatedNSS(0xfffa, 2) == 2);
    assert(MCS::negotiatedNSS(0xfffc, 2) == 1);
    assert(MCS::negotiatedNSS(0xffff, 2) == 1); // legacy fallback
    assert(MCS::negotiatedNSS(0x0000, 1) == 1);
    assert(MCS::negotiatedNSS(0xff00, 2) == 2);
    assert(MCS::negotiatedNSS(0xff00, 1) == 1); // local ceiling
    assert(MCS::negotiatedNSS(0xffff, 0) == 1);
    assert(MCS::validateBasic(0xfffa, 0xfffa, 0xfffa, 0xfffa, 2) == MCS::BasicResult::Supported);
    assert(MCS::validateBasic(0xfffa, 0xfffa, 0xfffa, 0xfffa, 1) == MCS::BasicResult::RequiresMoreStreams);
    assert(MCS::validateBasic(0xfffa, 0xffff, 0xfffa, 0xfffa, 2) == MCS::BasicResult::InvalidAPMap);
    assert(MCS::validateBasic(0xfffa, 0xfffc, 0xfffc, 0xfffc, 2) == MCS::BasicResult::APInsufficient);
    assert(MCS::validateBasic(0xfffa, 0xfffa, 0xfffa, 0xfffc, 2) == MCS::BasicResult::LocalInsufficient);
    using AssocRequirements = Ath10kWireless::AssociationResponsePolicy;
    using AssocRequirementError = AssocRequirements::Error;
    assert(AssocRequirements::validate(true, true, true, true).succeeded());
    assert(AssocRequirements::validate(true, true, false, false).succeeded());
    assert(AssocRequirements::validate(false, true, true, true).error == AssocRequirementError::HTNotConfirmed);
    assert(AssocRequirements::validate(true, false, true, true).error == AssocRequirementError::QoSNotConfirmed);
    assert(AssocRequirements::validate(true, true, false, true).error == AssocRequirementError::VHTNotConfirmed);

    using AssocPHY = Ath10kWireless::AssociationPHYPolicy;
    using AssocInput = Ath10kWireless::AssociationPHYInput;
    using AssocResult = Ath10kWireless::AssociationPHYResult;
    AssocInput assoc {};
    assoc.htEnabled = true;
    assoc.vhtEnabled = true;
    assoc.wantedVHT = true;
    assoc.width = assoc.offeredWidth = 80;
    assoc.centerChannel = assoc.offeredCenterChannel = 42;
    assoc.offeredNSS = 2;
    assoc.htRateCount = 3;
    assoc.htRates[0] = 0;
    assoc.htRates[1] = 1;
    assoc.htRates[2] = 8;
    assoc.offeredHTMask = (1u << 0) | (1u << 8);
    assoc.vhtMap = assoc.vhtRxMap = assoc.vhtTxMap = 0xfffa;
    assoc.offeredVHTMap = assoc.offeredVHTRxMap = assoc.offeredVHTTxMap = 0xfff5;
    auto assocResult = AssocPHY::constrain(assoc);
    assert(assocResult.error == AssocResult::Error::None);
    assert(assocResult.htRateCount == 2 && assocResult.htRates[0] == 0 && assocResult.htRates[1] == 8);
    assert(assocResult.vhtMap == 0xfff5 && assocResult.vhtRxMap == 0xfff5 && assocResult.vhtTxMap == 0xfff5);
    assert(assocResult.nss == 2 && assocResult.vhtEnabled);

    // HT-only response retains the legacy VHT-disable behavior and derives NSS
    // from the filtered HT rate subset.
    assoc.wantedVHT = false;
    assoc.htRateCount = 2;
    assoc.htRates[0] = 0;
    assoc.htRates[1] = 8;
    assoc.offeredHTMask = (1u << 0) | (1u << 8);
    assocResult = AssocPHY::constrain(assoc);
    assert(assocResult.error == AssocResult::Error::None);
    assert(!assocResult.vhtEnabled && assocResult.vhtMap == 0xffff && assocResult.nss == 2);

    assoc.wantedVHT = true;
    assoc.width = 40;
    assocResult = AssocPHY::constrain(assoc);
    assert(assocResult.error == AssocResult::Error::ChannelCapabilityChanged);
    assoc.width = assoc.offeredWidth;
    assoc.offeredHTMask = 0;
    assocResult = AssocPHY::constrain(assoc);
    assert(assocResult.error == AssocResult::Error::CapabilityChanged);
    assoc.offeredHTMask = (1u << 0) | (1u << 8);
    assoc.vhtEnabled = false;
    assocResult = AssocPHY::constrain(assoc);
    assert(assocResult.error == AssocResult::Error::CapabilityChanged);

    using AssocAdmission = Ath10kWireless::AssociationAdmissionPolicy;
    using AssocAdmissionError = AssocAdmission::Error;
    auto admission = AssocAdmission::evaluate(0, 0xC123);
    assert(admission.accepted() && admission.aid == 0x123);
    admission = AssocAdmission::evaluate(17, 0);
    assert(admission.error == AssocAdmissionError::StatusRejected && admission.aid == 0);
    admission = AssocAdmission::evaluate(0, 0);
    assert(admission.error == AssocAdmissionError::InvalidAID);
    admission = AssocAdmission::evaluate(0, 2008);
    assert(admission.error == AssocAdmissionError::InvalidAID);
    admission = AssocAdmission::evaluate(0, 2007);
    assert(admission.accepted() && admission.aid == 2007);

    using AssocTransaction = Ath10kWireless::AssociationTransaction;
    using AssocTransactionError = AssocTransaction::Error;
    const auto requirementsOK = AssocRequirements::validate(true, true, true, true);
    AssocResult acceptedPHY {};
    using AssocResponseSnapshot = Ath10kWireless::AssociationResponseSnapshot;
    AssocResponseSnapshot responseSnapshot {};
    responseSnapshot.requirements = requirementsOK;
    responseSnapshot.phy = acceptedPHY;
    assert(AssocTransaction::validate(responseSnapshot).succeeded());
    responseSnapshot.legacyRatesAccepted = false;
    assert(AssocTransaction::validate(responseSnapshot).error == AssocTransactionError::CapabilityChanged);
    responseSnapshot.legacyRatesAccepted = true;
    responseSnapshot.securityRequired = true;
    responseSnapshot.rsnPresent = true;
    responseSnapshot.security = SecuritySnapshot {};
    assert(AssocTransaction::validate(responseSnapshot).error == AssocTransactionError::SecurityRejected);
    responseSnapshot.security = SecuritySnapshot {true, true, true, false, false, false, 4};
    assert(AssocTransaction::validate(responseSnapshot).succeeded());
    responseSnapshot.securityRequired = false;
    responseSnapshot.rsnPresent = false;
    responseSnapshot.qos.present = true;
    responseSnapshot.qos.vendor = true;
    responseSnapshot.qos.parameterSetCount = 3;
    for (unsigned aci = 0; aci < 4; ++aci) {
        responseSnapshot.qos.accessCategories[aci * 4] = static_cast<unsigned char>((aci << 5) | 3);
        responseSnapshot.qos.accessCategories[aci * 4 + 1] = 0xa4;
    }
    assert(AssocTransaction::validate(responseSnapshot).succeeded());
    responseSnapshot.qos.accessCategories[0] = 0x83;
    assert(AssocTransaction::validate(responseSnapshot).error == AssocTransactionError::QoSParametersRejected);
    responseSnapshot.qos.accessCategories[0] = 3;
    using OperatingMode = Ath10kWireless::AssociationOperatingModePolicy;
    auto operatingResult = OperatingMode::evaluate(0x21, true, 2);
    assert(operatingResult.accepted && operatingResult.applicable);
    assert(operatingResult.peerNSS == 2 && operatingResult.peerWidth == 40);
    operatingResult = OperatingMode::evaluate(0x70, true, 2);
    assert(operatingResult.accepted && operatingResult.peerNSS == 2);
    operatingResult = OperatingMode::evaluate(0x88, true, 2);
    assert(operatingResult.accepted && !operatingResult.applicable);
    operatingResult = OperatingMode::evaluate(0x10, false, 0);
    assert(operatingResult.accepted && !operatingResult.applicable);
    responseSnapshot.operatingModePresent = true;
    responseSnapshot.operatingMode = 0x21;
    responseSnapshot.phy.vhtEnabled = true;
    responseSnapshot.phy.nss = 0;
    assert(AssocTransaction::validate(responseSnapshot).error == AssocTransactionError::CapabilityChanged);
    responseSnapshot.phy.nss = 2;
    const auto acceptedTransaction = AssocTransaction::validate(responseSnapshot);
    assert(acceptedTransaction.succeeded());
    assert(acceptedTransaction.operatingMode.accepted && acceptedTransaction.operatingMode.applicable);
    assert(acceptedTransaction.operatingMode.peerNSS == 2);
    assert(acceptedTransaction.operatingMode.peerWidth == 40);
    responseSnapshot.operatingModePresent = false;
    assert(AssocTransaction::validate(requirementsOK, acceptedPHY).succeeded());
    const auto missingHT = AssocRequirements::validate(false, true, true, true);
    assert(AssocTransaction::validate(missingHT, acceptedPHY).error == AssocTransactionError::HTNotConfirmed);
    const auto missingQoS = AssocRequirements::validate(true, false, true, true);
    assert(AssocTransaction::validate(missingQoS, acceptedPHY).error == AssocTransactionError::QoSNotConfirmed);
    const auto missingVHT = AssocRequirements::validate(true, true, false, true);
    assert(AssocTransaction::validate(missingVHT, acceptedPHY).error == AssocTransactionError::VHTNotConfirmed);
    acceptedPHY.error = AssocResult::Error::ChannelCapabilityChanged;
    assert(AssocTransaction::validate(requirementsOK, acceptedPHY).error == AssocTransactionError::ChannelCapabilityChanged);
    acceptedPHY.error = AssocResult::Error::CapabilityChanged;
    assert(AssocTransaction::validate(requirementsOK, acceptedPHY).error == AssocTransactionError::CapabilityChanged);
    // Required response IEs retain precedence over later PHY failures.
    assert(AssocTransaction::validate(missingHT, acceptedPHY).error == AssocTransactionError::HTNotConfirmed);

    using P = StationEnginePolicy;
    assert(P::connectAdmission(true, false, true, false, true, true, false) == ConnectAdmission::RadioBlocked);
    assert(P::connectAdmission(false, true, true, false, true, true, false) == ConnectAdmission::SessionBusy);
    assert(P::connectAdmission(false, false, false, false, true, true, false) == ConnectAdmission::SessionBusy);
    assert(P::connectAdmission(false, false, true, true, true, true, false) == ConnectAdmission::ScanFailed);
    assert(P::connectAdmission(false, false, true, false, false, true, false) == ConnectAdmission::NetworkDisabled);
    assert(P::connectAdmission(false, false, true, false, true, false, false) == ConnectAdmission::ScanPending);
    assert(P::connectAdmission(false, false, true, false, true, true, true) == ConnectAdmission::ScanPending);
    assert(P::connectAdmission(false, false, true, false, true, true, false) == ConnectAdmission::Ready);

    assert(P::scanAdmission(false, true, false, false) == ScanAdmission::NetworkDisabled);
    assert(P::scanAdmission(true, false, false, false) == ScanAdmission::QuickScanUnavailable);
    assert(P::scanAdmission(true, true, true, false) == ScanAdmission::RadioBlocked);
    assert(P::scanAdmission(true, true, false, true) == ScanAdmission::Busy);
    assert(P::scanAdmission(true, true, false, false) == ScanAdmission::Ready);
    // Preserve the control path's historical rejection precedence.
    assert(P::scanAdmission(false, false, true, true) == ScanAdmission::NetworkDisabled);

    const unsigned char validConnect[] = {3, 1, 2, 3, 4, 5, 6, 7, 'a', 'b', 'c'};
    assert(P::validConnectRequest(0, 11, validConnect));
    assert(P::validConnectRequest(1, 11, validConnect));
    assert(!P::validConnectRequest(2, 11, validConnect));
    assert(!P::validConnectRequest(0, 10, validConnect));
    const unsigned char invalidLength[] = {0, 0, 0};
    assert(!P::validConnectRequest(0, 3, invalidLength));
    const unsigned char invalidBSSID[] = {1, 0, 1, 0, 0, 0, 0, 0, 'x'};
    assert(!P::validConnectRequest(0, 9, invalidBSSID));
    const unsigned char invalidSecurity[] = {1, 2, 2, 0, 0, 0, 0, 0, 'x'};
    assert(!P::validConnectRequest(0, 9, invalidSecurity));

    assert(P::securityOperationAllowed(true, false, true, true));
    assert(!P::securityOperationAllowed(false, false, true, true));
    assert(!P::securityOperationAllowed(true, true, true, true));
    assert(!P::securityOperationAllowed(true, false, false, true));
    assert(!P::securityOperationAllowed(true, false, true, false));

    using TestBSS = Ath10kWireless::BSSCandidateSnapshot;
    const unsigned char targetBSSID[6] = {2, 1, 2, 3, 4, 5};
    const unsigned char targetSSID[3] = {'a', 'p', '1'};
    TestBSS ap {};
    for (unsigned i = 0; i < 6; ++i) ap.bssid[i] = targetBSSID[i];
    for (unsigned i = 0; i < 3; ++i) ap.ssid[i] = targetSSID[i];
    ap.ssidLength = 3;
    BSSCandidateQuery query {targetBSSID, targetSSID, 3, false};
    assert(Ath10kWireless::matchesBSSCandidate(query, ap));
    ap.ssid[1] = 'x';
    assert(!Ath10kWireless::matchesBSSCandidate(query, ap));
    ap.ssid[1] = 'p';
    ap.hidden = true;
    ap.ssidLength = 0;
    query.allowHiddenSSID = false;
    assert(!Ath10kWireless::matchesBSSCandidate(query, ap));
    query.allowHiddenSSID = true;
    assert(Ath10kWireless::matchesBSSCandidate(query, ap));
    const unsigned char multicastBSSID[6] = {1, 1, 2, 3, 4, 5};
    query.bssid = multicastBSSID;
    assert(!Ath10kWireless::matchesBSSCandidate(query, ap));
    query.bssid = targetBSSID;
    query.ssidLength = 33;
    assert(!Ath10kWireless::matchesBSSCandidate(query, ap));
}
