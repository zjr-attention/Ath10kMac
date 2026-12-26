#include <cassert>
#include <cstdio>
#include "Ath10kRuntimeINTx.hpp"

using namespace Ath10k::RuntimeINTx;

int main()
{
    constexpr uint32_t kDeviceCause = 0x0000000fu;
    const CauseReadResult failures[] = {
        CauseReadResult::Deferred,
        CauseReadResult::Denied,
        CauseReadResult::Fault,
        CauseReadResult::AllOnes,
    };

    // Only a successful, non-all-ones read can establish ownership.
    auto owned = classifyCause({ CauseReadResult::Granted, 0x4 }, kDeviceCause);
    assert(owned.ownership == Ownership::Owned);
    assert(filterDecision(owned) == FilterDecision::ClaimAndSchedule);

    auto other = classifyCause({ CauseReadResult::Granted, 0x100 }, kDeviceCause);
    assert(other.ownership == Ownership::NotOurs);
    assert(filterDecision(other) == FilterDecision::IgnoreSharedInterrupt);

    for (CauseReadResult failure : failures) {
        auto unresolved = classifyCause({ failure, 0 }, kDeviceCause);
        assert(unresolved.ownership == Ownership::Unresolved);
        assert(filterDecision(unresolved) == FilterDecision::UnresolvedNeedsPlatformPolicy);
        ActionFlow flow;
        assert(!flow.schedule(filterDecision(unresolved)));
        assert(flow.state == ActionState::Unresolved);
        assert(!flow.beginMask());
    }

    auto allOnes = classifyCause({ CauseReadResult::Granted, 0xffffffffu }, kDeviceCause);
    assert(allOnes.ownership == Ownership::Unresolved);
    assert(allOnes.readResult == CauseReadResult::AllOnes);
    auto deferredWithUnusableValue = classifyCause(
        { CauseReadResult::Deferred, 0xffffffffu }, kDeviceCause);
    assert(deferredWithUnusableValue.ownership == Ownership::Unresolved);
    assert(deferredWithUnusableValue.readResult == CauseReadResult::Deferred);

    // Action cannot service before positive ownership and successful masking.
    ActionFlow flow;
    assert(flow.schedule(filterDecision(owned)));
    assert(flow.state == ActionState::Scheduled);
    assert(!flow.maskCompleted(true));
    assert(flow.beginMask());
    assert(!flow.beginMask());
    assert(flow.maskCompleted(true));
    assert(flow.state == ActionState::ServiceReady);

    ActionFlow failedMask;
    assert(failedMask.schedule(FilterDecision::ClaimAndSchedule));
    assert(failedMask.beginMask());
    assert(failedMask.maskCompleted(false));
    assert(failedMask.state == ActionState::Failed);
    assert(!failedMask.beginMask());

    ActionFlow ignored;
    assert(ignored.schedule(FilterDecision::IgnoreSharedInterrupt));
    assert(ignored.state == ActionState::Ignored);
    assert(!ignored.beginMask());

    puts("INTx policy model passed: ownership classification, unresolved outcomes, mask-before-service.");
}
