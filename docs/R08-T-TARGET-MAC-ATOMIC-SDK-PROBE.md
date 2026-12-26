# R08-T — Target-Mac atomic SDK probe

Date: 2026-12-24

## Goal

Turn the R08-S source/header questions into a reproducible compile-time probe
that runs on the target iMac with the same architecture, deployment target,
Kext mode, and header search order as this repository's Makefile.

## Delivered

- `scripts/verify-osatomic-sdk.sh` resolves `xcrun`'s active macOS SDK and Clang.
- The probe uses the Makefile's relevant flags: `-fapple-kext`, `-mkernel`,
  `-arch x86_64`, `-mmacosx-version-min=11.0`, the active SDK sysroot, and the
  vendored `MacKernelSDK/Headers` before Kernel.framework headers.
- One translation unit checks the declared `OSIncrementAtomic` and
  `OSAddAtomic(0, ...)` signatures using `SInt32` storage.
- A separate translation unit checks `os_atomic_load` only on a genuine
  `atomic_uint` object. It intentionally does not cast the current
  `volatile UInt32` counters to C11 atomic pointers.
- `clang -H` include traces record which `OSAtomic.h` and `machine/atomic.h`
  are actually selected. Environment details and result limits are recorded
  under `build/diagnostics/osatomic-sdk-probe/`.
- The script fails closed off macOS and does not alter production sources.

## Important interpretation

A successful probe establishes only that the selected target-host headers and
compiler accept these API forms under the project's Kext compile flags. It does
not establish runtime semantics for signed overflow, zero-add as a documented
load idiom, mixed OSAtomic/C11 atomic interoperability, lost-update behavior,
interrupt latency, or a coherent multi-counter snapshot. `OSAddAtomic(0, p)`
remains an experimental candidate, not an approved production read primitive.

The existing `powerIOBlocked()` / `powerRestartAllowed()` use of
`OSCompareAndSwap(expected, expected, ...)` is a boolean state predicate; it
does not expose an arbitrary counter value and is not a general counter-load
replacement.

## Host validation

The script's shell syntax and static contract tests can run on non-macOS hosts.
The actual compiler probe intentionally refuses to run there. No target-Mac
SDK resolution, Kext build/link/symbol check, Kext load, concurrency stress,
or QCA hardware test is claimed by this repository-side increment.

## Target iMac command

From the project root on the target iMac:

```bash
bash scripts/verify-osatomic-sdk.sh
```

Please return the complete contents of:

- `build/diagnostics/osatomic-sdk-probe/RESULT.txt`
- `build/diagnostics/osatomic-sdk-probe/environment.txt`
- `build/diagnostics/osatomic-sdk-probe/osatomic-include-trace.txt`
- `build/diagnostics/osatomic-sdk-probe/c11-include-trace.txt`

Do not run `make kext` for this probe; it is syntax-only and does not modify or
link the driver. The next production-code decision remains blocked on these
results and a separate concurrency/semantics test design.
