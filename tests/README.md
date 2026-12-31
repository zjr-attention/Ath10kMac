# tests/

[中文](#中文) | [English](#english)

## 中文

单元测试与其专用资产。**入口脚本在 `scripts/`**：`scripts/run-tests.sh`（全量回归，CI 门禁）与 `scripts/run-maintenance-tests.sh`（维护子集 + debug 日志矩阵）。本目录只存放测试本体。

### 目录结构

```
tests/
├── test_*.cpp / test_*.py / test_app_ssid.mm   # 单元测试（本文件所列）
├── test-user-access.py                          # 自足式 UserClient 编译测试（两个入口脚本直接调用）
├── fixtures/                                    # 编译桩、宿主 mock 与固定向量
└── generators/                                  # 中间数据生成脚本
```

### C++ 测试（62 个，host 侧编译运行，ASan/UBSan）

多数测试通过 `#include "test_xxx.cpp"` 复用夹具（如 `test_wmi_bss.cpp` 包含 `test_wmi_scan.cpp`），这是共享生产代码片段的刻意设计；include 链的根由入口脚本编译。按领域分组：

- **启动/生命周期**：boot_flow、board_flow（夹具根）、otp_flow、firmware_flow、qca9377_flow、bmi_framing、bmi_identity、bmi_rom、bmi_transport、htc_ready、htc_service、htc_flow、wmi_bootstrap、wmi_init、wmi_runtime、wake、power、pm_registration、runtime_power、recovery、control
- **WMI 协议**：wmi_echo、wmi_vdev、wmi_channels、wmi_scan、wmi_bss、wmi_radio、wmi_channel_info、wmi_notifications、wmi_reg_caps
- **RX/安全**：rx_setup、rx_refill、rx_pipeline、network_rx、rx_security_diagnostics、rx_reserve、rx_rate、security（独立密码学向量）、security_disconnect
- **连接/TX**：connection（16/32/64 槽位三档）、tx_watchdog、channel_switch、station_maintenance、ap_maintenance
- **监管/硬件能力**：regulatory、dma_radio、dma_policy、capability_limits（宽度/NSS/HT-VHT 矩阵）、pll、pll_memory、irq_fallback、target_init_irq、runtime_irq、firmware_memory、firmware_stats、linux_parity
- **诊断与审查**：debug_log（开关×级别矩阵）、review_regressions（R01–R07 审查回归）、kernel_stack（栈深预算）、hostile_input（WMI/HTT/beacon/raw-RX 解析器的截断、超长 TLV、整数回绕与定长数组边界语料）
- **App 侧**：app_wire（控制通道协议）、traffic_rate（速率采样）、app_ssid.mm（Foundation/Keychain 新旧服务迁移模拟与 `Ath10kPassword.h` 口令缓冲区清零）

### Python 测试（`run-tests.sh` 经 `unittest discover` 全量执行，下列为分类索引）

- **App 契约**：app_contract（去空格锚点断言 Main.mm 结构）、app_localization（双语 `.strings` 占位符一致性）、app_launcher_permissions（启动器可执行位）
- **构建/工具契约**：version_sync（kext/app 版本与 fork bundle identifier 一致）、makefile_dependencies、logging_contract（日志不含 SSID/BSSID/MAC/IP/密钥）、scan_coverage_contract（扫描信道覆盖与驱动监管配置来源）、kext_symbols（符号检查器逻辑）、local_config_overlay（本地配置覆盖层）、release_packaging（发布校验与 Action SHA 固定）、regulatory_data_sync（监管生成头一致）
- **驱动源码顺序/生命周期**：boot_sequence（延迟探测/PM 注册时序 + 版本号识别）、control_port_close（生产 closeControl 的 WorkLoop 清理先于端口释放）、pm_diagnostics（PM 观察者无硬件迁移）、wake_recovery（唤醒后新扫描优先）、rx_scratch_init_contract（RX service scratch 按批次复位字段、禁止整体清零）、perf_counters_contract（R09-D 侦测计数与诊断属性只随 debug 构建编译，release 仅保留 App 可见属性）
- **固件/监管/连接**：payload（固件枚举生成器）、regulatory_config、connection_config（开放网络配置）
- **解码器**：pm_trace_decoder（`scripts/pm-trace.py` 逻辑）

### fixtures/（测试夹具）

| 文件 | 作用 |
| --- | --- |
| `mock_iolib.h` | 宿主编译桩：拷贝为沙盒 `IOKit/IOLib.h`，让生产代码在用户态编译（仅声明 `OSSynchronizeIO`） |
| `wmi_worker_mocks.hpp` | IOWorkLoop/IOTimerEventSource/时钟宿主 mock；只建模生命周期时序，可注入分配/调度失败 |
| `security_vectors.inc` | WPA2 四次握手向量（M1–M4、bad_rsn、组密钥重装请求、重放重试），由 generators/security-vectors.py 生成 |
| `rekey_vectors.inc` | GTK 重握手固定向量（新 GTK/PTK、带 MIC 的组密钥帧及变体） |

### generators/（中间数据生成脚本，非测试）

| 文件 | 作用 |
| --- | --- |
| `extract-production.py` | 测试运行时从生产源码抽取方法片段，生成 `driver_methods.inc` 等中间文件 |
| `security-vectors.py` | 独立推导 WPA2 密钥材料并生成 `fixtures/security_vectors.inc`；仅新增握手场景时手动重跑 |

## English

Unit tests and their dedicated assets. **Entry points live in `scripts/`**: `scripts/run-tests.sh` (full regression, CI gate) and `scripts/run-maintenance-tests.sh` (maintenance subset + debug-log matrix). This directory holds only the tests themselves.

### Layout

- `test_*.cpp` / `test_*.py` / `test_app_ssid.mm` — the unit tests listed below; `test-user-access.py` is a self-contained UserClient compile test invoked directly by both entry scripts; `test_control_port_close.py` is a WorkLoop close-order regression discovered by unittest and invoked by the maintenance runner.
- `fixtures/` — compile stubs, host mocks and fixed vectors (`mock_iolib.h`, `wmi_worker_mocks.hpp`, `security_vectors.inc`, `rekey_vectors.inc`).
- `generators/` — intermediate-data scripts (`extract-production.py`, `security-vectors.py`), not tests.

### C++ tests (62, compiled and run on the host under ASan/UBSan)

Many tests `#include "test_xxx.cpp"` to reuse production snippets (e.g. `test_wmi_bss.cpp` includes `test_wmi_scan.cpp`); the include-chain roots are what the entry scripts compile. Domains: boot/lifecycle (board_flow, boot_flow, otp_flow, firmware_flow, qca9377_flow, bmi_*, htc_*, wmi_bootstrap/init/runtime, wake, power, pm_registration, runtime_power, recovery, control), WMI protocol (echo/vdev/channels/scan/bss/radio/channel_info/notifications/reg_caps), RX/security (rx_setup/refill/pipeline, network_rx, rx_security_diagnostics, rx_reserve, rx_rate, security, security_disconnect), connection/TX (connection 16/32/64, tx_watchdog, channel_switch, station/ap_maintenance), regulatory/hardware (regulatory, dma_*, capability_limits, pll*, irq_fallback, target_init_irq, runtime_irq, firmware_memory, firmware_stats, linux_parity), diagnostics (debug_log, review_regressions, kernel_stack, hostile_input covering truncated/oversized WMI and HTT TLVs, integer wrap and fixed-array bounds in the beacon and raw-RX decoders), and app-side (app_wire, traffic_rate, app_ssid.mm including Keychain identity migration and `Ath10kPassword.h` wiping).

### Python tests (discovered by `run-tests.sh`, grouped by domain)

App contracts (app_contract, app_localization, app_launcher_permissions), build/tool contracts (version_sync including fork bundle identifiers, makefile_dependencies, logging_contract, scan_coverage_contract, kext_symbols, local_config_overlay, release_packaging including pinned Action SHAs, regulatory_data_sync), driver source-order/lifecycle checks (boot_sequence, control_port_close, pm_diagnostics, wake_recovery, rx_scratch_init_contract, perf_counters_contract), firmware/regulatory/connection config (payload, regulatory_config, connection_config), and the pm-trace decoder; `test_control_port_close` compiles the production UserClient close path with a WorkLoop mock.
