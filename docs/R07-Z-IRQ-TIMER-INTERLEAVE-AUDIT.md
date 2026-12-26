# R07-Z — Runtime IRQ / timer interleave audit

Date: 2026-12-22  
Baseline: R07-Y full source package.  
Scope: static review and host regression contracts for the MSI/INTx WorkLoop Action and periodic timer interaction.

## Findings

1. The WMI timer is created with `kIOTimerEventSourceOptionsPriorityWorkLoop` and added to `_wmiWorkLoop`. The runtime IRQ Filter Event Source is also added to `_wmiWorkLoop`. Their Actions therefore share the same WorkLoop serialization domain in the current source.
2. `runtimeIRQAction()` masks the device, acknowledges CE host interrupt status, services runtime work, then checks RX pending MPDUs and the CE wrapper summary. If work remains it schedules the timer for 1 ms before attempting runtime power idle; otherwise it verifies unmask before clearing the MSI wake-pending marker.
3. `wmiTimerFired()` checks runtime/power state, masks the IRQ when armed, acknowledges CE status before service, checks RX and CE pending state, and only unmasks when no work remains. Remaining work is rescheduled using the bounded poll interval.
4. This serialization prevents the timer Action and IRQ WorkLoop Action from concurrently executing their shared service path, assuming both Event Sources remain attached to the same live WorkLoop. It does not establish provider-level interrupt delivery, Event Source coalescing semantics, or absence of callbacks during final teardown.
5. `_runtimeIRQDeferred` is a WorkLoop-owned continuation hint, not an atomic event queue or count of pending hardware interrupts. It must not be interpreted as a lossless event counter.
6. `unmaskRuntimeWorkerIRQ()` clears `_runtimeIRQWakePending` only after `unmaskRuntimeWorkerIRQLocked()` has completed its posted-write readback check. Stop also clears it while disarming. This review does not change that policy.

## Production changes

No production C++ changes. No new interrupt policy, CE acknowledgement behavior, or power-management transition was introduced.

## Host validation

`tests/test_runtime_irq_timer_interleave.py` adds eight source-contract checks for common WorkLoop placement, service serialization, bounded timer handoff, mask/ACK/service ordering, pending-work checks before unmask, and wake-pending clear ordering. These tests validate source structure, not actual IOKit scheduling.

## Required macOS validation

- Generate sustained RX/TX traffic while alternating IRQ and timer-driven service; verify no stuck CE cause and no duplicate ownership/free.
- Capture `Ath10kRuntimeIRQ*`, `Ath10kINTx*`, worker/reschedule counters and kernel logs during repeated sleep/wake.
- Exercise partial initialization and stop while timer timeout and IRQ Action are both pending.
- Verify on the target OS that the timer and IRQ Event Sources use the expected WorkLoop and that source removal safely handles delivered callbacks.

No real-device or macOS IOKit runtime test is claimed by this audit.
