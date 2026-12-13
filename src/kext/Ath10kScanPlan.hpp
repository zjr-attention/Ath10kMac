#pragma once
#include "Ath10kHTC.hpp"
#include "Ath10kRegulatory.hpp"
namespace Ath10k {
// Physical channel plan; regulatory policy determines the enabled subset.
struct WMIScanChannel {
    UInt32 channel, frequency;
};
static constexpr WMIScanChannel kWMIScanPlan[] = {
    { 1, 2412 }, { 2, 2417 }, { 3, 2422 }, { 4, 2427 }, { 5, 2432 }, { 6, 2437 }, { 7, 2442 }, { 8, 2447 }, { 9, 2452 }, { 10, 2457 }, { 11, 2462 }, { 12, 2467 }, { 13, 2472 }, { 36, 5180 }, { 40, 5200 }, { 44, 5220 }, { 48, 5240 }, { 52, 5260 }, { 56, 5280 }, { 60, 5300 }, { 64, 5320 }, { 100, 5500 }, { 104, 5520 }, { 108, 5540 }, { 112, 5560 }, { 116, 5580 }, { 120, 5600 }, { 124, 5620 }, { 128, 5640 }, { 132, 5660 }, { 136, 5680 }, { 140, 5700 }, { 144, 5720 }, { 149, 5745 }, { 153, 5765 }, { 157, 5785 }, { 161, 5805 }, { 165, 5825 }
};
static constexpr UInt32 kWMIScanChannelCount = sizeof(kWMIScanPlan) / sizeof(kWMIScanPlan[0]);
static_assert(kWMIScanChannelCount < 64, "scan masks use 64 bits");
static constexpr UInt32 kWMIScanDwellMs = 500, kWMIScanFastDwellMs = 200;
static constexpr UInt32 kWMIScanFirmwareMs = 30000, kWMIScanHostMs = 35000;
// Cancellation has its own bounded drain window. A stuck CE/WMI STOP must
// enter the normal runtime quiesce path rather than wait forever.
static constexpr UInt32 kWMIScanStopHostMs = 5000;
// Conservative host descriptor ceiling, not a regulatory database or TX authorization.
static constexpr UInt8 kWMIScanPowerHalfDbm = 20;
inline bool wmiScanChannelAllowed(UInt32 channel)
{
    for (const auto &c : kWMIScanPlan)
        if (c.channel == channel)
            return true;
    return false;
}
inline UInt32 wmiScanFrequency(UInt32 index) { return index < kWMIScanChannelCount ? kWMIScanPlan[index].frequency : 0; }
inline UInt32 wmiScanChannel(UInt32 index) { return index < kWMIScanChannelCount ? kWMIScanPlan[index].channel : 0; }
// Invalid frequency has a sentinel outside the array and bitmask range.
inline UInt32 wmiScanFrequencyIndex(UInt32 freq)
{
    for (UInt32 i = 0; i < kWMIScanChannelCount; ++i)
        if (kWMIScanPlan[i].frequency == freq)
            return i;
    return kWMIScanChannelCount;
}
inline bool wmiScanFrequencyAllowed(UInt32 freq) { return wmiScanFrequencyIndex(freq) < kWMIScanChannelCount; }
// Conservative host ceiling (10 dBm), not a country regulatory database.
// Board/firmware calibration limits remain in force. DFS is receive-only.
inline bool channelNeedsDFS(UInt32 c) { return c >= 52 && c <= 144 && wmiScanChannelAllowed(c); }
inline bool channelCanConnect(UInt32 c) { return wmiScanChannelAllowed(c) && !channelNeedsDFS(c); }
inline UInt8 channelPowerHalfDbm(UInt32 c) { return wmiScanChannelAllowed(c) ? kWMIScanPowerHalfDbm : 0; }
inline bool channelDefinitionAllowed(UInt32 primary, UInt32 center, UInt32 width, bool stationDFS = false)
{
    if (!wmiScanChannelAllowed(primary) || (!stationDFS && channelNeedsDFS(primary)))
        return false;
    if (width == 20)
        return center == primary;
    if (width == 40) {
        if (primary <= 13) {
            if (center < 3 || center > 11)
                return false;
            return (primary == center - 2 || primary == center + 2) && channelCanConnect(center - 2) && channelCanConnect(center + 2);
        }
        // Standard 40 MHz pairs; 40+44 and 161+165 are not valid pairs.
        const UInt32 pairs[] = { 36, 44, 52, 60, 100, 108, 116, 124, 132, 140, 149, 157 };
        for (UInt32 low : pairs)
            if (center == low + 2 && (primary == low || primary == low + 4))
                return stationDFS || !channelNeedsDFS(primary);
        return false;
    }
    if (width == 80) {
        if (center != 42 && center != 155 && !(stationDFS && (center == 58 || center == 106 || center == 122 || center == 138)))
            return false;
        return primary == center - 6 || primary == center - 2 || primary == center + 2 || primary == center + 6;
    }
    return false; // No 160/80+80, no DFS home channel.
}
inline UInt8 channelDefinitionPowerHalfDbm(UInt32 primary, UInt32 center, UInt32 width)
{
    if (!channelDefinitionAllowed(primary, center, width))
        return 0;
    UInt8 limit = channelPowerHalfDbm(primary);
    if (width > 20) {
        const int first = width == 40 ? -2 : -6;
        const int last = width == 40 ? 2 : 6;
        for (int offset = first; offset <= last; offset += 4) {
            const UInt8 part = channelPowerHalfDbm(static_cast<UInt32>(static_cast<int>(center) + offset));
            if (part < limit)
                limit = part;
        }
    }
    return limit;
}
inline UInt8 regulatoryScanPower(const RegulatoryPolicy &p, UInt32 c, bool active)
{
    if (!wmiScanChannelAllowed(c) || (active && channelNeedsDFS(c)))
        return 0;
    UInt8 limit = regulatoryPower(p, c, c, 20, active, active);
    if (p.scanCountry) {
        const UInt8 requested = countryPower(p.scanCountry, c, 20, p.indoor, active, false, active);
        if (requested < limit)
            limit = requested;
    }
    return limit;
}
inline bool regulatoryScanChannel(const RegulatoryPolicy &p, UInt32 c)
{
    return regulatoryScanPower(p, c, false) != 0;
}
inline bool regulatoryScanChannelFast(const RegulatoryPolicy &p, UInt32 c)
{
    return channelCanConnect(c) && regulatoryScanChannel(p, c);
}
inline bool regulatoryScanChannelForMode(const RegulatoryPolicy *p, UInt32 c, bool fast, bool active = false)
{
    if (active) {
        // START_SCAN has no per-channel TX power override. Never probe where
        // the intersection is below the ceiling already programmed in the
        // firmware's base SCAN_CHAN_LIST, even if receive would be legal.
        if (!p || !fast || !channelCanConnect(c))
            return false;
        const UInt8 programmed = regulatoryPower(*p, c, c, 20, false);
        return programmed && regulatoryScanPower(*p, c, true) >= programmed;
    }
    if (fast)
        return p ? regulatoryScanChannelFast(*p, c) : channelCanConnect(c);
    return !p || regulatoryScanChannel(*p, c);
}
// 0 = both bands, 2 = 2.4 GHz, 5 = 5 GHz. Connected auto-scan uses this
// filter so it stays off DFS and spends only a short time away from the AP.
inline UInt32 wmiScanBandForChannel(UInt32 c) { return c <= 14 ? 2u : 5u; }
inline bool wmiScanChannelInBand(UInt32 c, UInt32 band)
{
    return !band || wmiScanBandForChannel(c) == band;
}
inline bool regulatoryScanChannelForModeBand(const RegulatoryPolicy *p, UInt32 c, bool fast, UInt32 band, bool active = false)
{
    return wmiScanChannelInBand(c, band) && regulatoryScanChannelForMode(p, c, fast, active);
}
inline UInt32 regulatoryScanCountForModeBand(const RegulatoryPolicy *p, bool fast, UInt32 band, bool active = false)
{
    UInt32 count = 0;
    for (const auto &c : kWMIScanPlan)
        if (regulatoryScanChannelForModeBand(p, c.channel, fast, band, active))
            ++count;
    return count;
}
// A scan's planned set is the exact regulatory/mode/band-filtered set sent in
// START_SCAN. Keep it separate from the physical channel table and from
// channel-info samples, which are optional firmware telemetry.
inline UInt64 regulatoryScanMaskForModeBand(const RegulatoryPolicy *p, bool fast, UInt32 band, bool active = false)
{
    UInt64 mask = 0;
    for (UInt32 i = 0; i < kWMIScanChannelCount; ++i)
        if (regulatoryScanChannelForModeBand(p, kWMIScanPlan[i].channel, fast, band, active))
            mask |= 1ULL << i;
    return mask;
}
inline UInt32 wmiScanMaskCount(UInt64 mask)
{
    UInt32 count = 0;
    while (mask) {
        mask &= mask - 1;
        ++count;
    }
    return count;
}
inline UInt32 wmiScanVisitedPlannedCount(UInt64 plannedMask, UInt64 visitedMask)
{
    return wmiScanMaskCount(plannedMask & visitedMask);
}
inline UInt32 wmiScanCoveragePercent(UInt64 plannedMask, UInt64 visitedMask)
{
    const UInt32 planned = wmiScanMaskCount(plannedMask);
    return planned ? (wmiScanVisitedPlannedCount(plannedMask, visitedMask) * 100u) / planned : 0u;
}
inline bool wmiScanCoverageComplete(UInt64 plannedMask, UInt64 visitedMask)
{
    return plannedMask && (visitedMask & plannedMask) == plannedMask;
}
// START_SCAN's active/passive flag applies to the entire command. Preserve
// the full quick-scan receive coverage: if any intended channel cannot be
// probed legally, use one passive quick scan instead of silently dropping it.
inline bool regulatoryQuickScanActive(const RegulatoryPolicy &p, UInt32 band)
{
    const UInt32 passive = regulatoryScanCountForModeBand(&p, true, band);
    return passive && passive == regulatoryScanCountForModeBand(&p, true, band, true);
}
inline UInt32 regulatoryScanCountForMode(const RegulatoryPolicy *p, bool fast)
{
    UInt32 count = 0;
    for (const auto &c : kWMIScanPlan)
        if (regulatoryScanChannelForMode(p, c.channel, fast))
            ++count;
    return count;
}
inline UInt32 regulatoryScanCount(const RegulatoryPolicy *p)
{
    return regulatoryScanCountForMode(p, false);
}
// WMI channel packed power bytes: min, max, regulatory, class;
// antenna gain, max TX, reserved, reserved. Powers use half-dBm.
inline void writeChannelPower(UInt8 *reg0, UInt8 *reg1, UInt8 halfDbm)
{
    htcWriteLE32(reg0, (UInt32(halfDbm) << 8) | (UInt32(halfDbm) << 16));
    htcWriteLE32(reg1, UInt32(halfDbm) << 8);
}
} // namespace Ath10k
