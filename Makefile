PROJ_ROOT := $(shell pwd)
BUILD_DIR := $(PROJ_ROOT)/build
OUT_DIR   := $(BUILD_DIR)/out
OUT_KEXT  := $(OUT_DIR)/Ath10kMac.kext
OUT_BIN   := $(OUT_KEXT)/Contents/MacOS/Ath10kMac
PAYLOAD_HEADER := $(BUILD_DIR)/Ath10kPayload.hpp
KEXT_TEMPLATE := $(PROJ_ROOT)/templates/Ath10kMac.kext
# configure-open-network.py / configure-regulatory.py 把改动写到本地覆盖层，
# 而不是受版本控制的模板：避免把测试 AP 的 SSID/BSSID 提交进仓库。
# 覆盖层存在时优先打包它，否则用模板。
KEXT_INFO_LOCAL := $(BUILD_DIR)/local/Info.plist
KEXT_INFO := $(if $(wildcard $(KEXT_INFO_LOCAL)),$(KEXT_INFO_LOCAL),$(KEXT_TEMPLATE)/Contents/Info.plist)

# 含空格的路径会让 make 把 -I/-F/rm 的参数拆开（rm -rf 甚至可能删错目录），
# 这里直接报错而不是静默产生错误行为。
make_space := $(subst ,, )
ifneq ($(findstring $(make_space),$(PROJ_ROOT)),)
$(error 仓库路径包含空格：$(PROJ_ROOT)。请移动到不含空格的路径后再构建)
endif
SDK   = $(shell xcrun --show-sdk-path)
PYTHON ?= python3
MKSDK := $(PROJ_ROOT)/MacKernelSDK
ARCH  := -arch x86_64
MINOS := -mmacosx-version-min=11.0
CC    := xcrun clang
CXX   := xcrun clang++
LD    := xcrun clang++

HT_VHT ?= 1
MAX_WIDTH ?= 80
MAX_NSS ?= 2
VHT_RELAX_BASIC ?= 1
# P1-03：软件数据 TX 窗口（2 的幂，16..256）。默认 128；16/32/64 保留为回归
# 配置，256 需在完成延迟/内存/吞吐实测后单独评估。
TX_SLOTS ?= 128
AMPDU_LIMIT ?= 64
AMSDU_LIMIT ?= 3
OPT ?= -O2
DEBUG_LOG ?= 0
DEBUG_LEVEL ?= 2
LIFECYCLE_LOG ?= 0
PAYLOAD_CACHE ?= 1
RUNTIME_IRQ ?= 1
RX_BATCH ?= 1
RX_RESERVE ?= 1
# P1-04：Runtime 每轮服务的时间预算（微秒）。时间片权重固定 1:2:1
# （WMI:RX:TX），因此只调整总预算即可整体缩放；允许范围 500..20000。
RUNTIME_SERVICE_BUDGET_US ?= 3000
# P0-03：默认启用 -fstack-protector-strong；canary 运行时符号由内核导出
# （见 P0-REMEDIATION-STATUS.md）。设为 0 退回历史行为 -fno-stack-protector。
STACK_PROTECTOR ?= 1
ifeq ($(STACK_PROTECTOR),1)
STACK_PROTECTOR_FLAGS := -fstack-protector-strong
STACK_PROTECTOR_SYMBOL_ARGS := --allow-kernel-canary
else
STACK_PROTECTOR_FLAGS := -fno-stack-protector
STACK_PROTECTOR_SYMBOL_ARGS :=
endif
DEPFLAGS = -MMD -MP
KFLAGS = -fstack-usage -Wframe-larger-than=4096 -Werror=frame-larger-than $(OPT) -DATH10K_PAYLOAD_CACHE=$(PAYLOAD_CACHE) -DATH10K_RUNTIME_IRQ=$(RUNTIME_IRQ) -DATH10K_RX_BATCH=$(RX_BATCH) -DATH10K_RX_RESERVE=$(RX_RESERVE) -DATH10K_MAX_WIDTH=$(MAX_WIDTH) -DATH10K_MAX_NSS=$(MAX_NSS) -DATH10K_VHT_RELAX_BASIC_STREAMS=$(VHT_RELAX_BASIC) -DATH10K_AMPDU_LIMIT=$(AMPDU_LIMIT) -DATH10K_AMSDU_LIMIT=$(AMSDU_LIMIT) -DATH10K_HT_VHT=$(HT_VHT) -DATH10K_DATA_TX_SLOTS=$(TX_SLOTS) -DATH10K_RUNTIME_SERVICE_BUDGET_US=$(RUNTIME_SERVICE_BUDGET_US) -DATH10K_DEBUG_LOG=$(DEBUG_LOG) -DATH10K_DEBUG_LEVEL=$(DEBUG_LEVEL) -DATH10K_LIFECYCLE_LOG=$(LIFECYCLE_LOG) -fno-stack-check $(STACK_PROTECTOR_FLAGS) -mkernel $(ARCH) $(MINOS) \
          -isysroot "$(SDK)" \
          -I"$(MKSDK)/Headers" \
          -I"$(SDK)/System/Library/Frameworks/Kernel.framework/Headers"

CXXFLAGS = $(KFLAGS) -fapple-kext -fno-exceptions -fno-rtti -std=c++17 \
            -DKERNEL -Wno-deprecated-declarations -Wno-nullability-completeness \
            -I"$(BUILD_DIR)" -I"$(PROJ_ROOT)/src/kext"

LDFLAGS = $(ARCH) -static -nostdlib -Xlinker -kext \
           "$(MKSDK)/Library/x86_64/libkmod.a" \
           "$(MKSDK)/Library/universal/libkmodc++.a" \
           -F"$(SDK)/System/Library/Frameworks"

OBJS := $(BUILD_DIR)/Ath10kUserClient.o $(BUILD_DIR)/Ath10kNetwork.o $(BUILD_DIR)/Ath10kRuntime.o $(BUILD_DIR)/Ath10kPower.o $(BUILD_DIR)/Ath10kPCIDevice.o $(BUILD_DIR)/kmod_info.o
DEPS := $(OBJS:.o=.d)

.PHONY: all kext kext-variant clean check-sdk prepare-firmware
all: kext
kext:
	+@./scripts/build-kext.sh
kext-variant: check-sdk check-regulatory $(OUT_BIN)
	$(PYTHON) scripts/check-kext-symbols.py $(STACK_PROTECTOR_SYMBOL_ARGS) "$(OUT_BIN)"
	@echo "Built and symbol-checked: $(OUT_KEXT)"

# Always validate source containers, even when a generated header exists.
# The header dependency serializes preparation before compiling with make -j.
prepare-firmware:
	$(PYTHON) scripts/prepare-firmware.py

# 监管域数据由钉死 SHA256 的 db.txt/regd.h/regd_common.h 生成；这里比对
# 提交的头文件是否逐字节一致，防止数据被替换或头文件被手改。
.PHONY: check-regulatory
check-regulatory:
	@$(PYTHON) scripts/generate-regulatory.py --check

$(PAYLOAD_HEADER): prepare-firmware
	@test -f "$@"

check-sdk:
	@test -f "$(MKSDK)/Library/x86_64/libkmod.a" || \
	  (echo "ERROR: MacKernelSDK missing. Restore the vendored MacKernelSDK directory."; exit 1)

$(BUILD_DIR):
	@mkdir -p "$@"

$(BUILD_DIR)/Ath10kPCIDevice.o: src/kext/Ath10kPCIDevice.cpp src/wireless/Ath10kStationEngine.hpp src/shared/Ath10kSecurity.hpp src/runtime/Ath10kRXReserveRuntime.hpp src/network/Ath10kAdapter.hpp src/kext/Ath10kPCIDevice.hpp src/kext/Ath10kHw.hpp src/kext/Ath10kRegisterIO.hpp src/kext/Ath10kTarget.hpp src/kext/Ath10kCE.hpp src/kext/Ath10kCERing.hpp src/kext/Ath10kDMA.hpp src/kext/Ath10kBMI.hpp src/kext/Ath10kPLL.hpp src/kext/Ath10kBoot.hpp src/kext/Ath10kHTC.hpp src/kext/Ath10kWMI.hpp src/kext/Ath10kRxSetup.hpp src/kext/Ath10kScanPlan.hpp src/kext/Ath10kRegulatory.hpp src/kext/Ath10kRegulatoryData.hpp src/kext/Ath10kBSS.hpp src/kext/Ath10kConnection.hpp src/kext/Ath10kRX.hpp src/kext/Ath10kPerformance.hpp src/kext/Ath10kRXRate.hpp src/kext/Ath10kPayloadProfile.hpp src/kext/Ath10kInPlace.hpp src/kext/Ath10kPower.hpp src/kext/Ath10kPMTrace.hpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

$(BUILD_DIR)/Ath10kNetwork.o: src/network/ethernet/Ath10kNetwork.cpp src/network/Ath10kAdapter.hpp $(wildcard src/kext/*.hpp src/shared/*.hpp src/runtime/*.hpp) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

$(BUILD_DIR)/Ath10kRuntime.o: src/runtime/Ath10kRuntime.cpp $(wildcard src/kext/*.hpp src/shared/*.hpp src/runtime/*.hpp) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

$(BUILD_DIR)/Ath10kPower.o: src/runtime/Ath10kPower.cpp $(wildcard src/kext/*.hpp src/shared/*.hpp src/runtime/*.hpp) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

$(BUILD_DIR)/Ath10kUserClient.o: src/control/Ath10kUserClient.cpp src/wireless/Ath10kStationEngine.hpp $(wildcard src/kext/*.hpp src/shared/*.hpp src/runtime/*.hpp src/wireless/*.hpp) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

$(BUILD_DIR)/kmod_info.o: src/kext/kmod_info.c | $(BUILD_DIR)
	$(CC) $(KFLAGS) $(DEPFLAGS) -c $< -o $@

# Rebuild all objects when experiment flags change, even without make clean.
.PHONY: FORCE
FORCE:
$(BUILD_DIR)/experiment-config: FORCE | $(BUILD_DIR)
	@printf '%s\n' 'OPT=$(OPT) DEBUG_LOG=$(DEBUG_LOG) DEBUG_LEVEL=$(DEBUG_LEVEL) LIFECYCLE_LOG=$(LIFECYCLE_LOG) PAYLOAD_CACHE=$(PAYLOAD_CACHE) RUNTIME_IRQ=$(RUNTIME_IRQ) RX_BATCH=$(RX_BATCH) RX_RESERVE=$(RX_RESERVE) HT_VHT=$(HT_VHT) MAX_WIDTH=$(MAX_WIDTH) MAX_NSS=$(MAX_NSS) VHT_RELAX_BASIC=$(VHT_RELAX_BASIC) TX_SLOTS=$(TX_SLOTS) RUNTIME_SERVICE_BUDGET_US=$(RUNTIME_SERVICE_BUDGET_US) AMPDU_LIMIT=$(AMPDU_LIMIT) AMSDU_LIMIT=$(AMSDU_LIMIT) STACK_PROTECTOR=$(STACK_PROTECTOR)' > "$@.tmp"
	@cmp -s "$@.tmp" "$@" || cp "$@.tmp" "$@"
	@rm -f "$@.tmp"

$(OBJS): Makefile $(BUILD_DIR)/experiment-config
$(OBJS): src/kext/Ath10kMulticast.hpp src/kext/Ath10kConnection.hpp src/network/Ath10kAdapter.hpp src/shared/Ath10kControl.hpp
$(OBJS): src/kext/Ath10kRuntimePower.hpp src/kext/Ath10kFirmwareStats.hpp
# R37/R46: payload 头在 build/ 中构建期生成，必须先准备好再编译。
$(OBJS): $(PAYLOAD_HEADER)

# Compiler-generated transitive dependencies cover every included header, including
# headers added later and the generated firmware payload header. -MP keeps a
# removed header from making make fail before the source can be corrected.
-include $(DEPS)

$(OUT_BIN): Makefile $(OBJS) $(KEXT_INFO)
	@mkdir -p "$(OUT_KEXT)/Contents/MacOS"
	@cp "$(KEXT_INFO)" "$(OUT_KEXT)/Contents/Info.plist"
	@echo "Info.plist source: $(KEXT_INFO)"
	$(LD) $(LDFLAGS) -o "$@" $(OBJS)

clean:
	rm -rf "$(BUILD_DIR)"

.PHONY: app
app:
	./scripts/build-connectivity.sh
