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

    # 生命周期里程碑（启动、固件、运行时、连接、电源、停止）在 release 也保留；
    # 其余高频诊断日志仍由 DEBUG_LEVEL 过滤（release=1 只留 Error/Warn）。
    lifecycle_log=1
    printf 'Building %s kext (DEBUG_LOG=%s DEBUG_LEVEL=%s LIFECYCLE_LOG=%s)\n' \
        "$variant" "$debug_log" "$debug_level" "$lifecycle_log"
    make --no-print-directory kext-variant \
        DEBUG_LOG="$debug_log" DEBUG_LEVEL="$debug_level" LIFECYCLE_LOG="$lifecycle_log"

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
