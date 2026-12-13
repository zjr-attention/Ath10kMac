#!/bin/sh
# Issue #11 (RX reorder budget) direct host test.
# Compiles tests/test_reorder_011.cpp against the production headers with the
# host mock IOKit headers and runs it under ASan/UBSan.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
mkdir -p "$tmp/IOKit"
cp tests/mock_iolib.h "$tmp/IOKit/IOLib.h"
cat > "$tmp/IOKit/IOTypes.h" <<'EOF'
#pragma once
#include <cstdint>
using UInt8 = uint8_t;
using UInt16 = uint16_t;
using UInt32 = uint32_t;
using UInt64 = uint64_t;
EOF
"${CXX:-c++}" -std=c++17 "${ATH10K_HOST_TEST_OPT:--O1}" -Wall -Wextra -Werror -Wno-unused-function \
    -fsanitize=address,undefined -I"$tmp" -Isrc/kext tests/test_reorder_011.cpp -o "$tmp/reorder-011"
ASAN_OPTIONS=detect_leaks=0 "$tmp/reorder-011"
echo 'Issue #11 RX reorder budget passed (held cap 128, overflow, timeout/DELBA/generation/key-change drains, held accounting invariants).'
