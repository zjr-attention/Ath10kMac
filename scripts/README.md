# scripts/

[中文](#中文) | [English](#english)

## 中文

仓库全部入口与工具脚本。`tests/` 只存放单元测试与夹具；本目录是唯一的操作入口。

### 构建链（由 Makefile 驱动，通常无需直接调用）

| 脚本 | 作用 | 调用方 |
| --- | --- | --- |
| `prepare-firmware.py` | 构建期枚举 `board-2.bin` 的精确 API2 条目，生成 `build/Ath10kPayload.hpp` | `make kext`（prepare-firmware 目标） |
| `check-kext-symbols.py` | 检查 kext 二进制符号，未通过则构建失败 | `make kext` |
| `build-kext.sh` | 按 `release`/`debug` 模式构建 kext；无参数时同时构建两种版本，产物写入 `build/release` 与 `build/debug` | `make`、`make kext`、直接调用 |
| `build-connectivity.sh` | 构建 Ath10k Connectivity.app：版本号与 kext `Info.plist` 同步、写入 fork 独立 bundle identifier 与 app `Info.plist`、生成图标 | `make app` |
| `generate-app-icon.swift` | 生成 app 图标 iconset，交由 `iconutil` 合成 `.icns` | `build-connectivity.sh` |

### 测试入口（由 CI 与本地共用）

| 脚本 | 作用 | 调用方 |
| --- | --- | --- |
| `run-tests.sh` | 全量宿主回归套件：Python 契约/单元测试 discovery + 全部 C++ 测试（ASan/UBSan） | CI host-regression、本地验证 |
| `run-maintenance-tests.sh` | 维护子集：维护类 C++ 测试、connection 16/32/64 槽位、debug 日志开关矩阵、栈深、UserClient 访问 | CI host-regression、本地验证 |

单元测试文件与夹具位于 `tests/`（夹具在 `tests/fixtures/`，中间数据生成器在 `tests/generators/`）。

### 真机诊断（只读，不加载/卸载/配置硬件）

| 脚本 | 作用 |
| --- | --- |
| `test-runtime.sh` | 一站式运行时取证：kext 版本/UUID、IORegistry、内核日志、接口/DHCP 详情；`sudo sh scripts/test-runtime.sh > ~/Desktop/ath10k-runtime.txt`。报告写入桌面，不上传；附加前请脱敏 |
| `test-info.sh` | 只读启动诊断（kext 元数据、加载状态、IORegistry、日志），由 `test-runtime.sh` 多次采样调用 |
| `summarize-runtime.py` | 对比多份 `test-runtime.sh` 快照：计数器增量、RX/TX 速率估算、CE/HTT 均耗时、worker 开销。用法 `python3 scripts/summarize-runtime.py snap1.txt snap2.txt [--interval 10]`。输出为驱动字节计数/名义间隔，非实测 PHY 速率 |
| `pm-trace.py` | 解码 kext `PMTraceEvent` 环形缓冲（电源事件序列），用于睡眠/唤醒问题的取证；有独立解码器测试 `tests/test_pm_trace_decoder.py` |
| `capture-intx.py` | 从 IORegistry 采集 INTx/IRQ 诊断属性为 JSONL；要求每个快照恰好一个 `Ath10kPCIDevice` 实例；由 `tests/test_intx_capture.py` 校验 |
| `analyze-intx.py` | 分析 `capture-intx.py` 的 JSONL 快照（计数增量、驱动代次、前后对比）；只做快照推断，不推断物理 IRQ 线状态；由 `tests/test_intx_analysis.py` 校验 |
| `capture-security.py` | 采集 WPA2 命令/CE3/SEC_IND 元数据为 JSONL，白名单刻意排除密钥材料与 EAPOL/MIC/PN；由 `tests/test_security_trace.py` 校验 |
| `analyze-security.py` | 离线分析上述安全快照，区分采集会话与主机单调时钟重置；由 `tests/test_analyze_security.py` 校验 |

### 构建前配置（修改源码/模板，从不改动已加载的 kext）

| 脚本 | 作用 |
| --- | --- |
| `configure-regulatory.py` | 配置国家码、安装环境与既有 10 dBm 功率上限；DFS 默认关闭，可显式使用 `--station-dfs` 开启；旧本地覆盖层会升级到当前 fork 标识和版本；由 `tests/test_regulatory_config.py` 校验 |
| `configure-open-network.py` | 构建前显式配置开放网络测试 AP；旧本地覆盖层会升级到当前 fork 标识和版本；由 `tests/test_connection_config.py` 校验 |
| `verify-osatomic-sdk.sh` | 在目标 macOS 主机按 Kext 头文件搜索顺序解析并语法校验原子 API（仅语法，不构建）；由 `tests/test_osatomic_sdk_probe.py` 校验 |

### 数据生成（手动触发，产物已提交）

| 脚本 | 作用 |
| --- | --- |
| `generate-regulatory.py` | 重新生成 `src/kext/Ath10kRegulatoryData.hpp`（文件头注明来源）；仅在监管数据库更新时手动运行 |
| `run-connectivity.sh` | 直接启动已构建的 app（`open build/Ath10k Connectivity.app`）；可执行权限由 `tests/test_app_launcher_permissions.py` 保证 |

## English

All entry points and tool scripts live here; unit tests and fixtures stay in `tests/` (fixtures under `tests/fixtures/`, intermediate-data generators under `tests/generators/`).

### Build chain (Makefile-driven; normally not invoked directly)

- `prepare-firmware.py` — enumerates exact API2 board entries from `board-2.bin` at build time and generates `build/Ath10kPayload.hpp` (`make kext`).
- `check-kext-symbols.py` — kext symbol checks; the build fails when they do not pass (`make kext`).
- `build-kext.sh` — builds the kext in `release` or `debug` mode; with no argument it builds both and writes artifacts under `build/release` and `build/debug` (`make`, `make kext`, or direct invocation).
- `build-connectivity.sh` — builds Ath10k Connectivity.app with the version synced from the kext `Info.plist`, the fork's independent bundle identifier and a generated icon (`make app`).
- `generate-app-icon.swift` — produces the app iconset consumed by `iconutil` (called by `build-connectivity.sh`).

### Test entry points (CI and local)

- `run-tests.sh` — full host regression suite: Python contract/unit discovery plus every C++ test under ASan/UBSan.
- `run-maintenance-tests.sh` — maintenance subset: maintenance C++ tests, connection 16/32/64 slot variants, the debug-log switch/level matrix, kernel-stack frames and UserClient access checks.

### On-machine diagnostics (read-only; never loads, unloads or configures hardware)

- `test-runtime.sh` — one-stop runtime forensics: kext version/UUID, IORegistry, kernel logs, interface/DHCP details. Run `sudo sh scripts/test-runtime.sh > ~/Desktop/ath10k-runtime.txt`; the report stays on your desktop, redact private data before sharing.
- `test-info.sh` — read-only boot diagnostics, sampled multiple times by `test-runtime.sh`.
- `summarize-runtime.py` — compares test-runtime snapshots: counter deltas, RX/TX rate estimates, CE/HTT mean latencies, worker overhead. Driver byte counters over a nominal interval — not a measured PHY rate.
- `pm-trace.py` — decodes the kext `PMTraceEvent` ring buffer for sleep/wake forensics; covered by `tests/test_pm_trace_decoder.py`.
- `capture-intx.py` — captures INTx/IRQ diagnostic properties from IORegistry as JSONL; requires exactly one `Ath10kPCIDevice` instance per snapshot; covered by `tests/test_intx_capture.py`.
- `analyze-intx.py` — analyses `capture-intx.py` JSONL snapshots (counter deltas, driver generation, before/after); snapshot inference only, never physical IRQ line state; covered by `tests/test_intx_analysis.py`.
- `capture-security.py` — captures WPA2 command/CE3/SEC_IND metadata as JSONL; the allowlist deliberately excludes key material, EAPOL frames, MIC, PN and replay counters; covered by `tests/test_security_trace.py`.
- `analyze-security.py` — offline analysis of those security snapshots, keeping capture sessions and host monotonic-clock resets separate; covered by `tests/test_analyze_security.py`.

### Pre-build configuration (edits sources/templates, never a loaded kext)

- `configure-regulatory.py` — sets country code, installation environment and the existing 10 dBm ceiling; station DFS is disabled by default and can be explicitly enabled with `--station-dfs`; legacy local overlays are upgraded to the current fork identity/version; verified by `tests/test_regulatory_config.py`.
- `configure-open-network.py` — configures an explicit OPEN test AP before building; legacy local overlays are upgraded to the current fork identity/version; verified by `tests/test_connection_config.py`.
- `verify-osatomic-sdk.sh` — resolves and syntax-checks the atomic APIs on a target macOS host using the exact Kext header search order (syntax only, no build); covered by `tests/test_osatomic_sdk_probe.py`.

### Data generation (manual; outputs are committed)

- `generate-regulatory.py` — regenerates `src/kext/Ath10kRegulatoryData.hpp`; run by hand only when the regulatory database changes.
- `run-connectivity.sh` — launches the built app directly (`open build/Ath10k Connectivity.app`).
