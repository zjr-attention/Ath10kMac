from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AdapterWiringTests(unittest.TestCase):
    def test_rx_reserve_timer_context_forward_declaration_is_global_not_nested(self):
        header = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()
        declaration = "class Ath10kRXReserveTimerContext;"
        self.assertEqual(header.count(declaration), 1)
        class_start = header.index("class Ath10kPCIDevice :")
        self.assertLess(header.index(declaration), class_start)
        class_body = header[class_start:]
        self.assertNotIn(declaration, class_body)
        self.assertIn("Ath10kRXReserveTimerContext *_rxReserveTimerContext", class_body)

    def test_runtime_irq_source_add_failure_can_be_retried(self):
        runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        body = runtime.split("const char *Ath10kPCIDevice::startRuntimeWorkerIRQ", 1)[1].split(
            "void Ath10kPCIDevice::stopRuntimeWorkerIRQ", 1
        )[0]
        self.assertIn("if (_runtimeIRQ && _runtimeIRQAdded)", body)
        self.assertIn("if (!_runtimeIRQAdded)", body)
        self.assertIn("addEventSource(_runtimeIRQ)", body)
        self.assertIn("_runtimeIRQAdded = true", body)
        self.assertIn("if (!_runtimeIRQ) {", body)

    def test_intx_cause_read_failure_is_fail_closed_and_schedules_teardown(self):
        runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        filter_body = runtime.split("bool Ath10kPCIDevice::runtimeIRQFilter", 1)[1].split(
            "const char *Ath10kPCIDevice::startRuntimeWorkerIRQ", 1
        )[0]
        action_body = runtime.split("void Ath10kPCIDevice::runtimeIRQAction", 1)[1].split(
            "// Reserve worker", 1
        )[0]
        failure = filter_body.split("if (causeResult != Ath10kRegisterIO::AccessResult::Granted)", 1)[1].split(
            "if (cause ==", 1
        )[0]
        all_ones = filter_body.split("if (cause == 0xffffffffu)", 1)[1].split(
            "if (!(cause &", 1
        )[0]
        self.assertIn("_runtimeIRQMaskFailed = true", failure)
        self.assertIn("return true", failure)
        self.assertIn("_runtimeIRQMaskFailed = true", all_ones)
        self.assertIn("return true", all_ones)
        self.assertIn('endWMIRuntime("runtime-irq-mask")', action_body)

    def test_intx_mask_transaction_is_ordered_and_fail_fast(self):
        runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        body = runtime.split(
            "Ath10kRegisterIO::AccessResult Ath10kPCIDevice::maskRuntimeWorkerIRQLockedResult()", 1
        )[1].split("bool Ath10kPCIDevice::maskRuntimeWorkerIRQLocked()", 1)[0]
        operations = [
            "kPCIeIntrEnableAddress), 0)",
            "kPCIeIntrClearAddress), Ath10k::kPCIeIntrFirmwareMask",
            "kCoreCtrlAddress), core)",
            "kCoreCtrlAddress), core & ~Ath10k::kCoreCtrlPCIeReg31Mask)",
            "kPCIeIntrEnableAddress), flush)",
        ]
        positions = [body.index(op) for op in operations]
        self.assertEqual(positions, sorted(positions))
        self.assertGreaterEqual(body.count("return result;"), 4)
        self.assertIn("return flush == 0 ?", body)

    def test_irq_lock_order_has_no_wake_to_irq_reverse_nesting(self):
        runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        # The filter takes IRQ lock before RegisterIO's access hook takes wake
        # lock. Runtime power methods use wake lock but do not nest IRQ lock.
        filter_body = runtime.split("bool Ath10kPCIDevice::runtimeIRQFilter", 1)[1].split(
            "const char *Ath10kPCIDevice::startRuntimeWorkerIRQ", 1
        )[0]
        self.assertLess(filter_body.index("_runtimeIRQLock"), filter_body.index("_regs.read32Result("))
        power_body = runtime.split("bool Ath10kPCIDevice::finishRuntimePower", 1)[1].split(
            "// MSI/INTx top half", 1
        )[0]
        self.assertNotIn("_runtimeIRQLock", power_body)

    def test_intx_cause_read_outcomes_are_counted_without_changing_fail_closed_policy(self):
        runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        header = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()
        body = runtime.split("bool Ath10kPCIDevice::runtimeIRQFilter", 1)[1].split(
            "const char *Ath10kPCIDevice::startRuntimeWorkerIRQ", 1
        )[0]
        self.assertIn("read32Result(", body)
        for outcome in ("Deferred", "Denied", "Fault"):
            self.assertIn(f"AccessResult::{outcome}", body)
            self.assertIn(f"_runtimeIRQIntxCause{outcome}Count", header)
        self.assertIn("_runtimeIRQMaskFailed = true", body)
        self.assertIn("return true", body)

    def test_intx_counters_refresh_from_workloop_diagnostics_not_filter(self):
        device = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
        runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        publisher = device.split("void Ath10kPCIDevice::publishWMIRuntimeProperties()", 1)[1].split("\n}", 1)[0]
        self.assertIn('setProperty("Ath10kINTxOwnedCount"', publisher)
        self.assertIn("publishWMIRuntimeProperties();", device)
        filter_body = runtime.split("bool Ath10kPCIDevice::runtimeIRQFilter", 1)[1].split("const char *Ath10kPCIDevice::startRuntimeWorkerIRQ", 1)[0]
        self.assertNotIn("setProperty(", filter_body)

    def test_intx_diagnostic_counters_are_published(self):
        header = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()
        runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        diagnostics = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
        counters = {
            "CauseReadFailure": "_runtimeIRQIntxCauseReadFailureCount",
            "CauseDeferred": "_runtimeIRQIntxCauseDeferredCount",
            "CauseDenied": "_runtimeIRQIntxCauseDeniedCount",
            "CauseFault": "_runtimeIRQIntxCauseFaultCount",
            "CauseAllOnes": "_runtimeIRQIntxCauseAllOnesCount",
            "NotOurs": "_runtimeIRQIntxNotOursCount",
            "Owned": "_runtimeIRQIntxOwnedCount",
            "MaskFailure": "_runtimeIRQIntxMaskFailureCount",
        }
        for suffix, field in counters.items():
            self.assertIn(field, header)
            self.assertIn(field, runtime)
            self.assertIn(f'Ath10kINTx{suffix}Count', diagnostics)

    def test_bss_candidate_lookup_is_owned_by_platform_neutral_engine(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("struct BSSCandidateSnapshot", station)
        self.assertIn("BSSSelectionEngine::findCandidateIndex", source)
        self.assertIn("query, cache.entries, cache.count", source)
        self.assertIn("snapshot.hidden = entry.hidden", source)
        self.assertNotIn("BSSSelectionEngine::findCandidate(", source)

    def test_bss_basic_snapshot_policy_is_used_for_selection(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("struct BSSBasicSnapshot", station)
        self.assertIn("struct BSSBasicPolicy", station)
        self.assertIn("BSSBasicPolicy::classify(basic)", source)
        self.assertIn("basic.receiveChannel", source)
        self.assertIn("basic.advertisedChannel", source)

    def test_association_phy_constraints_are_computed_by_station_engine(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("struct AssociationPHYInput", station)
        self.assertIn("struct AssociationPHYResult", station)
        self.assertIn("struct AssociationPHYPolicy", station)
        self.assertIn("AssociationPHYPolicy::constrain(associationInput)", source)
        self.assertIn("AssociationTransaction::validate(responseSnapshot)", source)
        self.assertIn("responseSnapshot.operatingModePresent = responseOM", source)
        self.assertIn("AssociationOperatingModePolicy::evaluate", source)
        self.assertIn("recordAPOperatingMode(s, associationOperatingMode)", source)
        self.assertIn("associationOperatingMode = transaction.operatingMode", source)
        self.assertIn("AssociationTransaction::Error::ChannelCapabilityChanged", source)
        self.assertIn("AssociationTransaction::Error::CapabilityChanged", source)
        # Association response validation must no longer hand-roll the MCS
        # subset, VHT map intersection, or final NSS loops in the adapter.
        response_start = source.index("WMIBSS responseAP = s.ap")
        response_end = source.index("s.ap = responseAP", response_start)
        response = source[response_start:response_end]
        self.assertNotIn("intersectVHTMap(", response)
        self.assertNotIn("offeredHTMask &", response)
        self.assertNotIn("for (UInt32 i = 0; i < offeredNSS", response)
        # Association IEs and rates are staged; the selected BSS is committed
        # only after PHY validation and result application have succeeded.
        self.assertIn("WMIBSS responseAP = s.ap", source)
        self.assertIn("projectBSSPHY(responseAP)", response)
        self.assertIn("s.ap = responseAP", source)
        self.assertLess(source.index("applyPHYNegotiationResult(s, constrainedPHY)"),
                        source.index("s.ap = responseAP"))

    def test_association_legacy_rate_set_is_filtered_by_station_engine(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("static inline SetResult filter(", station)
        self.assertIn("LegacyRatePolicy::filter(\n                responseRates", source)
        self.assertIn("responseSnapshot.legacyRatesAccepted = legacyRatesAccepted", source)
        response_start = source.index("if (subtype == 0x10 && s.stage == LinkStage::Assoc")
        response_end = source.index("s.ap = responseAP", response_start)
        response = source[response_start:response_end]
        self.assertNotIn("LegacyRatePolicy::classify(v[i]", response)

    def test_association_rsn_compatibility_is_decided_by_station_transaction(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("RSNCompatibilityPolicy::associationAccepted(", station)
        self.assertIn("responseSnapshot.securityRequired = s.secure", source)
        self.assertIn("responseSnapshot.rsnPresent = rsnSeen", source)
        self.assertIn("responseSnapshot.security = responseSecurity", source)
        self.assertIn("AssociationTransaction::Error::SecurityRejected", source)
        response_start = source.index("if (subtype == 0x10 && s.stage == LinkStage::Assoc")
        response_end = source.index("s.ap = responseAP", response_start)
        response = source[response_start:response_end]
        self.assertNotIn("supportsWPA2PSKCCMP(security)", response)
        self.assertIn("s.ap = responseAP", source)
        self.assertLess(source.index("AssociationTransaction::validate(responseSnapshot)"),
                        source.index("s.ap = responseAP"))

    def test_association_edca_parameters_are_validated_by_station_policy(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("struct AssociationQoSSnapshot", station)
        self.assertIn("struct AssociationQoSPolicy", station)
        self.assertIn("AssociationQoSPolicy::validate(response.qos)", station)
        self.assertIn("responseSnapshot.qos.present = responseWMM || responseEDCA", source)
        self.assertIn("responseSnapshot.qos.parameterSetCount = responseCount", source)
        self.assertIn("responseSnapshot.qos.accessCategories[i] = responseAC[i]", source)
        self.assertIn("AssociationTransaction::Error::QoSParametersRejected", source)
        self.assertNotIn("qosParametersAccepted", station + source)

    def test_association_response_capability_requirements_use_station_policy(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("struct AssociationResponsePolicy", station)
        self.assertIn("AssociationResponsePolicy::validate(", source)
        self.assertNotIn("if (!ht || !(responseWMM || responseEDCA) || (s.vhtEnabled && !vht))", source)

    def test_association_fixed_fields_are_validated_by_station_policy(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("struct AssociationAdmissionPolicy", station)
        self.assertIn("AssociationAdmissionPolicy::evaluate(", source)
        self.assertIn("const UInt16 aid = admission.aid", source)
        self.assertLess(source.index("AssociationAdmissionPolicy::evaluate("),
                        source.index("// Validate all response IEs before accepting the AID."))

    def test_association_acceptance_uses_typed_station_transaction(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("struct AssociationResponseSnapshot", station)
        self.assertIn("struct AssociationTransaction", station)
        self.assertIn("AssociationTransaction::validate(responseSnapshot)", source)
        self.assertIn("responseSnapshot.requirements = responseRequirements", source)
        self.assertIn("responseSnapshot.phy = associationPHY", source)
        self.assertIn("AssociationTransaction::Error::ChannelCapabilityChanged", source)
        self.assertIn("AssociationTransaction::Error::CapabilityChanged", source)
        self.assertIn("AssociationTransaction::Error::HTNotConfirmed", source)
        self.assertLess(source.index("AssociationTransaction::validate("), source.index("s.ap = responseAP"))
        self.assertLess(source.index("applyPHYNegotiationResult(s, constrainedPHY)"), source.index("s.ap = responseAP"))

    def test_phy_negotiation_consumes_platform_neutral_snapshot(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("struct BSSPHYSnapshot", station)
        self.assertIn("projectBSSPHY(const WMIBSS &entry)", source)
        self.assertIn("negotiateHighThroughput(\n    const State &s, const Ath10kWireless::BSSPHYSnapshot &a)", source)
        self.assertIn("struct BSSPHYNegotiationResult", station)
        self.assertIn("const State &s", source[source.index("negotiateHighThroughput("):source.index("inline void applyPHYNegotiationResult")])
        self.assertIn("State &s, const Ath10kWireless::BSSPHYNegotiationResult &r", source)
        self.assertIn("applyPHYNegotiationResult(s, phyResult)", source)
        self.assertIn("VHTMCSMapPolicy::localMap(", source)
        self.assertIn("VHTMCSMapPolicy::negotiatedNSS(", source)
        self.assertIn("HTMCSMapPolicy::negotiatedStreams(", source)
        self.assertNotIn("if ((a.ht[15] & 3) == 3)", source)
        self.assertIn("const auto phyResult = negotiateHighThroughput(s, projectBSSPHY(s.ap))", source)
        self.assertNotIn("const auto &a = s.ap", source)
        self.assertIn("(s.localHT & s.peerHT & 2) != 0", source)

    def test_bss_selection_uses_shared_validate_then_commit_transaction(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("struct BSSSelectionTransaction", station)
        self.assertIn("BSSSelectionTransaction::validateAndCommitResult", source)
        self.assertIn("validateBSSSelection(staged, cache)", source)
        self.assertIn("commitBSSSelection(s, staged)", source)

    def test_bss_selection_returns_typed_result_with_legacy_error_mapping(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        control = (ROOT / "src/control/Ath10kUserClient.cpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("struct BSSSelectionResult", station)
        self.assertIn("validateAndCommitResult", source)
        self.assertIn("BSSSelectionResult::Error::UnsupportedChannel", source)
        self.assertIn("selection.succeeded()", control)
        self.assertIn("selection.legacyReason", control)
        self.assertIn("BSSSelectionTransaction::validateAndCommitResult", control)
        self.assertNotIn("Ath10k::commitBSSSelection(s, candidate)", control)
        self.assertIn('"bss-channel-unsupported"', source)
        self.assertIn('"configured-bss-not-found"', source)

    def test_bss_channel_validation_uses_shared_channel_policy(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("struct BSSChannelPolicy", station)
        self.assertIn("BSSChannelPolicy::classify", source)
        self.assertIn('BSSSelectionResult::Error::UnsupportedChannel, "bss-channel-unsupported"', source)
        self.assertIn('BSSSelectionResult::Error::ChannelBandMismatch, "bss-channel-band-mismatch"', source)
        self.assertIn('BSSSelectionResult::Error::DFSUnsupported, "dfs-connection-not-supported"', source)

    def test_station_power_limit_uses_shared_bss_power_policy(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("struct BSSPowerPolicy", station)
        self.assertIn("BSSPowerPolicy::limit", source)
        self.assertNotIn("const UInt32 reduction = 2u * s.powerConstraintDb", source)

    def test_bss_and_assoc_rate_validation_use_shared_legacy_rate_policy(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("struct LegacyRatePolicy", station)
        self.assertIn("LegacyRatePolicy::classify(ap.rates[j]", source)
        self.assertIn("LegacyRatePolicy::filter(\n                responseRates", source)
        self.assertNotIn("inline bool supportedLegacyRate", source)
        self.assertIn("UnsupportedBasic", station)
        self.assertIn("UnsupportedOptional", station)

    def test_connection_phy_negotiation_uses_shared_ht_and_phy_policies(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("HTMCSMapPolicy::validateBasic", source)
        self.assertIn("HTMCSMapPolicy::commonRates", source)
        self.assertIn("PHYCapabilityPolicy::shortGIHT", source)
        self.assertIn("PHYCapabilityPolicy::shortGIVHT", source)
        self.assertIn("PHYCapabilityPolicy::negotiatedWidth", source)
        self.assertIn("struct HTMCSMapPolicy", station)
        self.assertIn("struct PHYCapabilityPolicy", station)

    def test_connection_phy_negotiation_uses_shared_vht_map_policy(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        station = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        self.assertIn("Ath10kWireless::VHTMCSMapPolicy::intersect", source)
        self.assertIn("Ath10kWireless::VHTMCSMapPolicy::validateBasic", source)
        self.assertIn("struct VHTMCSMapPolicy", station)
        self.assertNotIn("inline UInt16 intersectVHTMap(UInt16 a, UInt16 b)\n{\n    UInt16 result", source)

    def test_vht_basic_stream_relaxation_is_default_with_strict_opt_out(self):
        source = (ROOT / "src/kext/Ath10kConnection.hpp").read_text()
        makefile = (ROOT / "Makefile").read_text()
        self.assertIn("#define ATH10K_VHT_RELAX_BASIC_STREAMS 1", source)
        self.assertIn("VHT_RELAX_BASIC ?= 1", makefile)
        self.assertIn('"vht-basic-streams-relaxed"', source)

    def test_ethernet_claim_occurs_only_after_successful_attach(self):
        source = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()
        attach = source.index("const bool attached = attachInterface")
        claim = source.index("_ethernetAdapter.interfaceDidAttach()")
        self.assertLess(attach, claim)
        self.assertIn("if (!attached)", source[attach:claim])

    def test_ownership_released_during_stop_and_free(self):
        source = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
        release = "_ethernetAdapter.interfaceWillDetach()"
        self.assertEqual(source.count(release), 2)
        stop = source[source.index("void Ath10kPCIDevice::stop("):source.index("void Ath10kPCIDevice::free()")]
        free = source[source.index("void Ath10kPCIDevice::free()") :]
        self.assertLess(stop.index(release), stop.index("detachInterface(_networkInterface, true)"))
        self.assertIn(release, free)


    def test_ethernet_controller_delegates_presentation_policy(self):
        source = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()
        policy = (ROOT / "src/network/Ath10kAdapter.hpp").read_text()
        self.assertIn("EthernetAdapterPolicy::kModelName", source)
        self.assertIn("EthernetAdapterPolicy::features(", source)
        self.assertIn("EthernetMediumPolicy::supports(", source)
        self.assertIn("EthernetMediumPolicy::type(", source)
        self.assertIn("EthernetMediumPolicy::speed()", source)
        self.assertIn("class EthernetAdapterPolicy", policy)
        self.assertIn("class EthernetMediumPolicy", policy)
        self.assertNotIn("IOEthernetController", policy)

    def test_interface_lifecycle_owns_independent_enable_intents(self):
        adapter = (ROOT / "src/network/Ath10kAdapter.hpp").read_text()
        network = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()
        header = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()
        self.assertIn("class EthernetInterfaceLifecycle", adapter)
        self.assertIn("_ethernetAdapter.setEnableIntent(enabled, userIntent)", network)
        self.assertIn("_ethernetAdapter.interfaceEnabled()", network)
        self.assertIn("_ethernetAdapter.wifiEnabled()", network)
        self.assertIn("_ethernetAdapter.networkEnabled()", header)
        self.assertNotIn("_networkEnabled", header)
        self.assertNotIn("_wifiEnabled", header)

    def test_link_admission_policy_is_used_without_moving_side_effects(self):
        adapter = (ROOT / "src/network/Ath10kAdapter.hpp").read_text()
        network = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()
        self.assertIn("class EthernetLinkPolicy", adapter)
        self.assertIn("EthernetLinkPolicy::admitted(", network)
        # Runtime side effects remain in the IOKit controller method.
        link = network[network.index("void Ath10kPCIDevice::networkLink(bool up)"):]
        self.assertIn("flushNetworkRX()", link)
        self.assertIn("setLinkStatus(", link)
        self.assertIn("getOutputQueue()->stop()", link)
        self.assertIn("getOutputQueue()->start()", link)

    def test_link_state_owns_transition_bookkeeping_and_preserves_down_cleanup(self):
        adapter = (ROOT / "src/network/Ath10kAdapter.hpp").read_text()
        header = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()
        network = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()
        self.assertIn("class EthernetLinkState", adapter)
        self.assertIn("EthernetAdapter<mbuf_t, Ath10k::kRXReserveCapacity> _ethernetAdapter", header)
        self.assertNotIn("bool _networkLinkUp", header)
        link = network[network.index("void Ath10kPCIDevice::networkLink(bool up)"):]
        self.assertLess(link.index("flushNetworkRX()"), link.index("_ethernetAdapter.transitionLink(up)"))
        self.assertIn("setLinkStatus(", link)
        self.assertIn("_ethernetAdapter.transitionLink(up)", link)

    def test_interface_property_publication_uses_shared_contract(self):
        source = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()
        policy = (ROOT / "src/network/Ath10kAdapter.hpp").read_text()
        self.assertIn("class EthernetInterfaceProperties", policy)
        self.assertIn("Properties::kModelKey", source)
        self.assertIn("Properties::kInterfaceNameKey", source)
        self.assertIn("Properties::kUserVisibleNameKey", source)
        self.assertIn("Properties::kProductNameKey", source)
        self.assertNotIn('setProperty("IOInterfaceName",', source)
        self.assertNotIn('setProperty("IOModel",', source)
        self.assertNotIn('setProperty("IOUserVisibleName",', source)
        self.assertNotIn('setProperty("Product Name",', source)

    def test_ethernet_capability_policy_gates_promiscuous_and_multicast(self):
        adapter = (ROOT / "src/network/Ath10kAdapter.hpp").read_text()
        network = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()
        self.assertIn("class EthernetCapabilityPolicy", adapter)
        self.assertIn("supportsPromiscuousMode(active)", network)
        self.assertIn("supportsMulticastFiltering()", network)
        self.assertIn("validMulticastListArguments(count, list != nullptr)", network)
        # Firmware-facing mutation remains serialized by the existing WMI gate.
        self.assertIn("runAction(multicastAction", network)
        self.assertIn("_connection.multicast.configure", network)

    def test_rx_destination_filter_delegates_policy_without_moving_table_ownership(self):
        policy = (ROOT / "src/network/Ath10kAdapter.hpp").read_text()
        multicast = (ROOT / "src/kext/Ath10kMulticast.hpp").read_text()
        self.assertIn("class EthernetRxFilterPolicy", policy)
        self.assertIn("EthernetRxFilterPolicy::accepts(", multicast)
        self.assertIn("UInt8 addresses[capacity][6]", multicast)
        self.assertIn("UInt32 dropped = 0", multicast)
        self.assertIn("UInt32 overflow = 0", multicast)
        self.assertIn("bool configure(const UInt8 *list, UInt32 n)", multicast)

    def test_ethernet_adapter_facade_is_single_controller_state_owner(self):
        header = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()
        adapter = (ROOT / "src/network/Ath10kAdapter.hpp").read_text()
        self.assertIn("class EthernetAdapter", adapter)
        self.assertIn("AdapterOwnership &_ownership", adapter)
        self.assertIn("EthernetAdapterLease _lease", adapter)
        self.assertIn("AdapterOwnership _adapterOwnership", header)
        self.assertIn("EthernetAdapter<mbuf_t, Ath10k::kRXReserveCapacity> _ethernetAdapter {_adapterOwnership}", header)
        self.assertIn("EthernetInterfaceLifecycle _interfaceLifecycle", adapter)
        self.assertIn("EthernetLinkState _linkState", adapter)
        self.assertIn("bool interfaceDidAttach()", adapter)
        self.assertIn("bool interfaceWillDetach()", adapter)
        self.assertIn("bool _interfaceAttached = false", adapter)
        self.assertEqual(header.count("EthernetAdapter<mbuf_t, Ath10k::kRXReserveCapacity> _ethernetAdapter"), 1)
        self.assertNotIn("EthernetInterfaceLifecycle _interfaceLifecycle", header)
        self.assertNotIn("EthernetLinkState _networkLinkState", header)

    def test_boundary_audit_documents_deferred_cross_layer_ownership(self):
        audit = (ROOT / "src/network/ethernet/BOUNDARY-AUDIT.md").read_text()
        header = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()
        self.assertIn("`_networkInterface`", audit)
        self.assertIn("RX reserve runtime resource bundle", audit)
        self.assertIn("`_dataBuffers`", audit)
        self.assertIn("`_connection`", audit)
        self.assertIn("`_adapterOwnership`", audit)
        # The audit must not accidentally move IOKit or DMA ownership.
        self.assertIn("IONetworkInterface *_networkInterface", header)
        self.assertIn("DataBuffers _dataBuffers", header)
        self.assertIn("AdapterOwnership _adapterOwnership", header)

    def test_rx_delivery_bookkeeping_is_owned_by_ethernet_adapter(self):
        adapter = (ROOT / "src/network/Ath10kAdapter.hpp").read_text()
        header = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()
        device = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
        network = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()
        self.assertIn("class EthernetRxDeliveryState", adapter)
        self.assertIn("EthernetRxDeliveryState _rxDelivery", adapter)
        self.assertIn("_ethernetAdapter.setRXBatchEnabled(ATH10K_RX_BATCH)", device)
        self.assertIn("_ethernetAdapter.rxBatchEnabled()", network)
        self.assertIn("_ethernetAdapter.noteRXPacketQueued(Ath10k::kRXDeliveryBatchLimit)", network)
        self.assertIn("_ethernetAdapter.takeRXQueuedForFlush()", network)
        self.assertNotIn("_rxDeliveryBatch", header)
        self.assertNotIn("_rxDeliveryQueued", header)
        self.assertIn("flushInputQueue()", network)
        self.assertIn("inputPacket(packet, length", network)
        device_runtime = device[device.index("const char *Ath10kPCIDevice::serviceRuntime()"):]
        self.assertLess(device_runtime.index("flushNetworkRX();"),
                        device_runtime.index("_ethernetAdapter.setRXBatchEnabled(false)"))


    def test_rx_reserve_prepare_rolls_back_partial_resource_sets(self):
        runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        reserve = runtime[runtime.index("bool Ath10kPCIDevice::prepareRXReserve()"):
                          runtime.index("void Ath10kPCIDevice::refillRXReserve()")]
        self.assertIn("auto rollback = [this]()", reserve)
        self.assertIn("return rollback()", reserve)
        self.assertIn("if (!_rxReserveRuntime.arm(10))", reserve)
        runtime_owner = (ROOT / "src/runtime/Ath10kRXReserveRuntime.hpp").read_text()
        self.assertIn("_workLoop->addEventSource(_timer)", runtime_owner)
        self.assertIn("_eventSourceAdded = true", runtime_owner)
        test = (ROOT / "tests/test_rx_reserve.cpp").read_text()
        for failure in ("failLockAllocation", "failWorkLoopAllocation", "failTimerCreation",
                        "failEventSourceAdd", "failTimerArm"):
            self.assertIn(failure, test)
        self.assertIn("assert(retry.prepareRXReserve())", test)

    def test_rx_reserve_teardown_drains_both_consumer_workloops_before_free(self):
        runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        device = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
        release = runtime[runtime.index("void Ath10kPCIDevice::releaseRXReserve()") :]
        runtime_owner = (ROOT / "src/runtime/Ath10kRXReserveRuntime.hpp").read_text()
        self.assertIn("_workLoop->runAction(barrierAction, owner)", runtime_owner)
        self.assertIn("stopTimer();\n        if (!pause())", runtime_owner)
        self.assertIn("return _rxReserveRuntime.drain(this);", runtime)
        self.assertIn("_phase != Phase::Releasing || !_drained", runtime_owner)
        self.assertIn("if (_workLoop && _workLoop->runAction(barrierAction, owner) != kIOReturnSuccess)", runtime_owner)
        self.assertIn("Ath10kRXReserveRuntime(const Ath10kRXReserveRuntime &) = delete", runtime_owner)
        self.assertIn("++_reserveHits", runtime_owner)
        self.assertIn("++_reserveMisses", runtime_owner)
        self.assertIn("_timer->release()", runtime_owner)
        self.assertIn("_workLoop->release()", runtime_owner)
        self.assertIn("IOSimpleLockFree(_lock)", runtime_owner)
        self.assertLess(release.index("pauseRXReserve()"), release.index("_rxReserveRuntime.releasePackets("))
        self.assertLess(release.index("_rxReserveRuntime.releasePackets("), release.index("_rxReserveRuntime.releaseHandles()"))
        for method in ("void Ath10kPCIDevice::stop(", "void Ath10kPCIDevice::free()"):
            body = device[device.index(method):]
            self.assertLess(body.index("releaseWMIRuntime()"), body.index("releaseRXReserve()"))
        runtime_stop = device[device.index("void Ath10kPCIDevice::endWMIRuntime("):]
        self.assertLess(runtime_stop.index("pauseRXReserve()"), runtime_stop.index("_wmiLive.active = false"))

    def test_rx_reserve_runtime_owns_platform_handles(self):
        adapter = (ROOT / "src/network/Ath10kAdapter.hpp").read_text()
        header = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()
        runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        runtime_owner = (ROOT / "src/runtime/Ath10kRXReserveRuntime.hpp").read_text()
        self.assertIn("class Ath10kRXReserveRuntime", runtime_owner)
        self.assertIn("IOWorkLoop *_workLoop", runtime_owner)
        self.assertIn("IOTimerEventSource *_timer", runtime_owner)
        self.assertIn("IOSimpleLock *_lock", runtime_owner)
        self.assertIn("_rxReserveRuntime.beginPrepare()", runtime)
        self.assertIn("bool activate()", runtime_owner)
        self.assertIn("_rxReserveRuntime.beginRelease()", runtime)
        self.assertIn("_rxReserveRuntime.drain(this)", runtime)
        self.assertIn("_rxReserveRuntime.timerFired(", runtime)
        self.assertNotIn("stopRXReserve", runtime)
        self.assertIn("_rxReserveRuntime.releaseHandles()", runtime)
        self.assertIn("bool lockReserve()", runtime_owner)
        self.assertIn("void unlockReserve()", runtime_owner)
        self.assertIn("bool ownsTimer(IOTimerEventSource *timer)", runtime_owner)
        self.assertIn("bool rearm(UInt32 milliseconds)", runtime_owner)
        self.assertIn("void stopTimer()", runtime_owner)
        self.assertNotIn("IOSimpleLock *lock() const", runtime_owner)
        self.assertNotIn("IOTimerEventSource *timer() const", runtime_owner)
        self.assertNotIn("IOWorkLoop *workLoop() const", runtime_owner)
        network = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()
        self.assertIn("_rxReserveRuntime.snapshot(", network)
        self.assertNotIn("_rxReserveRuntime.lockReserve()", network)
        self.assertIn("void timerFired(IOTimerEventSource *timer", runtime_owner)
        self.assertIn("_count < lowWater", runtime_owner)
        self.assertIn("[self]() { self->refillRXReserve(); }", runtime)
        self.assertIn("class Ath10kRXReserveTimerContext : public OSObject", runtime)
        self.assertIn("OSDefineMetaClassAndStructors(Ath10kRXReserveTimerContext, OSObject)", runtime)
        self.assertIn("_rxReserveRuntime.prepare(_rxReserveTimerContext, rxReserveTimerFired)", runtime)
        callback = runtime[runtime.index("void Ath10kPCIDevice::rxReserveTimerFired("):runtime.index("mbuf_t Ath10kPCIDevice::takeRXPacket(")]
        self.assertIn("OSDynamicCast(Ath10kRXReserveTimerContext, owner)", callback)
        self.assertNotIn("OSDynamicCast(Ath10kPCIDevice, owner)", callback)
        self.assertIn("_rxReserveTimerContext->device = nullptr", runtime)
        release_reserve = runtime[runtime.index("void Ath10kPCIDevice::releaseRXReserve()"):]
        self.assertLess(release_reserve.index("_rxReserveRuntime.releaseHandles()"),
                        release_reserve.index("_rxReserveTimerContext->release()"))
        self.assertNotIn("rearm(", callback)
        self.assertNotIn("_rxReserveRuntime.lock()", runtime)
        self.assertNotIn("_rxReserveRuntime.timer()", runtime)
        self.assertNotIn("_rxReserveRuntime.workLoop()", runtime)
        self.assertIn("Ath10kRXReserveRuntime<mbuf_t, Ath10k::kRXReserveCapacity> _rxReserveRuntime", header)
        self.assertIn("Ath10kRXReserveTimerContext *_rxReserveTimerContext", header)
        self.assertNotIn("IOWorkLoop *_rxReserveWorkLoop", header)
        self.assertNotIn("EthernetRxReserveState<Packet, ReserveCapacity> _rxReserve", adapter)

    def test_airport_is_reserved_but_not_started(self):
        adapter = (ROOT / "src/network/Ath10kAdapter.hpp").read_text()
        self.assertIn("Airport = 2", adapter)
        self.assertNotIn("IO80211Controller", adapter)

    def test_rx_reserve_storage_is_owned_by_runtime(self):
        adapter = (ROOT / "src/network/Ath10kAdapter.hpp").read_text()
        header = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()
        runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        self.assertNotIn("EthernetRxReserveState<Packet, ReserveCapacity> _rxReserve", adapter)
        self.assertIn("EthernetAdapter<mbuf_t, Ath10k::kRXReserveCapacity> _ethernetAdapter", header)
        self.assertNotIn("mbuf_t _rxReserve[", header)
        self.assertNotIn("UInt32 _rxReserveCount", header)
        runtime_owner = (ROOT / "src/runtime/Ath10kRXReserveRuntime.hpp").read_text()
        self.assertIn("_packets[_count++] = packet", runtime_owner)
        self.assertIn("Packet popLocked()", runtime_owner)
        self.assertNotIn("_ethernetAdapter.rxReserve()", runtime)
        self.assertIn("_rxReserveRuntime.refill(", runtime)
        self.assertIn("_rxReserveRuntime.take(", runtime)
        self.assertIn("void refill(UInt32 budget", runtime_owner)
        self.assertIn("Packet take(UInt32 length", runtime_owner)
        self.assertIn("!delegate.validateRXReservePacket(packet, frameSize)", runtime_owner)
        self.assertIn("return delegate.allocateRXReservePacket(length);", runtime_owner)
        # Allocation/free callbacks must remain outside the reserve spin lock.
        refill = runtime_owner[runtime_owner.index("void refill(UInt32 budget"):runtime_owner.index("Packet take(UInt32 length")]
        self.assertLess(refill.index("unlockReserve();\n            if (full)"), refill.index("delegate.allocateRXReservePacket(frameSize)"))
        self.assertIn("delegate.freeRXReservePacket(packet)", refill)

    def test_station_engine_policy_owns_connect_admission(self):
        policy = (ROOT / "src/wireless/Ath10kStationEngine.hpp").read_text()
        control = (ROOT / "src/control/Ath10kUserClient.cpp").read_text()
        makefile = (ROOT / "Makefile").read_text()
        self.assertIn("struct StationEnginePolicy", policy)
        self.assertIn("ConnectAdmission connectAdmission(", policy)
        self.assertIn("ScanAdmission scanAdmission(", policy)
        self.assertIn("validConnectRequest(", policy)
        self.assertIn("securityOperationAllowed(", policy)
        self.assertIn("StationEnginePolicy::connectAdmission(", control)
        self.assertIn("StationEnginePolicy::scanAdmission(", control)
        self.assertIn("StationEnginePolicy::validConnectRequest(", control)
        self.assertIn("StationEnginePolicy::securityOperationAllowed(", control)
        scan_block = control[control.index('if (r.operation == Scan)'):control.index('if (r.operation == Connect)')]
        self.assertNotIn('if (!self->networkEnabled())', scan_block)
        self.assertNotIn('if (s.stats.step || s.maintenance.step', scan_block)
        self.assertNotIn('r.length < 9 || !r.data[0]', control)
        self.assertIn("src/wireless/Ath10kStationEngine.hpp", makefile)
        self.assertIn("BSSSelectionEngine::findCandidate", (ROOT / "src/kext/Ath10kConnection.hpp").read_text())
        self.assertIn("BSSCandidateQuery", policy)


    def test_rx_reserve_diagnostics_use_runtime_snapshot(self):
        network = (ROOT / "src/network/ethernet/Ath10kNetwork.cpp").read_text()
        runtime = (ROOT / "src/runtime/Ath10kRXReserveRuntime.hpp").read_text()
        self.assertIn("_rxReserveRuntime.snapshot(", network)
        self.assertIn("bool snapshot(", runtime)
        self.assertNotIn("_rxReserveRuntime.lockReserve()", network)
        self.assertNotIn("_rxReserveRuntime.unlockReserve()", network)

    def test_rx_reserve_uses_explicit_packet_delegate(self):
        runtime = (ROOT / "src/runtime/Ath10kRXReserveRuntime.hpp").read_text()
        device = (ROOT / "src/kext/Ath10kPCIDevice.hpp").read_text()
        implementation = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        self.assertIn("class Ath10kRXReserveDelegate", runtime)
        self.assertIn("Ath10kRXReserveDelegate<mbuf_t>", device)
        self.assertIn("*this,", implementation)
        self.assertIn("allocateRXReservePacket(UInt32)", device)
        self.assertIn("validateRXReservePacket(mbuf_t, UInt32)", device)
        self.assertIn("freeRXReservePacket(mbuf_t)", device)
        self.assertIn("finalizeRXReservePacket(mbuf_t, UInt32)", device)
        # Runtime algorithms must not accept ad-hoc packet lambdas anymore.
        self.assertNotIn("template <typename Allocate, typename Validate, typename Free>", runtime)
        self.assertNotIn("template <typename Allocate, typename Finalize>", runtime)


if __name__ == "__main__":
    unittest.main()



class StationSecurityBoundaryTests(unittest.TestCase):
    def test_station_engine_owns_rsn_compatibility_policy(self):
        root = Path(__file__).resolve().parents[1]
        station = (root / "src/wireless/Ath10kStationEngine.hpp").read_text()
        connection = (root / "src/kext/Ath10kConnection.hpp").read_text()
        bss = (root / "src/kext/Ath10kBSS.hpp").read_text()
        security = (root / "src/shared/Ath10kSecurity.hpp").read_text()
        self.assertIn("struct BSSSecuritySnapshot", station)
        self.assertIn("struct RSNCompatibilityPolicy", station)
        self.assertIn("supportsWPA2PSKCCMP(security)", connection)
        self.assertIn("BSSSecuritySnapshot security", connection)
        self.assertIn("supportsWPA2PSKCCMP", bss)
        self.assertIn("inspectWPA2", security)
        self.assertNotIn("AthSecurity::supportsWPA2(ap.rsn", connection)
        self.assertNotIn("AthSecurity::supportsWPA2(candidate.rsn", bss)

    def test_iokit_filter_action_contract_is_documented_in_vendored_headers(self):
        filter_header = (ROOT / "MacKernelSDK/Headers/IOKit/IOFilterInterruptEventSource.h").read_text()
        interrupt_header = (ROOT / "MacKernelSDK/Headers/IOKit/IOInterruptEventSource.h").read_text()
        self.assertIn("primary interrupt context", filter_header)
        self.assertIn("false if this interrupt can be ignored", filter_header)
        self.assertIn("interrupting condition MUST be cleared from the hardware", filter_header)
        self.assertIn("automatically disables the interrupt source at primary interrupt time", interrupt_header)
        self.assertIn("automatically reenables the interrupt", interrupt_header)
        self.assertIn("getAutoDisable()", interrupt_header)

    def test_runtime_action_masks_before_ack_and_does_not_use_signal_interrupt(self):
        runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        action = runtime.split("void Ath10kPCIDevice::runtimeIRQAction", 1)[1].split(
            "// Reserve worker", 1
        )[0]
        self.assertLess(action.index("maskRuntimeWorkerIRQ()"), action.index("kCEHostIS"))
        self.assertLess(action.index("runtimeIRQMaskFailure()"), action.index("kCEHostIS"))
        self.assertIn('endWMIRuntime("runtime-irq-mask")', action)
        self.assertNotIn("signalInterrupt(", runtime)


    def test_runtime_irq_provider_metadata_is_observational_only(self):
        runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        device = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()
        start = runtime.split("const char *Ath10kPCIDevice::startRuntimeWorkerIRQ", 1)[1].split(
            "bool Ath10kPCIDevice::", 1
        )[0]
        self.assertIn("_runtimeIRQ->getAutoDisable()", start)
        self.assertIn("_pci->getInterruptType(_irqIndex, &providerInterruptType)", start)
        self.assertIn("_runtimeIRQProviderType & kIOInterruptTypePCIMessaged", device)
        self.assertIn("_runtimeIRQMetadataValid = (_runtimeIRQProviderType >= 0)", start)
        self.assertIn('"Ath10kRuntimeIRQProviderTypeName"', device)
        self.assertIn('"Ath10kRuntimeIRQAutoDisable"', device)

    def test_intx_typed_policy_model_is_not_wired_into_production(self):
        model = (ROOT / "src/runtime/Ath10kRuntimeINTx.hpp").read_text()
        test = (ROOT / "tests/test_runtime_intx_policy.cpp").read_text()
        runtime = (ROOT / "src/runtime/Ath10kRuntime.cpp").read_text()
        self.assertIn("enum class CauseReadResult", model)
        for outcome in ("Granted", "Deferred", "Denied", "Fault", "AllOnes"):
            self.assertIn(outcome, model)
            self.assertIn(outcome, test)
        self.assertIn("UnresolvedNeedsPlatformPolicy", model)
        self.assertIn("ActionState::ServiceReady", test)
        self.assertIn("ActionState::Failed", test)
        self.assertNotIn("Ath10kRuntimeINTx.hpp", runtime)
