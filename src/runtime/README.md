# Runtime and power

Runtime and power translation units are grouped here. Hardware lifecycle ownership
remains with `Ath10kPCIDevice`; no initialization, teardown, interrupt, or sleep/wake
ordering was changed by this move.

`Ath10kRXReserveRuntime.hpp` owns the RX reserve's IOKit scheduling handles.
Its public interface deliberately exposes operations (`lockReserve`,
`unlockReserve`, `ownsTimer`, `rearm`, `stopTimer`) rather than raw handle
pointers. The device remains responsible for mbuf allocation/free and reserve
policy; this boundary does not yet move the RX datapath into Runtime.

The RX Reserve Runtime is non-copyable/non-movable because it owns IOKit handles
and packet storage. Its counters and queue depth share the Runtime lock. Teardown
requires a successful synchronous WorkLoop barrier: a failed `runAction()`
leaves the Timer and handles intact so the device can retry rather than freeing
resources while a callback may still be executing.
