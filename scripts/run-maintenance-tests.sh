#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
test_tmp_dir=$(mktemp -d)
trap 'rm -rf "$test_tmp_dir"' EXIT HUP INT TERM
mkdir -p "$test_tmp_dir/IOKit"
cp tests/fixtures/mock_iolib.h "$test_tmp_dir/IOKit/IOLib.h"
# Several maintenance translation units include test_board_flow.cpp, which in
# turn needs the generated firmware payload header. Match the main runner's
# prerequisite and include path so a clean checkout works without prior builds.
python3 scripts/prepare-firmware.py
cat >"$test_tmp_dir/IOKit/IOTypes.h" <<'EOF'
#pragma once
#include <cstdint>
using UInt8=uint8_t;using UInt16=uint16_t;using UInt32=uint32_t;using UInt64=uint64_t;
EOF
python3 tests/generators/extract-production.py "$test_tmp_dir/driver_methods.inc"
for test_case in power control recovery station_maintenance channel_switch review_regressions ap_maintenance linux_parity firmware_memory wmi_notifications runtime_power firmware_stats pll irq_fallback target_init_irq runtime_irq; do
    "${CXX:-c++}" -std=c++17 -pthread -O1 -Wall -Wextra -Werror -Wno-unused-function -fsanitize=address,undefined \
        -I"$test_tmp_dir" -I"$PWD/build" -Isrc/kext "tests/test_$test_case.cpp" -o "$test_tmp_dir/$test_case"
    ASAN_OPTIONS=detect_leaks=0 "$test_tmp_dir/$test_case"
done
for slots in 16 32 64 128; do
    "${CXX:-c++}" -std=c++17 -pthread -O1 -Wall -Wextra -Werror -Wno-unused-function -fsanitize=address,undefined \
        -DATH10K_DATA_TX_SLOTS="$slots" -I"$test_tmp_dir" -I"$PWD/build" -Isrc/kext tests/test_connection.cpp -o "$test_tmp_dir/connection$slots"
    ASAN_OPTIONS=detect_leaks=0 "$test_tmp_dir/connection$slots"
done
mkdir -p "$test_tmp_dir/debug/IOKit"
cat >"$test_tmp_dir/debug/IOKit/IOTypes.h" <<'EOF'
#pragma once
#include <cstdint>
using UInt8=uint8_t;using UInt16=uint16_t;using UInt32=uint32_t;using UInt64=uint64_t;
EOF
cat >"$test_tmp_dir/debug/IOKit/IOLib.h" <<'IOKIT'
#pragma once
extern unsigned ath10kMockIOLogCalls;
inline void IOLog(const char *, ...) { ++ath10kMockIOLogCalls; }
IOKIT
for config in "0 2 0" "1 1 0" "1 1 1" "1 2 1" "1 3 1"; do
    set -- $config
    "${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror -DKERNEL \
        -DATH10K_DEBUG_LOG="$1" -DATH10K_DEBUG_LEVEL="$2" -DATH10K_LIFECYCLE_LOG="$3" \
        -I"$test_tmp_dir/debug" -Isrc/kext tests/test_debug_log.cpp -o "$test_tmp_dir/debug-log"
    "$test_tmp_dir/debug-log"
done
echo 'Debug log switch, lifecycle gate and Error/Warn/Info/Verbose level matrix passed.'
python3 -m unittest discover -s tests -p 'test_kernel_stack.py' -v
ASAN_OPTIONS=detect_leaks=0 python3 tests/test-user-access.py
ASAN_OPTIONS=detect_leaks=0 python3 tests/test_control_port_close.py
echo 'Final-source maintenance, CSA, control/Info, connection 16/32/64/128 and stack/access regressions passed.'
