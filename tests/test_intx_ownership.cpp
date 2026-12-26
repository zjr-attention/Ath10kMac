#include <cassert>
#include <cstdint>

namespace {
constexpr uint16_t kPciStatusInterrupt = 0x0008;
constexpr uint32_t kQcaRelevantCause = 0x0007fc00; // firmware + CE causes

enum class Observation : uint8_t { NotRead, ReadFailed, ReadValue };
enum class Ownership : uint8_t { Blocked, Indeterminate, NotOurs, Ours };

struct IntxEvidence {
    bool pmBlocked = false;
    bool stopped = false;
    Observation causeObservation = Observation::NotRead;
    uint32_t cause = 0;
    Observation pciStatusObservation = Observation::NotRead;
    uint16_t pciStatus = 0;
};

// Host-only evidence classifier. It deliberately does not choose an IOKit
// filter return value or initiate a deferred action.
Ownership classify(const IntxEvidence &e)
{
    if (e.pmBlocked || e.stopped)
        return Ownership::Blocked;
    if (e.causeObservation != Observation::ReadValue || e.cause == 0xffffffffu)
        return Ownership::Indeterminate;

    const bool qcaPending = (e.cause & kQcaRelevantCause) != 0;
    const bool pciPending = e.pciStatusObservation == Observation::ReadValue &&
                            (e.pciStatus & kPciStatusInterrupt) != 0;
    const bool pciClear = e.pciStatusObservation == Observation::ReadValue &&
                          (e.pciStatus & kPciStatusInterrupt) == 0;

    // The device cause is the service-source evidence. PCI Status bit 3 is
    // corroboration only; disagreement is not silently resolved either way.
    if (qcaPending && pciClear)
        return Ownership::Indeterminate;
    if (!qcaPending && pciPending)
        return Ownership::Indeterminate;
    return qcaPending ? Ownership::Ours : Ownership::NotOurs;
}
}

int main()
{
    IntxEvidence e;
    assert(classify(e) == Ownership::Indeterminate); // no probe is not no IRQ

    e.pmBlocked = true;
    assert(classify(e) == Ownership::Blocked);
    e.pmBlocked = false;
    e.stopped = true;
    assert(classify(e) == Ownership::Blocked);
    e.stopped = false;

    e.causeObservation = Observation::ReadFailed;
    e.pciStatusObservation = Observation::ReadValue;
    e.pciStatus = kPciStatusInterrupt;
    assert(classify(e) == Ownership::Indeterminate); // PCI status cannot mask cause read failure

    e.causeObservation = Observation::ReadValue;
    e.cause = 0xffffffffu;
    assert(classify(e) == Ownership::Indeterminate); // all-ones is not a valid cause

    e.cause = 0;
    assert(classify(e) == Ownership::Indeterminate); // PCI pending conflicts with QCA cause clear

    e.pciStatus = 0;
    assert(classify(e) == Ownership::NotOurs);
    e.pciStatusObservation = Observation::ReadFailed;
    e.cause = kQcaRelevantCause;
    assert(classify(e) == Ownership::Ours); // unavailable corroboration does not erase QCA cause

    e.pciStatusObservation = Observation::ReadValue;
    e.pciStatus = 0;
    assert(classify(e) == Ownership::Indeterminate); // contradictory evidence
    e.pciStatus = kPciStatusInterrupt;
    assert(classify(e) == Ownership::Ours);

    e.cause = 0x00000001u; // unrelated cause bits are not this driver's source
    assert(classify(e) == Ownership::Indeterminate); // PCI says pending, QCA relevant bits absent
    e.pciStatus = 0;
    assert(classify(e) == Ownership::NotOurs);
    return 0;
}
