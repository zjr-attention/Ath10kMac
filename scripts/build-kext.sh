#!/bin/sh
set -eu
cd "$(dirname "$0")/.."

usage() {
    echo "usage: $0 [release|debug]" >&2
    exit 2
}

[ "$#" -le 1 ] || usage
mode=${1:-all}
case "$mode" in
    all | release | debug) ;;
    *) usage ;;
esac

build_variant() {
    variant=$1
    case "$variant" in
        release)
            debug_log=1
            debug_level=1
            ;;
        debug)
            debug_log=1
            debug_level=3
            ;;
    esac

    printf 'Building %s kext (DEBUG_LOG=%s DEBUG_LEVEL=%s LIFECYCLE_LOG=1)\n' \
        "$variant" "$debug_log" "$debug_level"
    make --no-print-directory kext-variant \
        DEBUG_LOG="$debug_log" DEBUG_LEVEL="$debug_level" LIFECYCLE_LOG=1

    destination="$PWD/build/$variant/Ath10kMac.kext"
    mkdir -p "$PWD/build/$variant"
    rm -rf "$destination"
    ditto "$PWD/build/out/Ath10kMac.kext" "$destination"
    printf '%s kext: %s\n' "$variant" "$destination"
}

if [ "$mode" = all ]; then
    # Build debug first so build/out remains the release artifact.
    build_variant debug
    build_variant release
else
    build_variant "$mode"
fi
