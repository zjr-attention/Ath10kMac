#!/usr/bin/env bash
# Resolve and syntax-check the atomic APIs using the exact Kext header search order.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
if [[ "$(uname -s)" != "Darwin" ]]; then
    echo "ERROR: this probe must run on the target macOS host (Darwin)." >&2
    exit 2
fi
if ! command -v xcrun >/dev/null 2>&1; then
    echo "ERROR: xcrun not found; install/select Xcode command line tools." >&2
    exit 2
fi

SDK="$(xcrun --sdk macosx --show-sdk-path)"
CLANG="$(xcrun --find clang)"
MKSDK="$ROOT/MacKernelSDK"
KERNEL_HEADERS="$SDK/System/Library/Frameworks/Kernel.framework/Headers"
OUT="$ROOT/build/diagnostics/osatomic-sdk-probe"
mkdir -p "$OUT"

for path in "$SDK" "$CLANG" "$MKSDK/Headers/libkern/OSAtomic.h" \
            "$MKSDK/Headers/machine/atomic.h" "$KERNEL_HEADERS"; do
    if [[ ! -e "$path" ]]; then
        echo "ERROR: required SDK/probe path missing: $path" >&2
        exit 2
    fi
done

COMMON=(
    -fsyntax-only -x c++ -std=c++17 -DKERNEL -fapple-kext -mkernel
    -arch x86_64 -mmacosx-version-min=11.0 -isysroot "$SDK"
    -I"$MKSDK/Headers" -I"$KERNEL_HEADERS"
)

cat > "$OUT/osatomic_probe.cpp" <<'CPP'
#include <libkern/OSAtomic.h>
#include <type_traits>
static_assert(sizeof(SInt32) == 4, "SInt32 must be 32-bit");
static_assert(alignof(SInt32) >= 4, "SInt32 alignment must satisfy OSAtomic");
void ath10k_osatomic_api_probe(volatile SInt32 *counter)
{
    (void)OSIncrementAtomic(counter);
    (void)OSAddAtomic(0, counter);
}
CPP

cat > "$OUT/c11_atomic_probe.cpp" <<'CPP'
#include <machine/atomic.h>
#include <stdatomic.h>
#include <stdint.h>
void ath10k_c11_atomic_api_probe(atomic_uint *counter)
{
    (void)os_atomic_load(counter, relaxed);
}
CPP

{
    echo "Ath10kMac OSAtomic SDK probe"
    echo "Date: $(date -u '+%Y-%m-%dT%H:%M:%SZ')"
    echo "Host: $(sw_vers -productVersion) ($(uname -m))"
    echo "Xcode: $(xcodebuild -version 2>&1 | tr '\n' ' ')"
    echo "SDK: $SDK"
    echo "SDK build: $(/usr/libexec/PlistBuddy -c 'Print :ProductBuildVersion' "$SDK/SDKSettings.plist" 2>/dev/null || echo unknown)"
    echo "Clang: $($CLANG --version | head -n 1)"
    echo "Project headers precede Kernel.framework headers, matching Makefile."
} | tee "$OUT/environment.txt"

# -H records the actual selected headers. Keep complete traces for review.
"$CLANG" "${COMMON[@]}" -H "$OUT/osatomic_probe.cpp" \
    -o /dev/null 2> "$OUT/osatomic-include-trace.txt"
"$CLANG" "${COMMON[@]}" -H "$OUT/c11_atomic_probe.cpp" \
    -o /dev/null 2> "$OUT/c11-include-trace.txt"

for header in 'libkern/OSAtomic.h' 'machine/atomic.h'; do
    if ! grep -F "$MKSDK/Headers/$header" "$OUT"/*-include-trace.txt >/dev/null; then
        echo "ERROR: expected vendored header not observed in include trace: $header" >&2
        exit 1
    fi
done

cat > "$OUT/RESULT.txt" <<EOF_RESULT
PASS: target-host syntax probes compiled with the project's Kext target flags.
PASS: OSIncrementAtomic and OSAddAtomic declarations were accepted.
PASS: os_atomic_load on a real C11 atomic_uint object was accepted.
Header selection traces: $OUT/osatomic-include-trace.txt and c11-include-trace.txt
Environment: $OUT/environment.txt
This is compile-time API evidence only; it does not test runtime atomicity, wrap behavior,
concurrent lost-update behavior, interrupt latency, Kext linking/loading, or hardware.
EOF_RESULT
cat "$OUT/RESULT.txt"
echo "Probe artifacts: $OUT"
