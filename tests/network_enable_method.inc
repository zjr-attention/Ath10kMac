void Ath10kPCIDevice::setNetworkEnabled(bool enabled, bool userIntent)
{
    if (!_ethernetAdapter.setEnableIntent(enabled, userIntent))
        return;
    if (!enabled) {
        if (_connection.stage != Ath10k::LinkStage::Disabled && _connection.disconnect == Ath10k::DisconnectStage::None) {
            _connection.diagnostics.cancelOrigin = userIntent ? "wifi-disabled" : "interface-disabled";
            _connection.cancelRequested = true;
            _connection.portAuthorized = false;
        }
        if (!_wmiScan.completed)
            _wmiScan.cancelRequested = true;
        networkLink(false);
    } else if (networkEnabled() && _connection.stage == Ath10k::LinkStage::Connected && !_connection.cancelRequested && (!_connection.secure || _connection.portAuthorized)) {
        networkLink(true);
    }
    publishConnection();
}
