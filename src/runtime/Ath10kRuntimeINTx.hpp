#ifndef ATH10K_RUNTIME_INTX_HPP
#define ATH10K_RUNTIME_INTX_HPP

#include <stdint.h>

// Host-testable INTx policy model. This is deliberately not wired into the
// IOKit filter/action path: unresolved observations require a platform policy.
namespace Ath10k {
namespace RuntimeINTx {

enum class CauseReadResult : uint8_t {
    Granted,
    Deferred,
    Denied,
    Fault,
    AllOnes,
};

struct CauseObservation {
    CauseReadResult result = CauseReadResult::Fault;
    uint32_t cause = 0;
};

enum class Ownership : uint8_t {
    Owned,
    NotOurs,
    Unresolved,
};

struct OwnershipResult {
    Ownership ownership = Ownership::Unresolved;
    CauseReadResult readResult = CauseReadResult::Fault;
    uint32_t cause = 0;
};

static inline OwnershipResult classifyCause(const CauseObservation &observation,
                                            uint32_t deviceCauseMask)
{
    OwnershipResult result;
    result.readResult = observation.result;
    result.cause = observation.cause;
    if (observation.result != CauseReadResult::Granted) {
        result.ownership = Ownership::Unresolved;
        return result;
    }
    if (observation.cause == 0xffffffffu) {
        result.ownership = Ownership::Unresolved;
        result.readResult = CauseReadResult::AllOnes;
        return result;
    }
    result.ownership = (observation.cause & deviceCauseMask)
        ? Ownership::Owned : Ownership::NotOurs;
    return result;
}

enum class FilterDecision : uint8_t {
    ClaimAndSchedule,
    IgnoreSharedInterrupt,
    UnresolvedNeedsPlatformPolicy,
};

static inline FilterDecision filterDecision(const OwnershipResult &ownership)
{
    switch (ownership.ownership) {
    case Ownership::Owned:
        return FilterDecision::ClaimAndSchedule;
    case Ownership::NotOurs:
        return FilterDecision::IgnoreSharedInterrupt;
    case Ownership::Unresolved:
    default:
        return FilterDecision::UnresolvedNeedsPlatformPolicy;
    }
}

enum class ActionState : uint8_t {
    Idle,
    Scheduled,
    Masking,
    ServiceReady,
    Ignored,
    Unresolved,
    Failed,
};

// Pure transition model for the positively-owned path. A successful mask is
// a hard prerequisite for CE/WMI servicing. No rollback/re-enable is modeled.
struct ActionFlow {
    ActionState state = ActionState::Idle;

    bool schedule(FilterDecision decision)
    {
        if (state != ActionState::Idle)
            return false;
        if (decision == FilterDecision::ClaimAndSchedule) {
            state = ActionState::Scheduled;
            return true;
        }
        if (decision == FilterDecision::IgnoreSharedInterrupt) {
            state = ActionState::Ignored;
            return true;
        }
        state = ActionState::Unresolved;
        return false;
    }

    bool beginMask()
    {
        if (state != ActionState::Scheduled)
            return false;
        state = ActionState::Masking;
        return true;
    }

    bool maskCompleted(bool succeeded)
    {
        if (state != ActionState::Masking)
            return false;
        state = succeeded ? ActionState::ServiceReady : ActionState::Failed;
        return true;
    }
};

} // namespace RuntimeINTx
} // namespace Ath10k

#endif // ATH10K_RUNTIME_INTX_HPP
