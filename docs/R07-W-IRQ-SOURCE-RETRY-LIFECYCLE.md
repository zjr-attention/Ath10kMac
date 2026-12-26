# R07-W — IRQ Event Source Retry Lifecycle

## Finding

`startRuntimeWorkerIRQ()` previously treated a non-null `_runtimeIRQ` pointer as
proof that the event source had been attached to `_wmiWorkLoop`. That was not
true when `IOWorkLoop::addEventSource()` failed after the filter source had
already been allocated. The failure left `_runtimeIRQ != nullptr` and
`_runtimeIRQAdded == false`; a later startup attempt returned success at the
pointer check and skipped attachment.

## Change

- The idempotent fast path now requires both `_runtimeIRQ` and
  `_runtimeIRQAdded`.
- Source allocation and provider-handler handoff occur only when the source
  pointer is absent.
- Every retry with an allocated but unattached source disables that source and
  retries `addEventSource()`.
- `_runtimeIRQAdded` is set only after `addEventSource()` reports success.
- No MSI/INTx ownership, target masking, CE acknowledgement, wake-lock, or
  teardown policy was changed.

## Regression coverage

The runtime IRQ host model now injects a first `addEventSource()` failure,
checks that the source remains allocated but unattached, then retries and
checks that the same source is attached. It also verifies that the raw provider
interrupt is unregistered only once. A source-wiring test checks that production
code's ready fast path requires the attached-state flag.

## Validation

- `python3 -m pytest -q`: 221 tests expected after the new wiring regression.
- `python3 -m unittest discover -s tests -p 'test_*.py' -q`: same Python suite.
- `WORKER_ONLY=1 sh scripts/run-tests.sh`: runtime IRQ and WMI runtime host
  tests run with AddressSanitizer and UndefinedBehaviorSanitizer; broader suite
  reached the later board-flow stage but exceeded the execution time limit.
- macOS Kext build, symbol check, Kext load, IOKit runtime, and physical QCA
  interrupt validation were not performed in this environment.

## Remaining constraints

The host model validates retry control flow, not IOKit attachment semantics on
macOS. A real macOS run must still verify WorkLoop attachment and source
lifetime through failure/retry and teardown. The Event Source remains owned
until `releaseWMIRuntime()` removes it from the WorkLoop and releases it.
