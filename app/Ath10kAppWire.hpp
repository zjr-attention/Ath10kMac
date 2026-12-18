#pragma once
#include "../src/shared/Ath10kControl.hpp"
#include <stddef.h>
#include "../src/shared/Ath10kSecurity.hpp"

// ABI 1 BSS prefix, RSN IE, optional SNR and optional flags (in that order).
// Never interpret the end of an RSN IE or SNR as BSS flags.
namespace AthApp {
inline uint32_t readLE32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
inline uint64_t readLE64(const uint8_t* p) { return uint64_t(readLE32(p)) | (uint64_t(readLE32(p + 4)) << 32); }
struct BSSView {
    uint16_t rsnLength = 0;
    uint32_t snr = 0, flags = 0;
    bool parse(const uint8_t* data, size_t length) {
	*this = {};
	if (!data || length < 44 || length > sizeof(AthControl::Response::data) || data[0] > 32 || data[1] > 1 || data[41] > 1)
	    return false;
	const uint16_t n = uint16_t(data[42]) | (uint16_t(data[43]) << 8);
	if (n > 257 || n > length - 44)
	    return false;
	const size_t tail = length - 44 - n;
	if (tail != 0 && tail != 4 && tail != 8)
	    return false;
	rsnLength = n;
	if (tail >= 4)
	    snr = readLE32(data + 44 + n);
	if (tail == 8)
	    flags = readLE32(data + 48 + n);
	return true;
    }
};
// Stable persisted authentication identity. Unknown legacy entries are never
// automatically connected, and unsupported networks cannot be saved as usable.
enum NetworkSecurity : uint8_t { Unknown = 0,
				 Open = 1,
				 WPA2CCMP = 2,
				 WPA2TKIPGroup = 3,
				 Unsupported = 4 };
inline bool usableSecurity(NetworkSecurity type) { return type == Open || type == WPA2CCMP || type == WPA2TKIPGroup; }
inline bool matchesSavedSecurity(NetworkSecurity saved, NetworkSecurity observed) { return usableSecurity(saved) && saved == observed; }
inline NetworkSecurity networkSecurity(const uint8_t* data, size_t length) {
    BSSView view;
    if (!view.parse(data, length))
	return Unknown;
    if (!data[1])
	return view.rsnLength ? Unsupported : Open;
    if (!data[41] || !AthSecurity::supportsWPA2(data + 44, view.rsnLength))
	return Unsupported;
    const auto group = AthSecurity::wpa2GroupCipher(data + 44, view.rsnLength);
    return group == AthSecurity::cipherCCMP ? WPA2CCMP : group == AthSecurity::cipherTKIP ? WPA2TKIPGroup
											  : Unsupported;
}
inline bool stationDFS(const AthControl::Response& info) {
    return info.version == AthControl::version && info.length >= 4 && info.length <= sizeof(info.data) && (readLE32(info.data) & 256u);
}
// Info ABI 1 optionally reports the completed/failed scan flags at offset 108.
inline bool scanFailed(const AthControl::Response& info) {
    return info.version == AthControl::version && info.length >= 112 && info.length <= sizeof(info.data) && (readLE32(info.data + 108) & 3u) == 3u;
}
// A cancelled terminal scan may be transport-successful but has partial BSS data.
inline bool scanCancelled(const AthControl::Response& info) {
    return info.version == AthControl::version && info.length >= 112 && info.length <= sizeof(info.data) && (readLE32(info.data + 108) & 5u) == 5u;
}
inline bool deliveredRxBytes(const AthControl::Response& info, uint64_t& bytes) {
    if (info.version != AthControl::version || info.length < 120 || info.length > sizeof(info.data))
	return false;
    bytes = readLE64(info.data + 112);
    return true;
}
inline bool channelSupported(uint8_t channel, bool dfs) { return dfs || !(channel >= 52 && channel <= 144); }
} // namespace AthApp
