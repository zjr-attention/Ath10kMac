from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
# The committed app source uses expanded spacing, while the structural
# anchors below are spacing-insensitive. Compare against a space-free view
# of the source; APP_RAW keeps verbatim literals where spacing matters.
APP_RAW = (ROOT / "app/Main.mm").read_text()
APP = APP_RAW.replace(" ", "")


class AppContract(unittest.TestCase):
    def test_list_labels_do_not_print_security_classification(self):
        menu = APP.split("-(void)rebuildStatusMenu{", 1)[1].split("-(void)connectSavedNetwork:", 1)[0]
        load = APP.split("-(void)loadNetworks{", 1)[1].split("-(void)connect:", 1)[0]
        self.assertNotIn("securityForRow:", menu)
        self.assertNotIn("securityForRow:", load)
        self.assertIn("SSIDNetworkIdentity", load)
        self.assertIn("matchesSavedSecurity", load)
        self.assertIn("usableSecurity(security)", menu)
        self.assertIn("networkDisplayName:", menu)
        self.assertIn("networkDisplayName:", load)

    def test_saved_password_prompt_requires_explicit_initial_mic_failure(self):
        helper = APP.split("staticBOOLIsCredentialFailureMessage(NSString*message){", 1)[1].split(
            "staticNSString*constkShowTrafficRate", 1
        )[0]
        self.assertIn('isEqualToString:L(@"handshake-rejected")', helper)
        self.assertIn('isEqualToString:L(@"InvalidMIC:checkthenetworkpassword.")', helper)
        failure = APP.split("-(void)failConnection:(NSString*)message", 1)[1].split(
            "-(void)controlTextDidChange:", 1
        )[0]
        self.assertIn("IsCredentialFailureMessage(message)", failure)
        self.assertNotIn("!wasAuthorized&&!apKick&&ssid.length", failure)

    def test_menu_row_click_survives_auto_scan_row_refresh(self):
        # Real-machine finding: the menu-open auto scan can finish while
        # the status menu is still tracked; loadNetworks replaces the row
        # objects and a click on a visible row must re-resolve by SSID and
        # security instead of being silently dropped by pointer identity.
        click = APP.split("-(void)selectNetworkFromMenu:(NSMenuItem*)sender{", 1)[1].split(
            "-(void)showWindow:(id)sender{", 1
        )[0]
        self.assertIn("[_rowsindexOfObjectIdenticalTo:data]==NSNotFound", click)
        self.assertIn("constNSIntegerrow=[selfrowIndexForSSID:ssidsecurity:security];", click)
        self.assertIn("data=_rows[(NSUInteger)row];", click)
        self.assertIn("if(_networks.selectedItem.representedObject!=data)", click)

    def test_rates_opt_in_and_driver_specific(self):
        sample = APP.split("-(void)sampleTrafficRateForStatus:(constAthControl::Response&)status{", 1)[1].split(
            "-(void)toggleTrafficRate:", 1
        )[0]
        self.assertIn("NSControlStateValueOn", sample)
        self.assertIn("AthControl::Inforequest:nullptrresponse:&info", sample)
        self.assertIn("AthApp::deliveredRxBytes(info,rx)", sample)
        self.assertIn("if(!liveCounter)", sample)
        self.assertLess(sample.index("deliveredRxBytes(info,rx)"), sample.index("IORegistryEntryIDMatching(gen)"))
        self.assertIn("IORegistryEntryIDMatching(gen)", sample)
        self.assertIn("IORegistryEntryGetRegistryEntryID(service,&_trafficServiceID)", APP)
        self.assertIn("uint64_tgen=_trafficServiceID", sample)
        self.assertIn("IORegistryEntryGetRegistryEntryID(service,&actual)", sample)
        self.assertIn("actual!=gen", sample)
        self.assertIn("IOObjectRelease(service)", sample)
        self.assertIn("Ath10kDataRxBytes", sample)
        self.assertIn("_lastTrafficSampleAt=sampledAt;", sample)
        self.assertIn("_trafficRateAvailable=_trafficRate.sample(gen,rx,sampledAt);", sample)
        self.assertNotIn("Ath10kDataTxBytes", sample)
        self.assertIn("now-_lastTrafficSampleAt<1.0", sample)
        self.assertIn("boolForKey:kShowTrafficRate", APP)
        self.assertIn("forKey:kShowTrafficRate", APP)
        self.assertNotIn("↑%@↓%@", APP)
        self.assertIn("TrafficStatusImage(image,down)", APP)
        self.assertIn("DownloadRateText(_trafficRate.down)", APP)
        self.assertIn("BOOLshow=_showTrafficRate.state==NSControlStateValueOn&&_wifiEnabledKnown&&_wifiEnabled", APP)
        self.assertIn("_wifiNetworkAvailable&&_trafficLinkUp", APP)
        self.assertNotIn("_trafficRate.up", APP)
        self.assertNotIn("Upload:", APP)
        self.assertNotIn("upload", APP.lower())
        self.assertIn("Show Wi-Fi download speed in menu bar", APP_RAW)
        script = (ROOT / "scripts/build-connectivity.sh").read_text()
        # 2026-12-13: build identification is the Info.plist version only; the
        # temporary Ath10kAppBuildTag key is no longer generated.
        self.assertNotIn("Ath10kAppBuildTag", script)
        self.assertIn("<key>CFBundleShortVersionString</key>", script)
        self.assertIn("<key>CFBundleVersion</key>", script)
        self.assertIn("%.1fK/s", APP_RAW)
        self.assertIn("bytes<10000.0", APP)
        self.assertIn("%.0fK/s", APP_RAW)
        self.assertIn("%.1fM/s", APP_RAW)
        self.assertNotIn("%.2fM/s", APP_RAW)
        self.assertNotIn("G/s", APP_RAW)
        self.assertNotIn("%.1fKB/s", APP)
        self.assertNotIn("%.1fMB/s", APP)
        self.assertNotIn("%.1fGB/s", APP)
        self.assertNotIn("%.0fB/s", APP)
        formatter = APP.split("staticNSString*DownloadRateText(doublebytes){", 1)[1].split(
            "//Thenativestatusbuttonretainsitsmenu", 1
        )[0]
        # 2026-12-13 user-tuned display: sub-10K keeps one decimal, K above is
        # integral, M is the top tier with one decimal; thresholds unchanged,
        # no B/s unit and no G tier.
        self.assertIn("bytes<10000.0", formatter)
        self.assertIn("bytes<1000000.0", formatter)
        self.assertIn("bytes/1000.0", formatter)
        self.assertIn("bytes/1000000.0", formatter)
        self.assertNotIn("1000000000", formatter)

    def test_single_line_download_template_and_sampler_ownership(self):
        render = APP.split("-(void)updateStatusIcon{", 1)[1].split("-(void)updateMenuProgress:", 1)[0]
        sample = APP.split("-(void)sampleTrafficRateForStatus:(constAthControl::Response&)status{", 1)[1].split(
            "-(void)toggleTrafficRate:", 1
        )[0]
        drawing = APP.split("staticNSImage*TrafficStatusImage(", 1)[1].split("staticconstCGFloatkPanelWidth", 1)[0]
        self.assertIn("font=[NSFontmonospacedDigitSystemFontOfSize:kTextFontSize", drawing)
        self.assertIn("CGFloattextY=(height-textHeight)/2.0", drawing)
        self.assertNotIn("↓", drawing)
        self.assertNotIn("11.0)withAttributes", drawing)
        self.assertIn("setTemplate:YES", drawing)
        self.assertIn("button.imagePosition=NSImageOnly", render)
        self.assertIn("button.image=display", render)
        self.assertNotIn("resetTrafficRate", render)
        self.assertNotIn("_menuShowsConnected", sample)
        self.assertNotIn("_session", sample)
        self.assertIn("status.flags&4u", sample)
        self.assertIn("counter-read-failed", sample)
        self.assertIn("sample-ready", sample)

    def test_status_item_click_area_has_no_extra_horizontal_padding(self):
        render = APP.split("-(void)updateStatusIcon{", 1)[1].split("-(void)updateMenuProgress:", 1)[0]
        # When the rate label is visible, the allocated clickable width must
        # match the composed image exactly instead of adding 8 pt of padding.
        self.assertIn("_statusItem.length=show?display.size.width:NSSquareStatusItemLength", render)
        self.assertNotIn("display.size.width+8", render)

    def test_status_bar_wifi_icon_is_14pt_and_rate_has_no_arrow(self):
        render = APP.split("-(void)updateStatusIcon{", 1)[1].split("-(void)updateMenuProgress:", 1)[0]
        drawing = APP.split("staticNSImage*TrafficStatusImage(", 1)[1].split("staticconstCGFloatkPanelWidth", 1)[0]
        self.assertIn("WiFiStateImage(symbol,value,14)", render)
        self.assertIn('WiFiStateImage(@"wifi",value,14)', render)
        self.assertIn("monospacedDigitSystemFontOfSize:kTextFontSize", drawing)
        self.assertIn("NSString*text=down?:DownloadRateText(0.0)", drawing)
        self.assertNotIn("↓", drawing)
        self.assertIn("wifi.size.width", drawing)
        self.assertIn("wifi.size.width>0)?wifi.size.width:14.0", drawing)
        self.assertIn("wifi.size.height>0)?wifi.size.height:14.0", drawing)
        self.assertIn("[wifidrawInRect:", drawing)
        self.assertIn("constCGFloatgap=4,height=20", drawing)

    def test_cancel_is_asynchronous_and_partial_scan_never_autoconnects(self):
        refresh = APP.split("-(void)refresh:(id)sender{", 1)[1].split("-(void)autoScanForPanel{", 1)[0]
        self.assertIn("stop.index=1", refresh)
        self.assertIn("AthControl::Scanrequest:&stop", refresh)
        self.assertIn("_scanCancelRequested=YES", refresh)
        cancel = refresh.split("stop.index=1", 1)[1].split("AthControl::Responsest{};", 1)[0]
        self.assertNotIn("_scanInProgress=NO", cancel)
        load = APP.split("-(void)loadNetworks{", 1)[1].split("-(void)connect:", 1)[0]
        self.assertLess(load.index("AthApp::scanCancelled(info)"), load.index("SSIDNetworkIdentity"))
        self.assertLess(load.index("if(cancelled||"), load.index("if(!_manualDisconnect&&!_autoConnectAttempted"))
        self.assertIn(
            "if(status.flags&2){\n\t\t\t_scanInProgress=NO;\n\t\t\t[selfloadNetworks];\n\t\t\treturn;\n\t\t}", APP
        )
        self.assertIn("driver-cancelled=%ufailed=%u", load)

    def test_scan_keeps_cached_list_and_merges_progressively(self):
        # Starting a scan must not blank the cached network list.
        # Beacons merge into the driver's live cache during the sweep and the
        # UI refreshes in place; the finished sweep replaces the list wholesale.
        refresh = APP.split("-(void)refresh:(id)sender{", 1)[1].split("-(void)autoScanForPanel{", 1)[0]
        self.assertIn("_lastScanResultCount=st.count", refresh)
        self.assertNotIn("[_rowsremoveAllObjects]", refresh)
        self.assertNotIn("[_networksremoveAllItems]", refresh)
        self.assertNotIn('_password.stringValue=@""', refresh)
        auto = APP.split("-(void)autoScanForPanel{", 1)[1].split("-(NSAttributedString*)networkTitleForSSID:", 1)[0]
        self.assertIn("_lastScanResultCount=status.count", auto)
        load = APP.split("-(void)loadNetworks{", 1)[1].split("-(void)connect:", 1)[0]
        self.assertIn("-(void)loadNetworksProgressive:(BOOL)progressive{", load)
        self.assertIn("[selfloadNetworksProgressive:NO]", load)
        self.assertIn("if(!(st.flags&2)&&!progressive)", load)
        self.assertIn("if(progressive)", load)
        tick = APP.split("if(_scanInProgress){", 1)[1].split("if(_waitingForInitialScan){", 1)[0]
        self.assertIn("if(status.count>_lastScanResultCount)", tick)
        self.assertIn("[selfloadNetworksProgressive:YES]", tick)

    def test_progressive_refresh_never_drives_connection_decisions(self):
        # Regression: a progressive refresh fired on the stale
        # pre-scan cache, ran auto-reconnect, and connect: silently bailed on
        # the in-flight sweep — consuming the one-shot recovery and leaving the
        # device disconnected after an AP kick. Progressive refreshes are
        # display-only and return before any connection decision.
        load = APP.split("-(void)loadNetworks{", 1)[1].split("-(void)connect:", 1)[0]
        bail = "if(progressive)\n\t\treturn;"
        self.assertIn(bail, load)
        self.assertLess(load.index(bail), load.index("if(_pendingSwitchSSID.length"))
        self.assertLess(load.index(bail), load.index("[selfconnectPreferredSavedNetwork:YES];"))
        # 扫描未完成时不再提前放弃：交给驱动的连接抢占扫描路径，并让
        # checkConnectRetry 把 Connect 的 busy 当作可重试状态。
        self.assertNotIn("connect-stalledscan-not-complete", APP)
        connect = APP.split("-(void)connect:(id)sender{", 1)[1].split("-(void)scheduleConnectRetry{", 1)[0]
        self.assertIn("connect-scan-in-progressflags=0x%x", connect)
        retry = APP.split("-(void)checkConnectRetry{", 1)[1].split("-(void)disconnect:", 1)[0]
        self.assertIn("if(r==kIOReturnBusy){", retry)
        self.assertIn("_connectRetryActive=YES;", retry)
        self.assertIn("[selfscheduleConnectRetry];", retry)

    def test_initialization_auto_reconnects_preferred_saved_network(self):
        self.assertNotIn("_remember", APP_RAW)
        self.assertNotIn("Ath10kRememberAndReconnect", APP_RAW)
        self.assertNotIn('"Reconnect automatically to saved networks"', APP_RAW)
        tick = APP.split("if(_waitingForDriver){", 1)[1].split("if(statusResult){\n\t\t_wifiNetworkAvailable=NO;", 1)[0]
        self.assertIn("else\n\t\t\t[selfinitialScanOrLoad];", tick)
        load = APP.split("-(void)loadNetworks{", 1)[1].split("-(BOOL)connectPreferredSavedNetwork:", 1)[0]
        self.assertIn("if(!_manualDisconnect&&!_autoConnectAttempted&&!_session&&!_disconnecting&&(st.flags&1024u))", load)
        self.assertIn("if(_kickRecoveryPending&&_kickRecoveryExcludedSSID.length)", load)
        self.assertIn("[selfconnectKickRecoveryNetwork:YES];", load)
        self.assertIn("[selfconnectPreferredSavedNetwork:YES];", load)
        auto = APP.split(
            "-(BOOL)connectSavedNetworkPreferringBestSignal:(BOOL)bestSignalexcludingSSID:(NSData*)excludedSSIDexhaustedUI:(BOOL)exhaustedUI{",
            1,
        )[1].split("-(void)connect:", 1)[0]
        self.assertIn("if(_manualDisconnect||_autoConnectAttempted||_session||_disconnecting)\n\t\treturnNO;", auto)
        self.assertIn("NSMutableArray<NSData*>*candidates=[profilesmutableCopy];", auto)
        self.assertIn("for(NSUIntegerpriority=0;priority<candidates.count;++priority)", auto)
        self.assertIn("NSData*candidateSSID=candidates[priority];", auto)
        self.assertIn("selectedRow=row;", auto)
        self.assertIn("if(!bestSignal){", auto)
        self.assertLess(auto.index("if(!bestSignal){"), auto.index("break;"))
        self.assertLess(auto.index("for(NSUIntegerpriority=0;"), auto.index("if(selectedRow){"))
        self.assertIn("elseif(!bestSignal&&[selectedSSIDisEqualToData:profiles.firstObject])", auto)
        make_preferred = APP.split("-(void)makePreferredNetwork:", 1)[1].split(
            "-(void)forgetNetworkFromMenu:", 1
        )[0]
        self.assertIn("_switchPreferredSSID=nil;", make_preferred)
        self.assertIn("_switchPreferredUntil=nil;", make_preferred)
        for table in ("en.lproj", "zh-Hans.lproj"):
            strings = (ROOT / f"app/{table}/Localizable.strings").read_text()
            self.assertNotIn('"Reconnect automatically to saved networks"', strings)
            self.assertIn('"Reconnecting to %@, the preferred saved network…"', strings)
            self.assertIn('"Reconnecting to %@, the strongest available saved network…"', strings)
            self.assertIn('"Reconnecting to %@…"', strings)

    def test_saved_password_failure_prompts_before_auto_reconnect_fallback(self):
        # A saved network that fails before authorization with a password
        # problem must open Wi-Fi Settings on that exact network instead of
        # silently falling through to another saved network.
        failConn = APP.split("-(void)failConnection:(NSString*)message", 1)[1].split("-(NSData*)ssidForRow:", 1)[0]
        self.assertIn(
            "BOOLprompt=!wasAuthorized&&!apKick&&IsCredentialFailureMessage(message)&&ssid.length&&[selfhasSavedPasswordForSSID:ssid]&&[selfselectNetworkForSSID:ssidsecurity:security];",
            failConn,
        )
        self.assertLess(failConn.index("if(prompt){"), failConn.index("if(fromRecovery&&ssid.length){"))
        prompt_branch = failConn.split("if(prompt){", 1)[1].split("//Non-promptable", 1)[0]
        for anchor in (
            "[selfresetPasswordControlsForRow:_networks.selectedItem.representedObject];",
            "[selfshowWindow:nil];",
            "_promptPanelOpen=YES;",
            "[_windowmakeFirstResponder:_password];",
            'L(@"Passwordmayhavechanged")',
            'L(@"Couldnotconnectto%@withthesavedpassword.Enterthenewpassword,thenclickConnect.")',
        ):
            self.assertIn(anchor, prompt_branch)
        self.assertNotIn("_autoConnectExcluded", prompt_branch)
        self.assertNotIn("connectPreferredSavedNetwork", prompt_branch)
        # Non-promptable recovery failures still exclude the target and retry
        # the remaining saved networks.
        exclude = failConn.split("if(fromRecovery&&ssid.length){", 1)[1]
        self.assertIn("[_autoConnectExcludedaddObject:ssid]", exclude)
        self.assertIn("auto-reconnect-excludedtotal=%lu", exclude)
        self.assertIn("_autoConnectAttempted=NO;", exclude)
        self.assertIn("_kickRecoveryPending=YES;", exclude)
        self.assertIn("[selfconnectPreferredSavedNetwork:YES];", exclude)
        # After a kick the dropped SSID was already retried, so the fallback
        # picks the strongest remaining saved network instead of priority order.
        self.assertIn("if(_kickRecoveryExcludedSSID.length)", exclude)
        self.assertLess(
            exclude.index("[selfconnectKickRecoveryNetwork:YES];"),
            exclude.index("[selfconnectPreferredSavedNetwork:YES];"),
        )
        # Only true automatic-reconnect failures take the exclusion path: the
        # attribution flag is consumed exactly once at failConnection entry, so
        # a user-initiated failure always reaches the password panel.
        self.assertIn("BOOLfromRecovery=_connectFromRecovery;", failConn)
        self.assertLess(failConn.index("BOOLfromRecovery=_connectFromRecovery;"), failConn.index("[selffail:message];"))
        self.assertIn("_connectFromRecovery=NO;", failConn)
        auto = APP.split(
            "-(BOOL)connectSavedNetworkPreferringBestSignal:(BOOL)bestSignalexcludingSSID:(NSData*)excludedSSIDexhaustedUI:(BOOL)exhaustedUI{",
            1,
        )[1].split("if(nearby){", 1)[0]
        reconnect = auto.split("NSArray<NSData*>*profiles=[selfsavedNetworks];", 1)[1]
        skip = "if([_autoConnectExcludedcontainsObject:candidateSSID])"
        self.assertIn(skip, reconnect)
        self.assertLess(reconnect.index(skip), reconnect.index("nearby=YES"))
        self.assertIn("_connectFromRecovery=YES;", reconnect)
        # The switch hook is user intent: password failures must reach the panel.
        hook = APP.split("if(selected||fallbackRow){", 1)[1].split("-(NSAttributedString*)networkTitleForSSID:", 1)[0]
        self.assertIn("_connectFromRecovery=NO;", hook)
        self.assertIn("_connectFromRecovery=YES;", APP)
        self.assertIn("if(sender){\n\t\t_connectFromRecovery=NO;\n\t\t_kickRecoveryPending=NO;\n\t\t_kickRecoveryExcludedSSID=nil;", APP)
        self.assertIn("_connectFromRecovery=NO;", APP)
        # Exclusions and the attribution flag clear on authorization.
        self.assertIn("_autoConnectExcluded=nil;", APP)
        self.assertIn("[_autoConnectExcludedremoveAllObjects];", APP)
        authorized = APP.split("link-authorized", 1)[1]
        self.assertIn("_connectFromRecovery=NO;", authorized)

    def test_tick_early_return_disarms_scan_states_and_failure_paths_log(self):
        # A failed or closed driver skips every scan timeout below the early
        # return; stale scan states would spin the Cancel button forever.
        early = APP.split("if(!_driver||_failed){", 1)[1].split("[selfupdateScanSpinner];", 1)[0]
        self.assertIn("_scanInProgress=NO;", early)
        self.assertIn("_scanCancelRequested=NO;", early)
        self.assertIn("_waitingForInitialScan=NO;", early)
        deadline = APP.split("if(now>_wakeDeadline){", 1)[1].split("_statusHeading.stringValue", 1)[0]
        self.assertIn("_failed=YES;", deadline)
        self.assertIn("_scanInProgress=NO;", deadline)
        self.assertIn("[connection]recovery-deadline", deadline)
        quarantine = APP.split("if(state&2u){", 1)[1].split("_statusHeading.stringValue", 1)[0]
        self.assertIn("_failed=YES;", quarantine)
        self.assertIn("_scanInProgress=NO;", quarantine)
        self.assertIn("[connection]recovery-quarantine", quarantine)
        self.assertIn("[connection]recovery-start", APP)

    def test_switch_intent_survives_cancelled_scan(self):
        # disconnect-complete checks scan readiness before reconnecting; an
        # in-flight scan cancelled by the disconnect re-arms the switch intent.
        switch = APP.split("NSData*switchSSID=_pendingSwitchSSID;", 1)[1].split("if(switchSSID.length){", 1)[1]
        self.assertIn("BOOLscanReady=", switch)
        self.assertIn("BOOLselected=scanReady&&[selfselectNetworkForSSID:switchSSIDsecurity:switchSecurity];", switch)
        rearm = switch.split("BOOLselected=scanReady&&", 1)[1]
        self.assertIn("_pendingSwitchSSID=switchSSID;", rearm)
        self.assertIn("_pendingSwitchPassword=switchPassword;", rearm)
        self.assertIn("[selfrefresh:nil];", rearm)
        # loadNetworks consumes a re-armed switch intent before auto-reconnect.
        hook = APP.split("Aswitchintentre-armedafteradisconnectoutranksautomaticreconnect:", 1)[1].split(
            "if(!_manualDisconnect&&!_autoConnectAttempted", 1
        )[0]
        self.assertIn("if(_pendingSwitchSSID.length&&!_disconnecting&&(st.flags&1024u))", hook)
        self.assertIn("_autoConnectAttempted=YES;", hook)
        self.assertIn("_pendingSwitchRow=fallbackRow;", hook)

    def test_switch_fast_path_skips_scan_after_disconnect(self):
        # The teardown cancels the in-flight scan, so the switch reconnects from
        # the BSS row captured before the disconnect instead of waiting for a
        # fresh full scan (10+ seconds) to finish.
        conn = APP.split("-(void)connect:(id)sender{", 1)[1].split("-(void)disconnect:(id)sender{", 1)[0]
        self.assertIn("NSData*selectedData=_pendingSwitchRow;", conn)
        self.assertLess(
            conn.index("NSData*selectedData=_pendingSwitchRow;"), conn.index("_networks.selectedItem.representedObject")
        )
        self.assertIn("_pendingSwitchRow=selectedData;", conn)
        switch = APP.split("NSData*switchSSID=_pendingSwitchSSID;", 1)[1]
        self.assertIn("NSData*switchRow=_pendingSwitchRow;", switch)
        self.assertIn("_pendingSwitchRow=switchRow;", switch)
        self.assertIn("switch-connectscan-ready=%drow-cached=%d", switch)
        cleanup = APP.split("_pendingSwitchSSID=nil;")
        self.assertEqual(len(cleanup), 6)

    def test_status_icon_animation_covers_connecting_only(self):
        # Scanning must not spin the menu-bar signal icon — the
        # cycle animation is reserved for an in-flight connection attempt, so
        # a background sweep never reads as "connecting".
        icon = APP.split("-(void)updateStatusIcon{", 1)[1].split("NSString*symbol", 1)[0]
        self.assertIn(
            "BOOLanimating=_wifiEnabled&&!_failed&&(_waitingForDriver||(_session&&!_disconnecting&&!connected));", icon
        )
        self.assertNotIn("_scanInProgress", icon)
        self.assertNotIn("_waitingForInitialScan", icon)
        tick = APP.split("-(void)tick:(NSTimer*)timer{", 1)[1].split("if(_wakeRecoveryPending){", 1)[0]
        self.assertIn(
            "BOOLanimating=!_failed&&(_waitingForDriver||(_session&&!_disconnecting&&!_menuShowsConnected));", tick
        )
        self.assertNotIn("_scanInProgress", tick)

    def test_connect_busy_retry_covers_gate_contention(self):
        # A Busy connect return is transient by definition: a teardown tail or
        # the driver worker briefly owning the work-loop gate. Retry uncondition-
        # ally instead of requiring Status flag 64, and log the snapshot so a
        # failed retry is diagnosable without kernel logs.
        conn = APP.split("-(void)connect:(id)sender{", 1)[1].split("-(void)disconnect:(id)sender{", 1)[0]
        self.assertIn("if(r==kIOReturnBusy){", conn)
        self.assertNotIn("if(r==kIOReturnBusy&&", conn)
        self.assertIn("connect-busyflags=0x%xdisconnect=%d", conn)
        self.assertIn("connect-failedresult=0x%xflags=0x%xstage=%u", conn)

    def test_connected_refresh_scan_uses_fast_plan(self):
        # Firmware scans hop back to the home channel between dwell periods, so
        # a live link stays associated during a scan. A manual refresh while a
        # link is up must not sweep every channel: the connected-fast plan
        # (non-DFS channels, short dwell) keeps the AP seeing the client.
        refresh = APP.split("-(void)refresh:(id)sender{", 1)[1].split("-(void)autoScanForPanel", 1)[0]
        self.assertIn("scan.index=(st.flags&4u)?2:0;", refresh)
        self.assertLess(refresh.index("scan.index=(st.flags&4u)?2:0;"), refresh.index("AthControl::Scanrequest:&scan"))

    def test_kick_recovery_retries_dropped_ssid_before_switching(self):
        failConn = APP.split("-(void)failConnection:(NSString*)message", 1)[1].split("-(NSData*)ssidForRow:", 1)[0]
        # An authorized session dropped by the AP — or an AP-side rejection
        # before authorization — re-arms auto-reconnect and a fresh scan
        # instead of prompting for a password that already worked.
        kick = failConn.split("if(wasAuthorized||apKick){", 1)[1].split("//Password-class", 1)[0]
        self.assertIn("_autoConnectAttempted=NO;", kick)
        self.assertIn("_kickRecoveryPending=YES;", kick)
        self.assertIn("_kickRecoveryExcludedSSID=ssid.length?[ssidcopy]:nil;", kick)
        # A transient kick must keep the user on the same SSID: the dropped
        # network is retried once, before any other saved network is tried.
        self.assertIn(
            "if(!_kickOriginRetried&&!_pendingSwitchSSID.length&&[selfretryKickedSSID:ssidsecurity:security])",
            kick,
        )
        self.assertIn("_kickOriginRetried=NO;", APP)
        self.assertLess(
            kick.index("[selfretryKickedSSID:ssidsecurity:security]"),
            kick.index("[selfconnectKickRecoveryNetwork:NO]"),
        )
        self.assertIn("[selfrefresh:nil];", kick)
        retry = APP.split("-(BOOL)retryKickedSSID:(NSData*)ssidsecurity:(AthApp::NetworkSecurity)security{", 1)[1].split(
            "-(BOOL)connectKickRecoveryNetwork:", 1
        )[0]
        # The retry only runs once per kick and only from cached rows; a failed
        # attempt falls through to the alternative search below.
        self.assertIn("_kickOriginRetried=YES;", retry)
        self.assertIn("_autoConnectAttempted=YES;", retry)
        self.assertIn("_connectFromRecovery=YES;", retry)
        self.assertIn("if(![selfselectNetworkForSSID:ssidsecurity:security])", retry)
        self.assertIn("hasSavedPasswordForSSID:ssid", retry)
        self.assertIn("kick-origin-retrysnr=%u", retry)
        self.assertIn('L(@"Reconnectingto%@…")', retry)
        self.assertIn("[selfconnect:nil];", retry)
        wrapper = APP.split("-(BOOL)connectKickRecoveryNetwork:(BOOL)exhaustedUI{", 1)[1].split(
            "-(BOOL)connectSavedNetworkPreferringBestSignal:", 1
        )[0]
        self.assertIn(
            "return[selfconnectSavedNetworkPreferringBestSignal:YESexcludingSSID:_kickRecoveryExcludedSSIDexhaustedUI:exhaustedUI];",
            wrapper,
        )
        # Kick recovery considers every saved profile, skips the kicked one
        # while another saved network is available, and picks the strongest
        # SNR among those alternatives.
        auto = APP.split(
            "-(BOOL)connectSavedNetworkPreferringBestSignal:(BOOL)bestSignalexcludingSSID:(NSData*)excludedSSIDexhaustedUI:(BOOL)exhaustedUI{",
            1,
        )[1].split("if(nearby){", 1)[0]
        reconnect = auto.split("NSArray<NSData*>*profiles=[selfsavedNetworks];", 1)[1]
        self.assertIn("for(NSUIntegerpriority=0;priority<candidates.count;++priority)", reconnect)
        self.assertIn("NSData*candidateSSID=candidates[priority];", reconnect)
        self.assertIn("constBOOLalternative=!excludedSSID.length||![candidateSSIDisEqualToData:excludedSSID];", reconnect)
        self.assertIn("if(alternative){", reconnect)
        self.assertIn("if(!selectedRow||snr>selectedSnr){", reconnect)
        self.assertIn("}elseif(!fallbackRow){", reconnect)
        self.assertIn("if(bestSignal&&!selectedRow&&fallbackRow){", reconnect)
        self.assertIn("selectedIsAlternative=YES;", reconnect)
        self.assertIn("selectedIsAlternative=NO;", reconnect)
        self.assertIn("isEqualToData:excludedSSID", reconnect)
        self.assertIn('L(@"Reconnectingto%@,thepreferredsavednetwork…")', reconnect)
        self.assertIn('L(@"Reconnectingto%@,thestrongestavailablesavednetwork…")', reconnect)
        self.assertIn('L(@"Reconnectingto%@…")', reconnect)
        self.assertIn("_kickRecoveryPending=NO;", reconnect)
        self.assertIn("_kickRecoveryExcludedSSID=nil;", reconnect)
        self.assertIn("kick-recovery-startpriority=%lusnr=%ualternate=%d", reconnect)
        self.assertIn("auto-reconnect-startpriority=%lusnr=%u", reconnect)
        # An intentional switch stays sticky for 120 seconds: the preference is
        # consumed by the next auto-reconnect decision.
        self.assertIn("_switchPreferredSSID=nil;", reconnect)
        sticky = APP.split("_switchPreferredUntil=[NSDatedateWithTimeIntervalSinceNow:120.0];")
        self.assertGreaterEqual(len(sticky), 3, "both switch connect paths must arm the preference")
        # Only when no saved network is in range does the panel open.
        tail = APP.split("elseif(profiles.count){", 1)[1].split("-(void)connect:(id)sender{", 1)[0]
        self.assertIn("if(_kickRecoveryPending){", tail)
        self.assertLess(tail.index("if(_kickRecoveryPending){"), tail.index("[selfshowWindow:nil];"))
        self.assertIn("_kickRecoveryPending=NO;", tail)

    def test_connection_failure_is_not_terminal_and_prompt_respects_authorization(self):
        body = APP.split("-(void)failConnection:(NSString*)message", 1)[1].split("-(NSData*)ssidForRow:", 1)[0]
        # A session that reached authorization had a working password; losing it
        # afterwards is the AP dropping the client, so no re-entry prompt.
        self.assertIn("BOOLwasAuthorized=_authorized;", body)
        self.assertLess(body.index("BOOLwasAuthorized=_authorized;"), body.index("[selffail:message];"))
        self.assertIn("prompt=!wasAuthorized&&!apKick&&IsCredentialFailureMessage(message)&&ssid.length&&", body)
        # Connection-domain failures must not park the UI in the terminal failed
        # state (empty list, disabled switch) when the driver is healthy.
        self.assertIn("_failed=NO;", body)
        self.assertLess(body.index("_failed=NO;"), body.index("BOOLprompt="))
        self.assertIn("connect-failedprompt=%dauthorized=%dap-kick=%d", body)
        # All stage-0 failures route through failConnection (no error-string gate).
        stage0 = APP.split("if(status.stage==0&&!(status.flags&64)){", 1)[1].split("if(status.stage==11)", 1)[0]
        self.assertIn("[selffailConnection:reasonssid:", stage0)
        self.assertNotIn("rfLinkIssue", stage0)

    def test_saved_network_connect_failure_prompts_password_reentry(self):
        body = APP.split("-(void)failConnection:(NSString*)message", 1)[1].split("-(NSData*)ssidForRow:", 1)[0]
        self.assertIn("[selffail:message];", body)
        # Only saved networks with a selectable row get the re-entry prompt.
        prompt = body.split("hasSavedPasswordForSSID:ssid]", 1)[1]
        self.assertIn("selectNetworkForSSID:ssidsecurity:security", prompt)
        self.assertLess(
            prompt.index("selectNetworkForSSID:ssidsecurity:security"),
            prompt.index("[selfresetPasswordControlsForRow:_networks.selectedItem.representedObject];"),
        )
        self.assertIn("[_windowmakeFirstResponder:_password];", prompt)
        self.assertIn('L(@"Passwordmayhavechanged")', prompt)
        self.assertIn('L(@"Couldnotconnectto%@withthesavedpassword.Enterthenewpassword,thenclickConnect.")', prompt)
        # Every failure that surfaces the prompt is logged for forensics.
        self.assertIn("connect-failedprompt=", body)
        # Typing in the password field clears the stale prompt body; the heading
        # is the discriminator so other status text is never wiped.
        self.assertIn("_password.delegate=self;", APP)
        didchange = APP.split("-(void)controlTextDidChange:(NSNotification*)notification{", 1)[1].split("-(void)", 1)[0]
        self.assertIn("notification.object!=_password", didchange)
        self.assertIn('stringValueisEqualToString:L(@"Passwordmayhavechanged")', didchange)
        self.assertIn('_status.stringValue=@"";', didchange)
        # Connection-domain failures route through failConnection; driver-level
        # failures must keep plain fail: so the panel is not opened spuriously.
        self.assertEqual(
            APP.count(
                "failConnection:reasonssid:_connectedSSID?:_pendingSSIDsecurity:_connectedSecurityapKick:IsAPKickError(status.error)"
            ),
            2,
        )
        self.assertIn(
            'failConnection:L(@"WPA2EAPOLresponsetimedoutwhilewaitingfortheadapter.")ssid:_connectedSSID?:_pendingSSIDsecurity:_connectedSecurityapKick:NO',
            APP,
        )
        self.assertIn(
            'failConnection:L(@"FailedtosendtheEAPOLresponse.")ssid:_connectedSSID?:_pendingSSIDsecurity:_connectedSecurityapKick:NO',
            APP,
        )
        self.assertIn('[selffail:L(@"Lostcommunicationwiththekext.")]', APP)
        # Localization covers both new strings in en and zh-Hans.
        for table in ("en.lproj", "zh-Hans.lproj"):
            strings = (ROOT / f"app/{table}/Localizable.strings").read_text()
            self.assertIn('"Password may have changed"', strings)
            self.assertIn(
                '"Could not connect to %@ with the saved password. Enter the new password, then click Connect."',
                strings,
            )

    def test_password_prompt_panel_closes_on_authorization(self):
        # The wrong-password re-entry prompt opens itself from
        # failConnection and closes itself once the new password authorizes —
        # without closing panels the user opened manually.
        failConn = APP.split("-(void)failConnection:(NSString*)message", 1)[1].split("-(NSData*)ssidForRow:", 1)[0]
        prompt = failConn.split("if(prompt){", 1)[1].split("//Non-promptable", 1)[0]
        self.assertIn("[selfshowWindow:nil];\n\t\t_promptPanelOpen=YES;", prompt)
        # A user-acted open (status button) clears the attribution so
        # user-opened panels are never closed by the connect flow.
        show = APP.split("-(void)showWindow:(id)sender{", 1)[1].split("-(void)", 1)[0]
        self.assertIn("if(sender)\n\t\t_promptPanelOpen=NO;", show)
        # Authorization closes the attributed panel.
        authorized = APP.split("link-authorized", 1)[1]
        self.assertIn(
            "if(_promptPanelOpen){\n\t\t\t\t_promptPanelOpen=NO;\n\t\t\t\t[_windoworderOut:nil];\n\t\t\t}", authorized
        )
        self.assertIn("BOOL_promptPanelOpen;", APP)

    def test_kick_recovery_retries_from_cached_rows_before_rescanning(self):
        # An AP password change kicked the session and every retry
        # hop waited a fresh full scan (~14 s each) even though the rows of the
        # last scan were seconds old. The recovery reconnects straight from
        # cached rows; only a failed cached kick attempt falls back to a sweep.
        failConn = APP.split("-(void)failConnection:(NSString*)message", 1)[1].split("-(NSData*)ssidForRow:", 1)[0]
        kick = failConn.split("if(wasAuthorized||apKick){", 1)[1].split("//Password-class", 1)[0]
        self.assertIn("if(!_kickCacheRetryDone&&!_pendingSwitchSSID.length&&[selfconnectKickRecoveryNetwork:NO]){", kick)
        self.assertIn("_kickCacheRetryDone=YES;", kick)
        self.assertIn("_kickCacheRetryDone=NO;", kick)
        self.assertIn("[selfrefresh:nil];", kick)
        exclude = failConn.split("if(fromRecovery&&ssid.length){", 1)[1]
        # After a kick the dropped SSID was already retried, so the cached
        # fallback picks the strongest remaining saved network.
        self.assertIn("if(!_pendingSwitchSSID.length){\n\t\t\tif(_kickRecoveryExcludedSSID.length)", exclude)
        self.assertIn("[selfconnectKickRecoveryNetwork:YES];", exclude)
        self.assertIn("[selfconnectPreferredSavedNetwork:YES];", exclude)
        self.assertNotIn("[selfrefresh:nil];", exclude)
        # The shared decision runs from cached rows; exhausted outcomes surface
        # only with exhaustedUI so the first cached attempt never opens the panel.
        self.assertIn("-(BOOL)connectSavedNetworkPreferringBestSignal:", APP)
        self.assertIn("if(exhaustedUI){", APP)
        # The flag resets on success so the next kick can use the cached path.
        authorized = APP.split("link-authorized", 1)[1]
        self.assertIn("_kickCacheRetryDone=NO;", authorized)

    def test_recovery_start_captures_runtime_stop_reason(self):
        # Forensics: the switch→link-down→runtime-stop incident had
        # no surviving trace of why the WMI runtime ended — the adapter restart
        # overwrites the driver state and kernel logs are unavailable. The
        # recovery entry point must read the still-published runtime status
        # into the app log before issuing the restart.
        self.assertIn("runtimeStatusFromRegistry", APP)
        self.assertIn('CFSTR("Ath10kWMIRuntimeStatus")', APP_RAW)
        self.assertIn("recovery-startheading=%@runtime=%@", APP)

    def test_ap_side_pre_auth_failure_retries_instead_of_password_panel(self):
        # Forensics: the AP answers a rapid re-association with a
        # Deauth (reason 1) before authorization completes. The password is
        # innocent — such failures must re-arm kick recovery, never prompt.
        helper = APP.split("staticBOOLIsAPKickError(constchar*error){", 1)[1].split("returnYES;\n\treturnNO;", 1)[0]
        for known in (
            "ap-disconnected",
            "authentication-rejected",
            "association-rejected",
            "peer-unmapped",
            "vdev-start-rejected",
            "management-tx-failed",
            "management-response-timeout",
            "ap-probe-timeout",
        ):
            self.assertIn(f'"{known}"', helper)
        # The wrong-password fingerprint (driver: reason 15 → "handshake-rejected")
        # must stay OUTSIDE the AP-kick set so the password panel can open.
        self.assertNotIn("handshake-rejected", helper)
        body = APP.split("-(void)failConnection:(NSString*)message", 1)[1].split("-(NSData*)ssidForRow:", 1)[0]
        self.assertIn("security:(AthApp::NetworkSecurity)securityapKick:(BOOL)apKick{", body)
        self.assertLess(body.index("BOOLprompt=!wasAuthorized&&!apKick&&"), body.index("if(wasAuthorized||apKick){"))
        # Both stage-0 and stage-11 paths classify the driver error string.
        tick = APP.split("-(void)tick:(NSTimer*)timer{", 1)[1]
        self.assertEqual(tick.count("apKick:IsAPKickError(status.error)"), 2)
        # Raw error forensics: both failure paths log the driver's error string
        # (the deauth race erased it before the app's next poll).
        self.assertEqual(tick.count("connect-stage-failedstage=%uerror=%sap-kick=%d"), 2)
        # Supplicant/EAPOL failures stay non-AP: they keep the prompt path.
        self.assertEqual(APP.count("apKick:NO"), 3)
        # The retry starts from the cached rows of the last scan; a failed
        # cached attempt falls back to the kick-recovery scan.
        kick = body.split("if(wasAuthorized||apKick){", 1)[1].split("//Password-class", 1)[0]
        self.assertIn("_kickRecoveryPending=YES;", kick)
        self.assertIn("[selfrefresh:nil];", kick)

    def test_status_icon_has_no_unused_connecting_flag(self):
        render = APP.split("-(void)updateStatusIcon{", 1)[1].split("-(void)updateMenuProgress:", 1)[0]
        # Keep -Wall -Wextra -Werror clean: this state was superseded by `animating`.
        self.assertNotIn("BOOLconnecting=", render)

    def test_native_style_ath10k_wifi_menu_control(self):
        menu = APP.split("-(void)rebuildStatusMenu{", 1)[1].split("-(void)connectSavedNetwork:", 1)[0]
        toggle = APP.split("-(void)toggleWiFiEnabled:(id)sender{", 1)[1].split("-(void)updateStatusIcon{", 1)[0]
        icon = APP.split("-(void)updateStatusIcon{", 1)[1].split("-(void)updateMenuProgress:", 1)[0]
        self.assertIn("AthControl::WiFiEnabledrequest:&request", toggle)
        self.assertIn("BOOLenabled=fromSwitch?((NSSwitch*)sender).state==NSControlStateValueOn:!_wifiEnabled", toggle)
        self.assertIn("request.index=enabled?1u:0u", toggle)
        self.assertIn('CFSTR("Ath10kWiFiEnabled")', APP)
        self.assertIn("IORegistryEntryGetRegistryEntryID(service,&actual)", APP)
        self.assertIn("actual==_trafficServiceID", APP)
        self.assertIn("NSSwitch", APP)
        self.assertIn("controlSize=NSControlSizeRegular", APP)
        self.assertIn("_toggle.target=target", APP)
        self.assertIn("_toggle.action=action", APP)
        self.assertIn('L(@"Wi-Fi")', APP)
        self.assertIn('L(@"Wi-Fi:On")', APP)
        self.assertIn('L(@"Wi-Fi:Off")', APP)
        self.assertIn('L(@"TurnWi-FiOff")', APP)
        self.assertIn('L(@"TurnWi-FiOn")', APP)
        self.assertIn("menu.autoenablesItems=NO", menu)
        self.assertIn("WiFiToggleMenuRowViewalloc]initWithEnabled:", menu)
        self.assertIn("action:@selector(toggleWiFiEnabled:)", menu)
        self.assertIn("BOOLfromSwitch=[senderisKindOfClass:NSSwitch.class]", toggle)
        self.assertIn("if(fromSwitch)\n\t\t[_statusMenucancelTracking]", toggle)
        self.assertIn("wifi.slash", icon)
        self.assertIn("if(_wifiEnabledKnown&&_wifiEnabled&&_wifiRuntimeActive&&_wifiNetworkAvailable)", menu)
        self.assertNotIn("_wifiStateMenuItem", APP)
        self.assertNotIn("EnableAth10kWi-Fi", APP)
        self.assertNotIn("_wifiEnabledButton", APP)
        script = (ROOT / "scripts/build-connectivity.sh").read_text()
        self.assertNotIn("Ath10kAppBuildTag", script)
        self.assertIn("<key>CFBundleShortVersionString</key>", script)

    def test_wifi_toggle_row_matches_native_switch_reference_layout(self):
        view = APP.split("@implementationWiFiToggleMenuRowView", 1)[1].split("@end", 1)[0]
        self.assertIn("NSMakeRect(0,0,width,33)", APP)
        self.assertIn('labelWithString:L(@"Wi-Fi")', view)
        self.assertIn("systemFontOfSize:14weight:NSFontWeightSemibold", view)
        self.assertIn("constCGFloatinset=kWiFiToggleRowHorizontalInset", view)
        self.assertIn("width-inset-switchSize.width-inset-gap", view)
        self.assertIn("width-inset-switchSize.width", view)
        self.assertNotIn("NSMakeRect(0,0,width,44)", APP)
        self.assertIn("NSControlSizeRegular", view)

    def test_network_card_height_tracks_visible_controls(self):
        layout = APP.split("-(void)applicationDidFinishLaunching:", 1)[1].split("-(void)initialScanOrLoad", 1)[0]
        self.assertIn("constCGFloatnetworkHeight=158.0;", layout)
        self.assertIn(
            "networkHeading.frame=NSMakeRect(innerX,networkY+networkHeight-cardTopInset-cardHeadingHeight,",
            layout,
        )
        self.assertIn("_networkScanSpinner=[[NSProgressIndicatoralloc]initWithFrame:NSMakeRect(innerX+innerWidth-14,networkY+126,14,14)];", layout)
        self.assertIn("networkHint.font=[NSFontsystemFontOfSize:kTextFontSize];", layout)
        self.assertIn("networkHint.frame=NSMakeRect(innerX,networkY+100,innerWidth,networkHint.normalizedLineHeight);", layout)
        self.assertIn("_networks=[[NSPopUpButtonalloc]initWithFrame:NSMakeRect(innerX,networkY+66,", layout)
        self.assertIn("_refresh.frame=NSMakeRect(actionX,networkY+66,actionWidth,30);", layout)
        self.assertIn("passwordLabel.frame=NSMakeRect(innerX,networkY+47,", layout)
        self.assertIn("passwordLabel.font=[NSFontsystemFontOfSize:kTextFontSize];", layout)
        self.assertIn("_password=[[NSSecureTextFieldalloc]initWithFrame:NSMakeRect(innerX,networkY+17,", layout)
        self.assertIn("_connect.frame=NSMakeRect(actionX,networkY+14,actionWidth,30);", layout)
        self.assertNotIn("_remember", layout)
        self.assertNotIn("networkHeight=230.0", layout)

    def test_card_headings_share_style_line_height_and_top_inset(self):
        layout = APP.split("-(void)applicationDidFinishLaunching:", 1)[1].split("-(void)initialScanOrLoad", 1)[0]
        self.assertIn("constCGFloatcardHeadingFontSize=14.0;", layout)
        self.assertIn("cardHeadingFont=[NSFontboldSystemFontOfSize:cardHeadingFontSize];", layout)
        self.assertIn("constCGFloatcardHeadingHeight=NormalizedTextLineHeight(cardHeadingFont);", layout)
        self.assertIn("constCGFloatcardTopInset=14.0;", layout)
        self.assertIn("networkHeading.font=cardHeadingFont;", layout)
        self.assertIn("statusHeading.font=cardHeadingFont;", layout)
        self.assertEqual(layout.count("normalizedLineHeight=cardHeadingHeight;"), 2)
        self.assertEqual(layout.count("cardTopInset-cardHeadingHeight"), 2)
        self.assertIn("constCGFloatstatusHeight=116.0;", layout)

    def test_text_line_heights_use_one_normalized_scale(self):
        self.assertIn("kTextLineHeightScale=1.4", APP)
        helper = APP.split("-(void)applyNormalizedLineHeight{", 1)[1].split("-(void)setStringValue:", 1)[0]
        self.assertIn("paragraph.minimumLineHeight=self.normalizedLineHeight;", helper)
        self.assertIn("paragraph.maximumLineHeight=self.normalizedLineHeight;", helper)
        self.assertIn("paragraph.lineSpacing=0.0;", helper)
        self.assertIn("NSParagraphStyleAttributeName", helper)
        setter = APP.split("-(void)setStringValue:(NSString*)aString{", 1)[1].split("-(void)setAttributedStringValue:", 1)[0]
        self.assertIn("[selfapplyNormalizedLineHeight];", setter)
        measure = APP.split("staticCGFloatNormalizedTextLineHeight(NSFont*font){", 1)[1].split("staticCGFloatTextHeight(", 1)[0]
        self.assertIn("ceil(font.pointSize*kTextLineHeightScale)", measure)
        text_height = APP.split("staticCGFloatTextHeight(", 1)[1].split("structMacCrypto", 1)[0]
        self.assertIn("LineHeightTextField*label=[LineHeightTextFieldwrappingLabelWithString:text]", text_height)
        self.assertIn("label.normalizedLineHeight=NormalizedTextLineHeight(font);", text_height)
        layout = APP.split("-(void)applicationDidFinishLaunching:", 1)[1].split("-(void)initialScanOrLoad", 1)[0]
        for field, font in (
            ("title", "titleFont"),
            ("subtitle", "subtitleFont"),
            ("networkHint", "networkHint.font"),
            ("passwordLabel", "passwordLabel.font"),
            ("foot", "footFont"),
        ):
            self.assertIn(f"{field}.normalizedLineHeight=NormalizedTextLineHeight({font});", layout)
        self.assertIn("statusText.normalizedLineHeight=statusLineHeight;", layout)
        self.assertIn("NSMakeRect(innerX,statusY+44,innerWidth,2.0*statusLineHeight)", layout)

    def test_secondary_hint_colors_and_top_inset_are_consistent(self):
        layout = APP.split("-(void)applicationDidFinishLaunching:", 1)[1].split("-(void)initialScanOrLoad", 1)[0]
        self.assertIn("kWindowTopInset=8.0", APP)
        self.assertIn("+titleHeight+kWindowTopInset;", layout)
        self.assertIn("networkHint.textColor=NSColor.secondaryLabelColor;", layout)
        self.assertIn("passwordLabel.textColor=NSColor.secondaryLabelColor;", layout)
        self.assertIn("statusText.textColor=NSColor.secondaryLabelColor;", layout)

    def test_wifi_toggle_row_aligns_with_saved_networks_native_separator(self):
        # AppKit's existing separator alignment was refined to a 12 pt horizontal inset;
        # anchor the label and switch to those same visible endpoints.
        view = APP.split("@implementationWiFiToggleMenuRowView", 1)[1].split("@end", 1)[0]
        menu = APP.split("-(void)rebuildStatusMenu{", 1)[1].split("-(void)connectSavedNetwork:", 1)[0]
        self.assertIn("kWiFiToggleRowHorizontalInset=12.0", APP)
        self.assertIn("constCGFloatinset=kWiFiToggleRowHorizontalInset", view)
        self.assertIn("NSMakeRect(inset,floor((height-20)/2)", view)
        self.assertIn("width-inset-switchSize.width-inset-gap", view)
        self.assertIn("width-inset-switchSize.width", view)
        self.assertIn("nativeseparatoredgesaboveSavedNetworks", view)
        self.assertNotIn("WiFiToggleMenuSeparatorView", APP)
        self.assertNotIn("wifiDivider", APP)
        self.assertNotIn("_menuHeading", APP)
        self.assertNotIn("Connectedto%@", menu)
        self.assertNotIn("Connectingto%@", menu)
        toggle_add = menu.index("[menuaddItem:_wifiToggleMenuItem];")
        saved_divider = menu.index("[menuaddItem:NSMenuItem.separatorItem];", toggle_add)
        self.assertLess(toggle_add, saved_divider)
        self.assertNotIn("Connectedto", menu[toggle_add:saved_divider])
        self.assertNotIn("WiFiToggleMenuSeparatorView", menu)

    def test_nearby_networks_heading_visible_text_aligns_with_existing_separators(self):
        menu = APP.split("-(void)rebuildStatusMenu{", 1)[1].split("-(void)connectSavedNetwork:", 1)[0]
        heading = menu.split('NSTextField*headingLabel=[NSTextFieldlabelWithString:L(@"NearbyNetworks")];', 1)[1].split(
            "[headingViewaddSubview:headingLabel];", 1
        )[0]
        # In the supplied first-scan screenshot, the label's visible glyph
        # begins about 3 pt inside its NSTextField frame. Offset only the
        # frame so rendered text aligns with the existing native separator.
        self.assertIn("kNearbyNetworksHeadingFrameInset=12.0", APP)
        self.assertIn("headingLabel.frame=NSMakeRect(kNearbyNetworksHeadingFrameInset,2,", heading)
        self.assertIn("[menuaddItem:NSMenuItem.separatorItem];", menu)
        self.assertNotIn("WiFiToggleMenuSeparatorView", APP)
        self.assertNotIn("wifiDivider", APP)

    def test_wifi_toggle_accessibility_follows_actual_driver_state(self):
        view = APP.split("@implementationWiFiToggleMenuRowView", 1)[1].split("@end", 1)[0]
        self.assertIn('_toggle.accessibilityLabel=L(@"Wi-Fi")', view)
        self.assertIn("_toggle.accessibilityValue=", view)
        self.assertIn("_toggle.accessibilityHelp=", view)
        self.assertIn("_toggle.state=(known&&enabled)?NSControlStateValueOn:NSControlStateValueOff", view)

    def test_native_style_wifi_control_is_not_system_interface_power(self):
        toggle = APP.split("-(void)toggleWiFiEnabled:(id)sender{", 1)[1].split("-(void)updateStatusIcon{", 1)[0]
        self.assertIn("AthControl::WiFiEnabled", toggle)
        self.assertNotIn("CWInterface", APP)
        self.assertNotIn("setPower:", APP)
        self.assertIn("macOS network-interface state is unchanged", APP_RAW)
        self.assertIn("_wifiRuntimeActive", APP)
        self.assertIn("BOOLcanToggle=_wifiEnabledKnown&&runtimeActive&&!_wakeRecoveryPending&&_driver!=0", APP)
        self.assertIn("_wifiToggleMenuItem.enabled=canToggle", APP)
        self.assertIn("_toggle.enabled=known&&controlEnabled", APP)

    def test_menu_network_rows_require_effective_interface_availability(self):
        menu = APP.split("-(void)rebuildStatusMenu{", 1)[1].split("-(void)connectSavedNetwork:", 1)[0]
        status = APP.split("-(void)tick:(NSTimer*)timer{", 1)[1].split("-(void)finishScan:", 1)[0]
        # Keep the saved-profile collection in the scope shared by saved and nearby rows.
        self.assertLess(
            menu.index("NSArray<NSData*>*profiles=[selfsavedNetworks]"),
            menu.index("if(_wifiEnabledKnown&&_wifiEnabled&&_wifiRuntimeActive&&_wifiNetworkAvailable)"),
        )
        self.assertIn("if(ssid&&[profilescontainsObject:ssid]", menu)
        self.assertIn("_wifiNetworkAvailable=(status.flags&1024u)!=0", status)
        self.assertIn("&&_wifiNetworkAvailable)", menu)
        self.assertIn('L(@"Wi-FiisOff")', menu)
        self.assertIn('L(@"EnablethemacOSnetworkinterfacebeforescanningorconnecting.")', menu)

    def test_wifi_off_immediately_clears_menu_state_and_controls(self):
        toggle = APP.split("-(void)toggleWiFiEnabled:(id)sender{", 1)[1].split("-(void)updateStatusIcon{", 1)[0]
        progress = APP.split("-(void)updateMenuProgress:", 1)[1].split("-(void)menuWillOpen:", 1)[0]
        self.assertIn("_wifiNetworkAvailable=NO", toggle)
        self.assertNotIn("_remember", toggle)
        self.assertIn("[selfupdateStatusIcon];", progress)
        self.assertNotIn("_menuHeading", APP)
        self.assertNotIn("Connectedto%@", progress)

    def test_passwords_save_automatically_and_saved_networks_use_keychain(self):
        selection = APP.split("-(void)networkSelectionChanged:", 1)[1].split("-(BOOL)readWiFiEnabledFromRegistry:", 1)[0]
        self.assertIn("[selfresetPasswordControlsForRow:data];", selection)
        self.assertIn("matchesSavedSecurity([selfsavedSecurity:ssid],security)", selection)
        self.assertIn("[selfconnect:sender];", selection)
        reset = APP.split("-(void)resetPasswordControlsForRow:(NSData*)data{", 1)[1].split("-(kern_return_t)call:", 1)[0]
        self.assertIn("[selfclearPasswordField];", reset)
        self.assertNotIn("stringValue=", reset)
        self.assertNotIn("_useSavedPassword", APP_RAW)
        self.assertNotIn("savedPasswordChoiceChanged", APP)
        helper = APP.split("-(NSMutableData*)takeConnectionPasswordForSSID:(NSData*)ssid{", 1)[1].split(
            "-(BOOL)hasSavedPasswordForSSID:", 1
        )[0]
        self.assertIn("[selftakeEnteredPassword]", helper)
        self.assertIn("[selfcopySavedPasswordForSSID:ssid]", helper)
        self.assertLess(helper.index("[selftakeEnteredPassword]"), helper.index("[selfcopySavedPasswordForSSID:ssid]"))
        connect = APP.split("-(void)connect:(id)sender{", 1)[1].split("-(void)scheduleConnectRetry{", 1)[0]
        self.assertEqual(connect.count("takeConnectionPasswordForSSID:selectedSSID"), 2)
        self.assertIn("_passwordForSave=AthAppPasswordCopyData(password);", connect)
        self.assertNotIn("_remember.state", connect)
        self.assertIn("activateIgnoringOtherApps:YES", connect)
        save = APP.split("-(void)saveSuccessfulConnection{", 1)[1].split("-(void)applicationDidFinishLaunching:", 1)[0]
        self.assertNotIn("_remember.state", save)
        self.assertIn("[selfsavePassword:_passwordForSaveforSSID:_pendingSSID]", save)
        self.assertIn("[selfprioritizeSSID:_pendingSSIDsecurity:_connectedSecurity]", save)
        saved_menu = APP.split("-(void)connectSavedNetwork:", 1)[1].split("-(void)makePreferredNetwork:", 1)[0]
        nearby_menu = APP.split("-(void)selectNetworkFromMenu:", 1)[1].split("-(void)showWindow:", 1)[0]
        auto = APP.split(
            "-(BOOL)connectSavedNetworkPreferringBestSignal:(BOOL)bestSignalexcludingSSID:(NSData*)excludedSSIDexhaustedUI:(BOOL)exhaustedUI{",
            1,
        )[1].split("-(void)connect:", 1)[0]
        for body in (saved_menu, nearby_menu, auto):
            self.assertNotIn("_password.stringValue=", body)
        self.assertIn("[selfconnect:profile];", saved_menu)
        self.assertNotIn("_remember", APP_RAW)
        self.assertNotIn("rememberChanged", APP)
        self.assertNotIn("Ath10kRememberAndReconnect", APP_RAW)
        self.assertNotIn('"Reconnect automatically to saved networks"', APP_RAW)
        for table in ("en.lproj", "zh-Hans.lproj"):
            strings = (ROOT / f"app/{table}/Localizable.strings").read_text()
            self.assertNotIn('"Use saved password from Keychain"', strings)
            self.assertNotIn('"Using saved password from Keychain"', strings)
            self.assertNotIn('"Remember password in Keychain and reconnect automatically"', strings)
            self.assertNotIn('"Reconnect automatically to saved networks"', strings)

    def test_password_storage_is_wiped_between_secret_boundaries(self):
        self.assertIn("NSMutableData*_passwordForSave,*_pendingSwitchPassword,*_pendingConnectPassword;", APP)
        self.assertNotIn("NSString*_passwordForSave", APP)
        take = APP.split("-(NSMutableData*)takeEnteredPassword{", 1)[1].split("-(BOOL)hasSavedPasswordForSSID:", 1)[0]
        self.assertIn("AthAppPasswordDataFromString(_password.stringValue)", take)
        self.assertIn('_password.stringValue=@"";', take)
        fail = APP.split("-(void)fail:(NSString*)message{", 1)[1].split("-(void)failConnection:", 1)[0]
        for anchor in (
            "[selfclearPasswordField];",
            "[selfclearPasswordForSave];",
            "[selfclearPendingSwitchPassword];",
            "[selfclearPendingConnectPassword];",
        ):
            self.assertIn(anchor, fail)
        self.assertGreaterEqual(APP.count("[selfclearPasswordForSave];"), 8)
        terminate = APP.split("-(void)applicationWillTerminate:", 1)[1].split("-(void)dealloc", 1)[0]
        self.assertIn("[selfclearPasswordForSave];", terminate)
        self.assertIn("[selfclearPendingConnectPassword];", terminate)
        source = (ROOT / "app/Ath10kPassword.h").read_text()
        self.assertIn("AthSecurity::wipe", source)
        self.assertIn("[NSMutableData dataWithLength:capacity]", source)
        self.assertNotIn("dataUsingEncoding", source)

    def test_quit_is_immediate_without_confirmation(self):
        self.assertNotIn("-(NSApplicationTerminateReply)applicationShouldTerminate:", APP)
        self.assertNotIn("NSAlert", APP_RAW)
        last_window = APP.split("-(BOOL)applicationShouldTerminateAfterLastWindowClosed:", 1)[1].split(
            "-(void)applicationWillTerminate:", 1
        )[0]
        self.assertIn("returnNO;", last_window)
        terminate = APP.split("-(void)applicationWillTerminate:", 1)[1].split("-(void)dealloc", 1)[0]
        self.assertIn("[selfclearPasswordForSave];", terminate)
        self.assertIn("[selfclearPendingConnectPassword];", terminate)
        self.assertIn("if(_driver)\n\t\tIOServiceClose(_driver);", terminate)
        for table in ("en.lproj", "zh-Hans.lproj"):
            strings = (ROOT / f"app/{table}/Localizable.strings").read_text()
            self.assertNotIn('"Disconnect Wi-Fi and quit?"', strings)
            self.assertNotIn(
                '"Ath10k Connectivity manages the active Wi-Fi connection. Quitting disconnects it until the app is opened again."',
                strings,
            )
            self.assertNotIn('"Quit and Disconnect"', strings)
            self.assertNotIn('"Use saved password from Keychain"', strings)

    def test_hidden_ssid_is_explicitly_unsupported(self):
        control = (ROOT / "src/shared/Ath10kControl.hpp").read_text()
        self.assertIn("Hidden\n// networks are not exposed by the current BSS cache/UI", control)
        self.assertIn("not advertised as usable", control)
        self.assertNotIn("Info bit 128 advertises it", control)
        self.assertIn("hidden-SSID networks are not supported", APP_RAW)
        for table in ("en.lproj", "zh-Hans.lproj"):
            strings = (ROOT / f"app/{table}/Localizable.strings").read_text()
            self.assertIn("hidden-SSID networks are not supported", strings)
        readme = (ROOT / "README.md").read_text()
        self.assertIn("隐藏 SSID（不广播网络名） | 不支持", readme)
        self.assertIn("Hidden SSID (non-broadcast network name) | Not supported", readme)

    def test_keychain_namespace_is_repo_owned(self):
        ssid_header = (ROOT / "app/Ath10kSSID.h").read_text()
        self.assertIn('@"com.github.zjr-attention.Ath10kMacApp"', ssid_header)
        # 不再访问上游 br.com.jonasw8.* 命名空间：否则系统授权框会显示上游
        # 名称，并在 ad-hoc 签名变化时触发登录钥匙串密码确认。
        self.assertNotIn("br.com.jonasw8.Ath10kConnectivity", ssid_header)
        self.assertNotIn("io.github.zjrfork", ssid_header)
        self.assertNotIn("SSIDLegacyKeychainQuery", ssid_header)
        self.assertNotIn("SSIDPreviousKeychainQuery", ssid_header)
        for helper in ("SSIDKeychainReadQueries", "SSIDKeychainMigrationQueries"):
            self.assertIn(f"static inline NSArray<NSDictionary*>* {helper}(NSData* ssid)", ssid_header)
        presence = APP.split("-(BOOL)hasSavedPasswordForSSID:(NSData*)ssid{", 1)[1].split(
            "-(NSMutableData*)copySavedPasswordForSSID:", 1
        )[0]
        copy = APP.split("-(NSMutableData*)copySavedPasswordForSSID:(NSData*)ssid{", 1)[1].split(
            "-(void)resetPasswordControlsForRow:", 1
        )[0]
        save = APP.split("-(BOOL)savePassword:", 1)[1].split(
            "-(OSStatus)deleteSavedPasswordForSSID:", 1
        )[0]
        delete = APP.split("-(OSStatus)deleteSavedPasswordForSSID:(NSData*)ssid{", 1)[1].split(
            "-(NSArray<NSDictionary*>*)savedProfiles{", 1
        )[0]
        self.assertIn("SSIDKeychainReadQueries(ssid)", presence)
        self.assertIn("SSIDKeychainReadQueries(ssid)", copy)
        self.assertIn("SSIDKeychainMigrationQueries(ssid)", save)
        self.assertIn("SSIDKeychainFallbackQuery(ssid)", save)
        self.assertIn("SSIDKeychainReadQueries(ssid)", delete)

    def test_menu_keychain_access_is_deferred_until_menu_tracking_ends(self):
        # 菜单 action 同步访问钥匙串会让 NSMenu 保持 tracking，系统钥匙串
        # 授权框拿不到键盘焦点；菜单触发动作必须延迟到菜单关闭后执行。
        menu = APP.split("-(void)runAfterMenuTracking:(dispatch_block_t)action{", 1)[1].split(
            "-(void)selectNetworkFromMenu:(NSMenuItem*)sender{", 1
        )[0]
        self.assertIn("dispatch_async(dispatch_get_main_queue()", menu)
        self.assertIn("activateIgnoringOtherApps:YES", menu)
        for action in ("selectNetworkFromMenu:", "connectSavedNetwork:", "forgetNetworkFromMenu:"):
            body = APP.split(f"- (void){action}(NSMenuItem*)sender{{", 1)
            if len(body) == 1:
                body = APP.split(f"-(void){action}(NSMenuItem*)sender{{", 1)
            self.assertGreaterEqual(len(body), 2, action)
            handler = body[1].split("-(void)", 1)[0]
            self.assertIn("runAfterMenuTracking", handler, action)
        connect = APP.split("-(void)connect:(id)sender{", 1)[1].split("-(void)scheduleConnectRetry{", 1)[0]
        self.assertIn("activateIgnoringOtherApps:YES", connect)

    def test_new_logs_have_no_credentials_or_ssid(self):
        for event in (
            "connect-request",
            "disconnect-request",
            "disconnect-complete",
            "link-authorized",
            "restart-request",
            "keychain-write",
            "keychain-write-legacy",
            "keychain-read",
            "keychain-delete",
            "auto-reconnect-start",
            "kick-recovery-start",
        ):
            lines = [line for line in APP_RAW.splitlines() if "[connection] " + event in line]
            self.assertTrue(lines, event)
            for line in lines:
                log = line.split("NSLog(", 1)[1].split(");", 1)[0]
                self.assertNotIn("password", log.lower())
                self.assertNotIn("ssid", log.lower())


if __name__ == "__main__":
    unittest.main()
