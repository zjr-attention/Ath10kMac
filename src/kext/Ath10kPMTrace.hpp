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
    InitialOnSample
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
        default:
            break;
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
