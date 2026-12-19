#pragma once
#include <stdint.h>

namespace Ath10k {
// Fixed-size, pointer-free diagnostic record. x86_64 little-endian wire format.
// Uptime excludes sleep; sequence is the authoritative ordering within an instance.
enum class PMTraceEvent : uint32_t {
    BeforeSuperStart = 1,
    AfterSuperStart,
    BeforePMInit,
    AfterPMInit,
    AfterJoin,
    RegisterResult,
    InitialRequestResult,
    RuntimeSample,
    PolicyMakerEnter,
    PolicyMakerReturn,
    PriorityRoot,
    GeneralRoot,
    ProviderInterest,
    ProviderWill,
    ProviderDid,
    SetStateEnter,
    SetStateReturn,
    Stop,
    GeneralRegistration,
    ProviderDeregister,
    PriorityCapability,
    BeforeNetworkAttach,
    AfterNetworkAttach,
    AfterRegisterRequest,
    AfterInitialRequest,
    InitialOnSample,
    PowerDispatchEnter,
    PowerDispatchReturn
};
struct PMTraceRecord {
    uint64_t uptimeMs;
    uint32_t sequence, event, a, b, c, reserved;
};
static_assert(sizeof(PMTraceRecord) == 32, "PM trace wire record");
struct PMTrace {
    static constexpr uint32_t capacity = 32;
    PMTraceRecord records[capacity] {};
    uint32_t sequence = 0, next = 0, count = 0;
    // First occurrence of each startup milestone; never overwritten by runtime traffic.
    PMTraceRecord startup[capacity] {};
    uint32_t startupCount = 0, startupMask = 0;
    uint32_t generalSuppressed = 0, clamshellCalls = 0, assertionCalls = 0;
    uint32_t policyCalls = 0, setStateCalls = 0, priorityCalls = 0, generalCalls = 0, providerWill = 0, providerDid = 0;
    // Per-source root-domain message counters. Keep these independent of the
    // bounded event ring so a burst cannot erase evidence of a transition.
    uint32_t priorityWillSleep = 0, priorityWillPowerOn = 0, priorityPoweredOn = 0, priorityCanSleep = 0, priorityWillNotSleep = 0, priorityCapability = 0, priorityOther = 0;
    uint32_t generalWillSleep = 0, generalWillPowerOn = 0, generalPoweredOn = 0, generalCanSleep = 0, generalWillNotSleep = 0, generalCapability = 0, generalOther = 0;
    uint32_t powerDispatchCalls = 0, powerDispatchSuccess = 0, powerDispatchFailures = 0;
    bool add(uint64_t ms, PMTraceEvent event, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0)
    {
        const uint32_t id = static_cast<uint32_t>(event);
        const PMTraceRecord record = { ms, ++sequence, id, a, b, c, 0 };
        switch (event) {
        case PMTraceEvent::PolicyMakerEnter:
            ++policyCalls;
            break;
        case PMTraceEvent::SetStateEnter:
            ++setStateCalls;
            break;
        case PMTraceEvent::PriorityRoot:
            ++priorityCalls;
            break;
        case PMTraceEvent::GeneralRoot:
            ++generalCalls;
            break;
        case PMTraceEvent::ProviderWill:
            ++providerWill;
            break;
        case PMTraceEvent::ProviderDid:
            ++providerDid;
            break;
        case PMTraceEvent::PowerDispatchEnter:
            ++powerDispatchCalls;
            break;
        case PMTraceEvent::PowerDispatchReturn:
            if (a == 0) ++powerDispatchSuccess;
            else ++powerDispatchFailures;
            break;
        default:
            break;
        }
        if (event == PMTraceEvent::PriorityRoot || event == PMTraceEvent::GeneralRoot) {
            uint32_t *willSleep = event == PMTraceEvent::PriorityRoot ? &priorityWillSleep : &generalWillSleep;
            uint32_t *willPowerOn = event == PMTraceEvent::PriorityRoot ? &priorityWillPowerOn : &generalWillPowerOn;
            uint32_t *poweredOn = event == PMTraceEvent::PriorityRoot ? &priorityPoweredOn : &generalPoweredOn;
            uint32_t *canSleep = event == PMTraceEvent::PriorityRoot ? &priorityCanSleep : &generalCanSleep;
            uint32_t *willNotSleep = event == PMTraceEvent::PriorityRoot ? &priorityWillNotSleep : &generalWillNotSleep;
            uint32_t *capability = event == PMTraceEvent::PriorityRoot ? &priorityCapability : &generalCapability;
            uint32_t *other = event == PMTraceEvent::PriorityRoot ? &priorityOther : &generalOther;
            switch (a) {
            case 0xe0000270u: ++*canSleep; break; // kIOMessageCanSystemSleep
            case 0xe0000280u: ++*willSleep; break; // kIOMessageSystemWillSleep
            case 0xe0000320u: ++*willPowerOn; break; // kIOMessageSystemWillPowerOn
            case 0xe0000300u: ++*poweredOn; break; // kIOMessageSystemHasPoweredOn
            case 0xe0000290u: ++*willNotSleep; break; // kIOMessageSystemWillNotSleep
            case 0xe0000340u: ++*capability; break; // kIOMessageSystemCapabilityChange
            default: ++*other; break;
            }
        }
        // These are the two high-frequency general messages observed on 15.8.3.
        // Keep cumulative counts, but never evict transition history with them.
        // Other general messages (including unknown IDs) are retained.
        if (event == PMTraceEvent::GeneralRoot && (a == 0xe0034100u || a == 0xe0034150u)) {
            ++generalSuppressed;
            if (a == 0xe0034100u)
                ++clamshellCalls;
            else
                ++assertionCalls;
            return false;
        }
        records[next] = record;
        next = (next + 1) % capacity;
        if (count < capacity)
            ++count;
        const bool milestone = (id >= 1 && id <= 10) || id == 13 || id == 16 || id == 17 || id == 19 || (id >= 22 && id <= 26);
        if (milestone && !(startupMask & (1u << id)) && startupCount < capacity) {
            startupMask |= 1u << id;
            startup[startupCount++] = record;
        }
        return true;
    }
    uint32_t copyStartup(PMTraceRecord (&out)[capacity]) const
    {
        for (uint32_t i = 0; i < startupCount; ++i)
            out[i] = startup[i];
        return startupCount;
    }
    // Caller supplies capacity records. Oldest first, no unused records exported.
    uint32_t copyOrdered(PMTraceRecord (&out)[capacity]) const
    {
        const uint32_t first = (next + capacity - count) % capacity;
        for (uint32_t i = 0; i < count; ++i)
            out[i] = records[(first + i) % capacity];
        return count;
    }
};
} // namespace Ath10k
