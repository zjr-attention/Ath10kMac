#pragma once
#include <IOKit/IOTypes.h>
#include "Ath10kDebug.hpp"
namespace Ath10k {
enum class PowerEvent : UInt32 { DeviceOff,
                                 DeviceOn,
                                 SystemSleep,
                                 SystemWake,
                                 SleepCancelled,
                                 CapabilitySleep,
                                 CapabilityWake };
// IOKit power notifications cannot veto forced sleep. Bound the failure
// acknowledgement timeout; never claim verified quiescence on failure.
constexpr UInt32 kPowerFailureAckTimeoutUS = 1000000;
// Changed only under the shared hardware gate. The atomic I/O block is separate.
struct PowerState {
    bool capabilitySleeping = false;
    bool deviceOn = true, rootSleeping = false, needsRestart = false, dmaIsolated = false;
    UInt32 sleeps = 0, wakes = 0, notifications = 0;
    UInt32 deviceOffEvents = 0, deviceOnEvents = 0;
    const char *status = "active";
};
} // namespace Ath10k
