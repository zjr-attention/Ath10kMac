# Ath10k QCA9377 完整问题清单与实施计划

**审计对象：** Ath10kMac / Qualcomm Atheros QCA9377  
**整理日期：** 2026-12-29  
**状态（本次 P0 修复尝试）：** P0-01 已落实“禁止 MMIO hook/清理路径锁内唤醒轮询 + 硬禁用 Target Idle Sleep”的安全回退；P0-02 已实施 RX reserve pool、显式 fail-closed 故障分级表、包级畸形帧丢弃路径验证和受控重建预算（2026-12-31）；P0-03 已默认启用 Stack Protector 并在本机完成加载验证，最低内核 11.0 仍只有 xnu 源码级证据；P1-01 CE1 独立 RX Buffer 池与批量重投递已实施（2026-12-31），64 vs 128 的实测比较仍待硬件；P1-02 TX 热路径 MMIO 收敛已实施（2026-12-31）：每包只读两个索引，完整 snapshot 降为有界周期，doorbell readback 暂保留；P1-03 软件 TX 窗口已由 64 扩至 128 并作为默认值（2026-12-31），256 作为可配置评估项保留，窗口收益仍待硬件测量；P1-04 Runtime 调度公平性已实施（2026-12-31）：每轮时间预算 3 ms + 加权时间片（WMI 25%/RX 75%/TX 100%）+ 按类条目配额，unmask 后重查 CE cause 消除 Lost Wakeup，耗时/处理量/让出/饥饿统计仅在诊断构建发布；P1-05 RX reorder 内存已实施（2026-12-31）：固定尺寸 RXBatch 整块复制改为紧凑变长条目（按实际 payload 计费），保留全局 1 MiB 上限并新增每 BA 会话 256 KiB 公平配额，交付统一走 RXFrames 视图，序号/重复/超时/DELBA 语义不变，硬件峰值与耗时待实测；P1-06 RX DMA 地址反查已实施（2026-12-31）：确认算术映射不可行（Buffer 完成后迁移到独立映射），改为 4096 槽反向索引 + 32 次探测上限 + `addresses[id]` 精确确认（越界时回退线性扫描避免误拒），重复地址改位图，索引维护点两处并由静态契约守护，硬件耗时待实测；P1-07 RX copy/sync 成本已测量并优化（2026-12-31）：分阶段 copy/sync 计数（诊断构建）替代“三次复制”的说法，核实普通帧 2 次复制、链式 3 次、乱序再 +1，链式拼装按实际长度裁剪并消除首段重复 sync，硬件耗时占比待实测。**因此 P0 尚未全部完成，不得作为正式发布完成状态。**  
**用途：** 本文是本轮性能、稳定性和安全审计的中文主清单；英文技术计划见 [`ATH10K-QCA9377-PERFORMANCE-PLAN.md`](ATH10K-QCA9377-PERFORMANCE-PLAN.md)。

> 本文中的源码行号来自本轮审计时的版本，后续代码变更可能使行号漂移；实施前必须重新定位符号并复核调用链。这里区分“源码已确认”“风险推断”和“尚待测量”，不得把推断写成已证实事实。

## 1. 总览与状态

| ID | 优先级 | 问题域 | 已确认的核心问题 | 计划状态 |
|---|---|---|---|---|
| P0-01 | P0 | 电源唤醒锁 | 锁内唤醒轮询最长 30 ms | 已实施安全回退：MMIO hook 不再唤醒/延时；Target Idle Sleep 硬禁用；异常 asleep 返回 Deferred。异步省电唤醒未实现 |
| P0-02 | P0 | Runtime 故障恢复 | 部分运行时 HTT/RX refill 错误向上传播并结束整个 Runtime | 已实施（2026-12-31）：RX reserve pool、`RuntimeFaultEntry` 故障分级表（未登记项 fail-closed）、畸形帧包级丢弃验证、受控重建预算（3 次 / 20 s 冷却 / 60 s 稳定窗口） |
| P0-03 | P0 | 栈保护 | Makefile 全局使用 `-fno-stack-protector` | 已完成并默认启用（2026-12-31）：`STACK_PROTECTOR ?= 1`，栈保护 KEXT 经 OpenCore 加载成功、符号正常解析、无 canary 故障；最低内核 11.0 目前仅有 xnu 源码级证据 |
| P1-01 | P1 | CE1 RX 缓冲 | 512 项目标环与单个可复用运行时接收 Buffer 不匹配 | 已实施（2026-12-31）：64 Buffer 独立池 + 批量重投递 + 生命周期/统计；CE2 审计结论为维持单 Buffer；128 对比待硬件实测 |
| P1-02 | P1 | CE2 WMI 缓冲 | CE2 也有单个可复用 WMI Buffer，需独立评估 | 已评估（2026-12-31）：WMI 事件低速率且同批解析后立即重投递，维持单 Buffer（见 P1-01 任务） |
| P1-03 | P1 | TX MMIO | `submitDataPacket()` 热路径读取完整 CE snapshot 并执行 doorbell readback | 已实施（2026-12-31）：每包只读 CE4 producer/consumer 两个索引，完整 snapshot 降为 64 包有界周期，doorbell readback 暂保留；诊断计数已加 |
| P1-04 | P1 | TX Window | 软件 TX slot 数量被限制为 16/32/64，目标评估 128/256 | 已实施 128 并设为默认（16/32/64 保留为回归配置），256 可配置但仅作评估；窗口收益待硬件实测 |
| P1-05 | P1 | Runtime 公平性 | IRQ/Timer 共用 WorkLoop，RX 使用固定 packet budget 64 | 已实施（2026-12-31）：时间预算（默认 3 ms）+ 加权时间片（WMI 25%/RX 75%/TX 100%）+ 每类条目配额；unmask 后重查 cause 消除 Lost Wakeup；耗时/处理量/让出/饥饿统计已加，混合负载 p99 待硬件实测 |
| P1-06 | P1 | RX Reorder 内存 | reorder 保存固定尺寸 RXBatch 并复制整块结构，受全局 held 数限制 | 已实施（2026-12-31，见 §3 P1-05）：紧凑变长条目按实际 payload 计费、全局 1 MiB 上限保留、新增每 BA 会话 256 KiB 公平配额、交付统一走 RXFrames 视图；序号/重复/超时/DELBA 语义不变，硬件内存峰值与复制耗时待实测 |
| P1-07 | P1 | RX DMA 地址查找 | 每个返回 DMA 地址可能在线性数组中查找最多 1023 项 | 已实施（2026-12-31，见 §3 P1-06）：算术映射不可行（Buffer 完成后迁移到独立映射），改为 4096 槽反向索引 + 32 次探测上限 + `addresses[id]` 精确确认 + 越界回退；重复地址改为位图，8 KiB 常量内存，硬件耗时待实测 |
| P1-08 | P1 | RX copy/sync 成本 | 需要实测逐帧 copy、DMA sync 和分配成本，不能沿用未经证实的“三次复制”说法 | 已测量 + 两处优化（2026-12-31，见 §3 P1-07）：分阶段 copy/sync 计数已加；核实普通帧 2 次复制、链式 3 次、乱序 +1；链式拼装按实际长度裁剪（1500 字节 2 段 4096→2048）并去掉首段重复 sync；硬件耗时占比待实测 |
| P2-01 | P2 | HT/VHT 能力协商 | 本机能力较保守，需按芯片/固件能力及 peer 交集正确协商 | 待实施 |

## 2. P0：稳定性与安全

### P0-01 电源唤醒不得在关中断锁内长时间忙等

**源码位置：**
- `src/runtime/Ath10kRuntime.cpp`：`runtimeMMIOBegin()`，审计定位约 65–83 行。
- `src/kext/Ath10kRuntimePower.hpp`：`kRuntimeWakeTimeoutUs = 30000`、`kInterruptWakeTimeoutUs = 200`，以及 `wake()` 轮询逻辑。

**确认事实：** 普通 MMIO 路径先通过 `IOSimpleLockLockDisableInterrupt()` 获取 wake lock，再调用 `RuntimePowerState::wake()`；唤醒需要时会轮询 RTC 状态并延迟。普通唤醒超时上限为 30 ms；中断上下文预算为 200 μs。只有芯片确实需要从睡眠唤醒时才发生，不是每次 MMIO 固定等待 30 ms。

**风险判断：** 关本地中断期间长时间轮询会增加中断延迟、锁竞争和 watchdog 压力；panic 是需要实机验证的潜在后果，不是仅凭源码即可断定的必然结果。

**当前实施状态（2026-12-29）：** 已加入保守缓解：`ATH10K_RUNTIME_TARGET_IDLE_SLEEP` 默认值为 `0`，`idleRuntimePower()` 默认不会主动睡眠目标芯片，避免正常流量路径进入锁内 30 ms 唤醒轮询。Makefile 可显式传入 `RUNTIME_TARGET_IDLE_SLEEP=1`，但在锁外唤醒状态机和硬件验证完成前不得启用。对应 `tests/test_runtime_power.cpp` 已调整为验证默认保持 awake。

**尚未完成的根本修复：** 当前 `runtimeMMIOBegin()` 的同步 wake hook 仍保留；若其它路径/固件状态使 `_runtimePower.awake` 与硬件状态不一致，仍需进一步证明不会在关中断锁内长时间轮询。此项不能标记为完整修复。

**实施任务：**
- [ ] 将 SOC_WAKE/RTC 轮询移到可睡眠/可延迟的 WorkLoop 上下文，不能在 interrupt-disabled lock 内轮询。
- [ ] 建立 `AWAKE / WAKING / ASLEEP / FAILED` 状态和唯一 wake owner。
- [ ] WAKING 期间并发 MMIO 请求返回 Deferred，唤醒完成后安全重试。
- [ ] 明确 MMIO lease 与 sleep 的互斥关系，避免唤醒与重新睡眠竞态。
- [ ] ISR/filter 保持有界、非阻塞；处理 teardown 时 deferred work 的取消与排空。
- [ ] 保留“芯片确认 awake 后才能访问非唤醒寄存器”的不变量。

**验收：** wake lock 保护区内没有 RTC polling/`IODelay()`；无睡眠/唤醒竞态、丢失请求或未唤醒时的 MMIO；测量最大关中断时长。

**回归：** `test_runtime_wake_lock_free.cpp`、`test_runtime_wake_race.cpp`、`test_runtime_wake_timeout.cpp`、IRQ/Timer interleave、睡眠唤醒和 teardown 压力测试。

### P0-02 将 Runtime 故障分级，避免可恢复错误直接停机

**源码位置：** `src/kext/Ath10kPCIDevice.cpp` 的 `allocateHTTRxPool()`、RX refill 和 HTT runtime 路径；`wmiTimerFired()`、`runtimeIRQAction()` 的错误传播与 `endWMIRuntime()` 调用路径。

**确认事实：** 初始 RX Pool 分配有有限重试；运行时 refill 分配失败（例如 `htt-refill-allocation`）以及部分 sync/index/解析错误仍可能向上传播，最终结束整个 Runtime。不能将所有 `htt-*` 错误统一视为可恢复。

**当前实施状态（2026-12-31）：** 已完成分级与受控重建。
- 故障分级表：`src/kext/Ath10kConnection.hpp` 的 `RuntimeFaultEntry` 表是唯一事实来源，`runtimeStateErrorRetryable()`/`associationLevelError()` 只是它的派生查询；类别为 `deferred-retry`（CE 快照/读索引滞后，或事务尚未把缓冲区交给硬件）、`association`（只结束本次关联）和 `fatal`（DMA/环/所有权不确定）。**未登记的 reason 一律判为 `fatal`**，新增错误码不可能“默认安全”。运行时停止日志新增 `fault=<类别>`。
- RX reserve：`src/runtime/Ath10kRXReserveRuntime.hpp` 预分配 `Ath10k::kRXReserveCapacity` 个 packet，带低水位异步补充、`hits/misses/refills/failures` 计数和 WorkLoop barrier drain；reserve 未命中时仍回退为直接分配，因此耗尽退化为有界背压而不是停运行时。
- 畸形帧丢弃：`appendRXBatch`/`recordWMIBSS`/`parseHTTSetup` 与 RX indication 的帧级畸形（peer/长度/安全/重放）本来就走 `rxBatchDrop`→`rxDrop` 记 reason，并在 RX 批次事务内暂存，丢帧不会破坏 credit/所有权事务；同一路径里的致命返回只剩 DMA/所有权不变量（`htt-rx-buffer-id`、`htt-rx-duplicate-buffer`、`htt-paddr-*`）。
- 受控重建：`src/kext/Ath10kRecoveryPolicy.hpp` 在 KEXT 作用域保存预算（重建会重建设备实例，计数必须跨实例存活）：最多 `kRecoveryMaxRestarts`(3) 次连续重建、两次之间 `kRecoveryCooldownMs`(20 s) 冷却，只有运行时长达到 `kRecoveryStableMs`(60 s) 才归还预算。`requestDeviceRestart()` 在冷却期或预算用尽时拒绝并置 `Ath10kRecoveryPhase=recovery-cooldown|recovery-exhausted`；IOService termination 失败的重试保留已扣预算，既不等冷却也不重复扣费。
- 明确限制：驱动不会自行发起重建，恢复仍由 App 通过既有的受控终止/rematch 路径触发；本轮只保证这条路不会被固件崩溃循环无限复用。自主重建需要独立的 owner/生命周期设计，未在此声明完成。

**实施任务：**
- [x] 枚举所有 `htt-*`、`runtime-*` 返回值及其调用者，建立错误分类表。（2026-12-31：`RuntimeFaultEntry` 表 + `classifyRuntimeFault()`，未登记项 Fatal）
- [x] **Drop-and-continue：** 仅对单帧畸形输入使用；必须先证明 descriptor 状态和 DMA ownership 仍可信。（2026-12-31：核实帧级畸形只经 `rxBatchDrop` 记 reason，`tests/test_hostile_input.cpp`、`tests/test_rx_refill.cpp` 与新增静态契约覆盖）
- [x] **Deferred retry：** 对临时资源压力、暂态 CE/MMIO 状态使用有界重试；重试期间保留原有 Buffer 所有权。（2026-12-31：`deferred-retry` 类别 + `kRuntimeStateRetryMs` 窗口）
- [x] **Controlled rebuild：** DMA mapping 不可信、环损坏、固件崩溃、未知/重复 Buffer ID 或 ownership 不确定时进入受控重建，不得盲目继续。（2026-12-31：`fatal` 类别 fail-closed + `Ath10kRecoveryPolicy` 预算/冷却/稳定窗口；重建仍由 App 触发的受控终止/rematch 执行）
- [x] 为 RX refill 增加预分配 reserve pool；reserve 耗尽时实施有界 backpressure/drop 并异步补充。（`Ath10kRXReserveRuntime.hpp`，低水位异步补充 + take() 回退分配）
- [x] 增加错误计数、重试时长、reserve 占用、丢帧数和升级恢复原因诊断。（`stateRetries`/`stateRetryReason`、reserve hits/misses/refills/failures、`rxDropName`、`fault=<类别>`、`Ath10kRecoveryRestarts`/`Ath10kRecoveryExhausted`/`Ath10kRuntimeStopReason`）
- [x] 审计 stop/reset/restart/quarantine，禁止重复释放、提前复用设备持有的 DMA Buffer。（既有 quarantine/DMA 门禁 + 本次重建预算：预算耗尽即拒绝 rematch）

**验收：** 临时分配压力不再无必要地终止 Runtime；畸形单帧能安全隔离；ownership 不确定时 fail-closed 并受控恢复；无 double-free、过早复用或 descriptor 泄漏。

**回归：** `tests/test_rx_refill.cpp`、`tests/test_rx_reserve.cpp`、`tests/test_rx_reserve_runtime.cpp`、`tests/test_hostile_input.cpp`、`tests/test_connection.cpp`（分级表一致性/唯一性/fail-closed 默认）、`tests/test_recovery.cpp`、`tests/test_recovery_policy.cpp`、DMA quarantine 与 firmware crash recovery 测试。

### P0-03 验证并启用 KEXT 栈保护

**源码位置：** `Makefile` 的全局 `KFLAGS`，审计定位约第 45 行。

**确认事实：** 当前全局参数包含 `-fno-stack-check -fno-stack-protector`。这关闭了常规 Stack Canary 栈保护生成。驱动解析无线空口和固件输入，包括 WMI/HTT/TLV/RX metadata、Peer 和聚合字段。

**当前实施状态（2026-12-31）：** 可行性 + 单机加载验证均已完成，并已在 2026-12-31 改为默认启用（`STACK_PROTECTOR ?= 1`，`STACK_PROTECTOR=0` 为显式退回）。本机 Xcode 26.3；`xcrun nm -m /System/Library/Kernels/kernel` 显示内核导出 `___stack_chk_fail`（external `__TEXT,__text`）与 `___stack_chk_guard`（external `__DATA,__common`）。设为 1 时用 `-fstack-protector-strong` 编译/链接成功，`otool -tV` 显示 140 处 canary 失败分支（共 486 个 text 符号），体积增加约 17.5 KB。`scripts/check-kext-symbols.py` 仅在 `STACK_PROTECTOR=1` 时由 Makefile 传入 `--allow-kernel-canary` 且符号名完全匹配才放行这两个内核符号，`STACK_PROTECTOR=0` 仍走严格门禁。2026-12-31 将 UUID `88854788-E5C0-3148-A001-4B0346386621` 的栈保护 debug KEXT 经 OpenCore 注入并重启：`kmutil showloaded` 报告同一 UUID，驱动进入正常工作（固件下载/回读成功、en2 取得 DHCP 地址与默认路由），启动日志无 `stack_chk` 故障。运行时树外加载在本机被 `KMErrorDomain Code=28 "requires a reboot"` 拒绝，只能走开机注入路径。

**尚未完成：** 最小支持内核 11.0 的**二进制**导出证据（当前为源码级证据：xnu `xnu-7195.141.2`（macOS 11 分支）的 `libkern/stack_protector.c` 在文件作用域定义 `unsigned long __stack_chk_guard = 0UL;` 与 `void __stack_chk_fail(void)`，与 24H241 上加载器解析的是同一组符号；本机无 Big Sur 主机，`/Library/Developer/KDKs` 也没有对应 KDK。需在 Big Sur 上执行 `xcrun nm -m /System/Library/Kernels/kernel | grep stack_chk` 才能升级为二进制证据），以及 `-fno-stack-check` 的单独评估。恶意输入语料已完成（见下）。

**实施任务：**
- [x] 在目标 Apple Clang、目标 macOS kernel 和 KEXT 链接环境验证 `-fstack-protector-strong` 或最强受支持选项。
- [x] 检查目标对象文件是否生成 canary 检查，确认运行时符号解析。
- [x] 在目标机器完成 KEXT link/load 验证后，才移除全局禁用项并启用保护。
- [x] 单独评估 `-fno-stack-check`；它与 `-fno-stack-protector` 不等价，不可混为一谈。（2026-12-31 结论：**必须保留**。Apple clang 驱动默认向 cc1 传 `-fstack-check`，开启时任何达到 4 KiB 预算的栈帧都会生成 `___chkstk_darwin`/`___chkstk_darwin_llvm_probe` 并引入 weak `____chkstk_darwin`，正是 `scripts/check-kext-symbols.py` 拒绝的导入。实测 8192 字节数组 → 3 处 `chkstk` 引用；3900 字节数组 → 0 处；阈值即 Makefile 已有的 4096 帧预算。`tests/test_kernel_stack.py` 已加入“退出开关必须与帧预算成对存在”的契约。）
- [ ] 若目标内核不支持，记录精确限制和补偿措施，不得交付 unresolved canary symbols。
- [x] 加强长度、偏移、整数溢出、嵌套 TLV 和固定栈数组边界校验（2026-12-31：`tests/test_hostile_input.cpp` 已在 ASan/UBSan 下覆盖 WMI/HTT TLV 截断与超长、host-memory 请求回绕与 8 MiB 总量溢出、`WMIBSS.rsn`/速率/服务位图定长数组边界、raw-RX 长度与归一化拒绝，并对四个解析器做确定性变异扫描；由 `scripts/run-tests.sh` 编译执行）。

**验收：** canary 符号正确链接、KEXT 可加载；恶意/畸形输入测试通过；若无法启用，限制和替代控制有书面记录。

**回归：** `test_stack_protector_build.sh`、KEXT symbol/link/load 检查、parser boundary tests、malformed-input fuzz corpus。

## 3. P1：吞吐量与延迟

### P1-01 CE1 从单 Buffer 改为独立 DMA Buffer Pool

**源码位置：** `src/kext/Ath10kCE.hpp:88–90`；`src/kext/Ath10kPCIDevice.hpp:617,657–658`；`src/kext/Ath10kPCIDevice.cpp:1874–1938,3779–3825`。

**确认事实：** CE1 目标描述符环配置 512 项，但运行时接收使用 `_htcReadyBuffer` 及一个可复用 runtime RX slot；消息处理后需重新投递并执行 DMA/descriptor sync 与 doorbell 操作。CE2 也有单个可复用 WMI Buffer，须单独评估。

**纠正项：** 1 ms 是 pending/deferred 情况下的重调度间隔，不代表每个包固定等待 1 ms；IRQ 可立即唤醒。必须测量实际 IRQ 与 deferred latency。

**实施任务：**
- [x] 建立独立 Buffer Pool，先实现 64 个 Buffer，再测量比较 128（2026-12-31：`Ath10k::CERxPool`（`src/kext/Ath10kCERxPool.hpp`）负责序号/容量记账，`kCE1RxPoolSize = 64` 在 `prepareWMIRuntime()` 启动；容量必须是 2 的幂且整除 512。128 的对比需要真实硬件吞吐/p99 数据，本机无法测量，因此默认容量暂不变）。
- [x] 使用 producer/consumer 索引，批量处理 descriptor refill/doorbell（须先验证硬件顺序约束）（描述符按 slot 递增写入，一次 `OSSynchronizeIO` + ring sync 后只写一次 `dst_write_index` 并 readback 校验，与 Linux ath10k CE 的 wmptr 语义一致；运行期每 `kCE1RxRepostBatch = 16` 个完成或每次 drain 末尾合并提交一次）。
- [x] 对 CE2 WMI receive 做单独审计和是否扩池的决定（结论：维持单 Buffer。CE2 目标环 128 项，但 WMI 事件速率低且在同一 drain 内解析后立即重投递；扩池只增加 63 个 2 KiB 映射而没有可测量收益。保留 `ce2RepostPending/ce2RepostRetryable` 语义）。
- [x] 将每个 Buffer 纳入 stop/reset、sleep/wake、firmware crash、restart 和 DMA quarantine 生命周期（`endWMIRuntime()`/`startRuntimeCEIRQ()`/`clearTargetProbeState()` 失效池索引；Buffer 只在 `stop()`/`free()` 且 `releaseDMA && !_dmaQuarantine` 时释放；quarantine 只失效索引、保留映射）。
- [x] 记录 pool 空闲数、耗尽、重试、drop、repost 延迟和批次大小（诊断属性 `Ath10kCE1RxPool{Active,Size,Free,Outstanding,Posted,Batches,LastBatch,MaxBatch,MaxOutstanding,Exhaustion,RepostRetries,RepostFailures,Drops,RepostLatencyLastUs,RepostLatencyMaxUs}`）。

**验收：** descriptor 不引用 free/CPU-owned Buffer；无重复 repost、重启泄漏或 ownership 错乱；吞吐和 p99 latency 改善且丢包不恶化。（源码级已满足：每个描述符地址都逐次校验属主 Buffer，完成必须命中 consumer slot，任何不一致 fail-closed；吞吐/p99 改善与 64 vs 128 对比仍需硬件实测，本次未宣称。）

**回归：** `test_ce1_rx_pool.cpp`、`test_ce1_ring_wrap.cpp`、`test_ce1_batch_repost.cpp`、`test_ce1_quarantine.cpp`，另加 CE2 repost 和 teardown/restart 测试（四个新测试已纳入 `scripts/run-tests.sh`；CE2 repost 重试仍由 `test_wmi_runtime.cpp` 的 `repostRetry` 覆盖，teardown/restart 由 `test_ce1_quarantine.cpp` 覆盖）。

### P1-02 减少 TX 热路径 MMIO 读取

**源码位置：** `src/network/ethernet/Ath10kNetwork.cpp` 的 `submitDataPacket()`；`src/kext/Ath10kCE.hpp` 的 `readCESnapshot()`；`src/kext/Ath10kConnection.hpp` 的 `kDataTXStructCheckInterval`、`ConnectionState::dataStructCheckCountdown/dataStructChecks`；doorbell 写入及 readback 位于 submit 路径内。

**确认事实：** `submitDataPacket()` 热路径读取 CE4 的 `src_write_index` 与 `current_src_read` 两个索引；完整 `readCESnapshot()`（14 个寄存器）按 `kDataTXStructCheckInterval`（64 包）有界周期执行；提交路径还写 doorbell 并读回。`serviceDataTX()` 也有 snapshot，但它是服务周期工作，不能误算为每包必然执行第二次 snapshot。

**未证实项：** 每次 MMIO 是否必然关闭中断/自旋锁，以及单次读取是否耗时 1 μs，均须测量，不能当成事实。

**当前实施状态（2026-12-31）：** `submitDataPacket()` 每包只读取 CE4 的 `src_write_index`（producer）与 `current_src_read`（consumer）两个寄存器，不再每包执行 14 寄存器 `readCESnapshot()`。完整 snapshot（含 `validateBMIPipeStructure` 的 base/size/ctrl1/字节序校验）改为每 `kDataTXStructCheckInterval`（64）个包执行一次，因此硬件被复位/重编程最多在一个有界窗口内被发现并 fail-closed；`serviceDataTX()` 每个服务周期仍做完整 snapshot，是结构主校验。producer/consumer 值复用原有的 idle/full 判据（`data-tx-ce-not-idle`、`data-tx-ce-producer`）。逐包 doorbell readback 按计划默认保留，模糊写入 reconciliation 不变；Deferred 写仍回滚 slot/写指针/高水位；watchdog 语义未改。热路径 MMIO 明细通过 debug-only `Ath10kPerfDataTx*` 计数与常驻 `Ath10kDataTxStructChecks` 发布。**尚未完成：** 在真实硬件上测量 MMIO 延迟与 CPU 成本，并在取得 PCIe/MMIO ordering 与 posted-write completion 证据后再评估是否可移除逐包 readback。

**实施任务：**
- [x] 确认每包真正必需的硬件状态，软件缓存 producer/index 状态。（2026-12-31：每包真正必需的是 CE4 的 `src_write_index` 与 `current_src_read`；软件写指针 `dataWrite` 继续缓存，producer 每包直读用于与软件写指针比对。）
- [x] 热路径只读取必要的 consumer/index，完整 snapshot 移至有界服务周期或诊断路径。（2026-12-31：`submitDataPacket()` 快路径只读 2 个寄存器；完整 14 寄存器 snapshot + `validateBMIPipeStructure` 按 `kDataTXStructCheckInterval = 64` 包的有界周期执行，`serviceDataTX()` 每个服务周期仍做完整 snapshot 作为结构主校验。）
- [ ] 只有在验证 PCIe/MMIO ordering 和 posted-write completion 语义后，才移除逐包 doorbell readback。（默认保留：本轮未移除逐包 doorbell readback，模糊写入仍由 readback 与 `serviceDataTX` 观察，未测得 ordering 证据前不得删除。）
- [x] 保留 Deferred、失败回滚、模糊写入结果 reconciliation 和 watchdog 语义。（2026-12-31：Deferred 写仍回滚 slot/写指针/高水位并返回 `data-tx-doorbell-retryable`；读回不一致仍记 `dataDoorbellUnconfirmed` 并保留 pending；watchdog 判定与超时路径未改。）
- [x] 统计 MMIO reads/writes per packet、实际延迟和 CPU 占用。（2026-12-31：debug 构建新增 `Ath10kPerfDataTxSubmits`、`Ath10kPerfDataTxIndexReads`、`Ath10kPerfDataTxSnapshotReads`、`Ath10kPerfDataTxDoorbellWrites`、`Ath10kPerfDataTxDoorbellReads` 与常驻的 `Ath10kDataTxStructChecks`；release 不生成这些计数。真实 MMIO 延迟/CPU 仍需硬件测量。）

**验收：** MMIO 次数和 CPU 成本下降；无丢 doorbell、重复提交、过早释放 slot 或 watchdog 回归。

**回归：** `test_board_flow.cpp`、`test_connection.cpp`、`test_tx_watchdog.cpp`、`test_dma_policy.cpp`、`test_tx_mmio_fastpath.cpp`。

### P1-03 扩大 TX 软件 slot window

**源码位置：** `src/kext/Ath10kConnection.hpp:70–84,269`（`ATH10K_DATA_TX_SLOTS` 默认值、两条 `static_assert`、`DataTxSlot dataTX[kDataTxSlots]`）；`Makefile:33–35`（`TX_SLOTS ?= 128`）；`src/network/ethernet/Ath10kNetwork.cpp` 的 `submitDataPacket()`／`serviceDataTX()`；`tests/test_tx_window.cpp`。

**确认事实：** 原 `ATH10K_DATA_TX_SLOTS` 只允许 16/32/64，唯一硬限制是 `static_assert`；CE4 source ring 为 8192 项，HTT TX ID/MSDU 描述符数由驱动在 WMI TLV INIT 中配置为 1056（`cfg[28]`）。其余路径（slot 线性分配、CE 掩码推进、`dataPending >= kDataTxSlots` 的 admission、`dataHigh`、watchdog 扫描、`3/4` 唤醒门限）都与容量无关，因此扩大窗口不需要改记账逻辑。单条 HTT data completion 的批量上限受两个协议事实约束：HTC 数据管道消息最大 256 字节（12 字节头 + 2 字节/ID → 122 个 ID），且 ID 计数字段本身只有 1 字节。128 窗口的 DMA 内存为 128×(2048+256+16) ≈ 290 KiB，仍是常量上界。

**当前实施状态（2026-12-31）：** `TX_SLOTS` 默认值改为 128，头文件回退默认值同步为 128；`static_assert` 放宽为“16..256 的 2 的幂”，并新增“窗口必须小于 1056 个 HTT ID”的独立断言（取 1024 为保守上界），使 txId 轮转在有限步内一定能找到空闲 ID。16/32/64 继续作为回归配置，256 可编译但仅用于评估，不改变默认值。completion 解析器的 ID 计数比较提升为 `UInt32`，避免窗口 ≥255 时的恒假比较告警，语义不变。新增 `tests/test_tx_window.cpp`，在 128 与 256 两种配置下覆盖满窗 admission/backpressure、CE4 与 ID 双回绕、乱序与分批 completion、CE/HTT 两个释放条件独立推进、迟到/重复 ID 拒绝、满窗看门狗和 teardown 不伪造完成；`test_connection.cpp` 的满窗 flow 改为按 256 字节消息上限拆分 completion。**尚未完成：** 真实硬件上的窗口收益（completion latency、包长、空口条件）测量，以及据此决定 256 是否值得成为默认。

**实施任务：**
- [x] 先完整实现 128 slots 并验证，再单独评估 256；256 不是预先认定的最优值。（2026-12-31：128 为默认并被全部回归覆盖；256 可通过 `TX_SLOTS=256` 编译并通过 `test_tx_window.cpp`。）
- [x] 同步修改 `DataTxSlot`、backing buffers、static_assert、ID 分配/冲突处理。（2026-12-31：`DataTxSlot` 与 `_dataBuffers[kDataTxSlots]` 本身按容量声明，只需放宽断言；ID 轮转 `(txId+1) % 1056` 跳过已占用 ID，窗口 <1056 时必然收敛。）
- [x] 审计 completion parser、队列 admission/backpressure、队列唤醒和 watchdog。（2026-12-31：parser 增加 `UInt32` 计数比较；admission 仍是 `dataPending >= kDataTxSlots`，唤醒门限仍是 3/4 窗口；watchdog 的 5 s 上界与 pause 语义未变。）
- [x] 覆盖 wraparound、乱序/延迟 completion、stop/restart、DMA quarantine 和内存释放。（2026-12-31：`test_tx_window.cpp` 覆盖 CE4 环尾回绕、ID 命名空间回绕、乱序/分批 completion、teardown 保留；stop/restart 与 DMA quarantine 由 `test_connection.cpp`、`test_tx_watchdog.cpp` 既有用例覆盖。）
- [ ] 以实际 completion latency、包长、固件队列和空口条件测量窗口收益。

**验收：** 吞吐提升且内存有界；无 ID collision、stale completion 误接收、slot 泄漏或 teardown race。

**回归：** `test_connection.cpp`（16/32/128）、`test_tx_watchdog.cpp`、`test_board_flow.cpp`、`test_tx_window.cpp`（128 默认与 256 两种编译配置）。

### P1-04 Runtime 调度公平性与 Lost Wakeup

**源码位置：** `src/runtime/Ath10kRuntime.cpp:192–232,429–480`；`src/kext/Ath10kPCIDevice.cpp:1332–1373,2879–2896`。

**确认事实：** IRQ 与 Timer 路径在 WorkLoop 中处理 Runtime 工作；RX drain 原来使用 `kHTTRxBudget = 64`。固定 packet budget 不代表服务时间固定，因为每包处理成本不同。

**当前实施状态（2026-12-31）：** 已实施时间预算 + 加权时间片 + 按类配额。
- 新增 `src/kext/Ath10kRuntimeScheduler.hpp`：`ATH10K_RUNTIME_SERVICE_BUDGET_US`（默认 3000，允许 500..20000，编译期 `static_assert`），每轮 `RuntimeServicePass` 计算累计时间片（WMI 25% / RX 75% / TX 100%）；条目配额 `kRuntimeServiceQuota` 为 WMI 32、RX 64（在 `Ath10kRxSetup.hpp` 与 `kHTTRxBudget` 双向校验）、TX 256（在 `Ath10kConnection.hpp` 校验覆盖整个软件窗口，保证整窗完成仍在同一轮回收）。
- 三个批量循环（`drainWMIRuntime()`、`serviceHTTRx()`、`serviceDataTX()`）都在进入循环前取**一次**绝对截止时间，循环内只比较时间戳；用尽配额或时间片时置 `remaining`/`truncated` 并立即返回，剩余工作交给 1 ms 续调度。TX 若在扫描中途让出**不推进** `dataRead`，避免被跳过的 CE 已消费 slot 永远得不到 `ceConsumed` 而误报 5 s 超时。
- Lost Wakeup 收尾：`runtimeIRQAction()` 与 `wmiTimerFired()` 在 `unmaskRuntimeWorkerIRQ()` 成功之后**重查一次** CE wrapper cause；若仍有 pending 则只安排一次 1 ms 续调度，不回到 `while (pending)` 循环。`_service.truncated` 也计入 handoff 的 pending 判定。
- 观测：`RuntimeServiceStats` 记录每轮耗时（last/max）、各类处理量（last/max）、时间片/配额让出次数、续调度次数与各类最长饥饿时间；仅在 `ATH10K_DIAGNOSTICS=1` 时通过 `Ath10kRuntimeService*` 属性发布，release 不含属性发布开销。
- 未改变：RX 条目配额仍为 64（没有把 budget 提到 256），处理顺序仍是 WMI → RX → TX，既有错误分级/Deferred/quarantine 语义不变。

**实施任务：**
- [x] 改为时间预算驱动的 bounded service pass。（`Ath10kRuntimeScheduler.hpp` + 三处循环内的 `expiredAt()` 检查）
- [x] 对 RX、TX completion、WMI 采用明确配额或 weighted round-robin，防止互相饿死。（累计时间片 1:2:1 + 每类条目配额；前一类提前结束的空闲时间可以被后一类使用）
- [x] handoff 时重新检查 pending IRQ/cause；验证 unmask/recheck 顺序，消除 Lost Wakeup。（unmask 后单次重查 + 1 ms 续调度）
- [x] 禁止无界 `while(pending)`；不要简单把 RX budget 从 64 提到 256。（RX 配额保持 64）
- [x] 记录每轮耗时、每类处理量、续调度次数和最长饥饿时间。（`RuntimeServiceStats`，诊断属性可读）

**验收：** 每轮服务时间有界；无 starvation/lost work；混合 RX/TX/WMI 压力下 p99 latency 稳定。主机侧已验证“预算/时间片/配额/让出/饥饿统计”的确定性与 handoff 重查顺序；混合负载下的 p99 仍需硬件测量。

**回归：** `tests/test_runtime_budget_fairness.cpp`（加权时间片、配额、让出与饥饿统计）、`tests/test_runtime_irq.cpp`（unmask 后重查 cause 的 Lost Wakeup 场景）、`tests/test_runtime_irq_timer_interleave.py`（timer/action 的 mask → service → unmask → recheck 顺序，三处循环均有预算检查）、`tests/test_rx_pipeline.cpp`、`tests/test_wmi_runtime.cpp`、`tests/test_connection.cpp`、`tests/test_tx_window.cpp`。

### P1-05 RX reorder 内存与整块复制

**源码位置：** `src/kext/Ath10kRX.hpp:5–17,77–108,496–606`（`kReorderBudgetBytes`/`kReorderSessionBudgetBytes`、`RXFrames`、`RXReorderEntry`、`rxReorderPack()`）；`src/kext/Ath10kRX.hpp` 的 `RXReorder::receive()`/`step()`；`src/network/ethernet/Ath10kNetwork.cpp` 的 `releaseRXFrames()`、`finishNetworkRX()`、`serviceRXReorder()`。

**确认事实：** 改动前 reorder 保存固定尺寸 `RXBatch`（约 16.6 KB），`clone()` 用 `IOMalloc(sizeof(RXBatch))` + 整块 `bcopy`；全局 reorder budget 为 1 MiB，按固定 batch 估算 held cap 为 62。BA window 为 64 不代表必然丢包，但多 Peer/TID 乱序压力下可能更早触发全局 held allocation/drop，且单个会话可以吃光全局预算。

**当前实施状态（2026-12-31）：** 已改为紧凑变长存储 + 双层字节预算。
- 存储：新增 `RXReorderEntry`（descriptor 300B + native header 24B + 元数据 + `offsets[count]`/`lengths[count]` + `data[used]`），`rxReorderEntryBytes()` 给出真实分配长度，`rxReorderPack()` 只复制实际 payload 与有效子帧表；条目用 `allocBytes` 记录分配长度，擦除/释放都以它为准（`destroy(entry, bytes)`）。
- 交付路径统一：新增借用型视图 `RXFrames`，`releaseRXBatch(RXBatch&)` 改为 `releaseRXFrames(const RXFrames&)`，立即交付用 `rxBatchFrames()`、保存交付用 `RXReorder::framesOf()`，避免为了统一路径再复制 payload；交付前的 `acceptSecureRX`/PN/Key epoch/EAPOL 顺序完全不变。
- 预算：全局上限仍是 `kReorderBudgetBytes = 1 MiB`，但按 `allocBytes` 计费；新增 `kReorderSessionBudgetBytes = kReorderBudgetBytes/4`（256 KiB）作为 per-BA-session 公平配额，保证至少 4 个会话可同时推进，任一超限只丢当前帧（`Allocation`）。编译期断言保证会话配额能容纳多个满尺寸批次且不超过全局预算。
- 语义不变：序号窗口推进、重复帧、迟到（≥2048）、100 ms 空洞超时、DELBA 顺序排空、Peer/generation 失效、rekey 丢弃（`discardForKeyChange`）逻辑均未修改，仅把条目类型和计费换掉。
- 观测：新增 `heldBytes`/`peakHeldBytes`/`copiedBytes`/`maxHoldMs`/`sessionOverflow`，与既有 `held/queued/released/duplicates/late/timeouts/holes/overflow` 一起发布为 `Ath10kRxReorder*` 属性（`Ath10kRxReorderHeldBytes`/`PeakHeldBytes`/`CopiedBytes`/`MaxHoldMs`/`SessionOverflow`）。
- 已确认的量化效果（主机侧）：单个小批次条目约为固定 `RXBatch` 的 1/40；副本字节数从 `sizeof(RXBatch)` 降为实际 `used`。**尚未完成：** 真实硬件上的 reorder 内存峰值、复制耗时与 drop 原因分布测量。

**实施任务：**
- [x] 评估紧凑变长 reorder storage，按实际 payload bytes 计费。（2026-12-31：`RXReorderEntry` + `rxReorderEntryBytes()`，`clone` 只分配 metadata + offsets/lengths + `used` 字节。）
- [x] 保留全局内存上限，增加 per-BA-session 公平配额，避免单个会话耗尽全局预算。（全局 1 MiB + 会话 256 KiB，两个方向都在 `receive()` 内检查，超限只丢当前帧。）
- [x] 保留序号窗口、超时、重复帧、BAR 和交付顺序语义。（`test_rx_pipeline.cpp`、`test_rx_compact_reorder.cpp` 覆盖；`test_connection.cpp` 的 rekey 丢弃断言增加 `heldBytes`/`session.bytes` 归零检查。）
- [x] 记录分配字节、复制字节、保留时长及 drop 原因。（`heldBytes`/`peakHeldBytes`/`copiedBytes`/`maxHoldMs`/`sessionOverflow` + 既有 `overflow`，drop 仍统一计入 `Allocation`。硬件侧数值待实测。）

**验收：** 内存有界（`heldBytes <= 1 MiB`、单会话 `<= 256 KiB`）；无乱序/重复/漏交付；多 Peer/TID 之间公平；CPU copy 成本下降。主机侧以上四项均已有断言；硬件峰值与耗时仍需实测。

**回归：** `test_rx_pipeline.cpp`、`test_rx_reorder_delivery_contract.py`（容器边界、紧凑计费、view 语义、擦除契约）、`test_rx_compact_reorder.cpp`（紧凑存储、几何 fail-closed、序号/重复/迟到/超时/DELBA）、`test_rx_memory_budget.cpp`（全局上界、会话配额公平性、超限丢帧计数、排空/重置归零）、`test_network_rx.cpp`（生产方法整合）、`test_connection.cpp`（rekey 丢弃与预算归零）、`test_rx_secret_lifecycle.py`（变长擦除在释放之前）。

### P1-06 RX DMA address 反查优化

**源码位置：** `src/kext/Ath10kRxSetup.hpp:31–45,55–63,104–180,295–310`（反向索引常量、`RxSetupState::addressIndex`、`rxAddressHash()`/`rxAddressIndex*()`/`rxBufferIdForAddress()`、PADDR 解析分支）；`src/kext/Ath10kPCIDevice.cpp:3055–3064,3484–3489`（建立/维护索引的两处 `addresses[]` 写入）。

**确认事实：** 对每个返回 DMA address 进行最多 1023 项线性查找；单条消息可包含多个地址（上限 256），最坏比较次数约 256×1023。

**当前实施状态（2026-12-31）：** 已改为显式反向索引 + 有界探测。
- 算术映射已排除并记录原因：`addresses[]` 只在初次填 ring 时满足 `chunkBase + offset*2 KiB`；每个 Buffer 的第一次显式完成会把映射迁移到**独立**的 `_httRecycled[id]` DMA Buffer（`serviceRxRefill` 提交阶段），之后地址与 chunk 基址没有算术关系。因此不能用 `address >> 11` 或 `address - chunkBase` 推算 ID。
- 索引：`RxSetupState::addressIndex[4096]` 存 `id+1`（0 为空），`rxAddressHash()` 先丢掉 2 KiB 对齐产生的低 11 位再乘法混合。`rtxAddressIndexInsert()` 在负载达到 `kRxAddressLoadLimit`（50%）时按 `addresses[]` 整体重建。旧映射条目不做物理删除：命中后用 `addresses[id]` 精确复核，不匹配就继续探测；空槽是“确定不存在”，因此删除语义不需要墓碑，也不会误报。
- 查找：`rxBufferIdForAddress()` 最多探测 `kRxAddressProbeLimit = 32` 个槽位；正常负载下命中只需 1–3 次。为保持改造前的语义（合法地址绝不能被拒），探测上限用尽时回退到精确线性扫描并计入 `paddrAddressLookupFallbacks`——最坏情况退化为改造前的成本，而不是引入误拒。
- 重复地址检测：由 256 项 O(n²) 的 `addressIds` 比较改为 `kHTTRxPosted` 位图（`addressSeen[128]`），单条指示的重复检查降为 O(1)/地址。
- 维护点只有两处（初次填 ring、refill 迁移提交），都由 `tests/test_rx_address_index_contract.py` 静态保证“每个 `addresses[]` 写入后必须有一次插入”。
- 诊断：新增 `paddrAddressLookups`/`paddrAddressLookupSteps`/`paddrAddressLookupWorst`/`paddrAddressLookupMisses`/`paddrAddressLookupFallbacks`/`addressIndexRebuilds`/`addressIndexUsed`，发布为 `Ath10kHTTRxAddress*` 属性（诊断构建）。内存成本为 8 KiB 固定数组，无动态分配。
- **尚未完成：** 真实硬件上的查找耗时占比（主机侧只验证了探测次数与上界）。

**实施任务：**
- [x] 验证 DMA 地址布局是否允许可靠地从地址计算 Buffer ID。（结论：**不能**。初次填充后地址仍是 chunk 连续的，但每个 Buffer 在第一次显式完成后迁移到独立映射，长期运行后全部不再满足算术关系。）
- [x] 若不能安全算术映射，建立 reverse map/hash，避免逐地址扫描整个 Buffer 数组。（`addressIndex[4096]` + 50% 负载上限 + 32 次探测上限 + 精确确认 + 越界回退。）
- [x] 检查重复地址、未知地址、过期 generation、重启后 stale mapping 和 quarantine。（未知/未对齐/已迁移走的旧地址一律 `htt-paddr-ownership`；重复地址走 `htt-paddr-duplicate` 位图；pending 仍按 ownership 拒绝；重启会重建整个 `_rxSetup`，索引随状态清零。）
- [x] 比较 lookup CPU 时间和内存成本。（主机侧：单地址命中探测 1–3 次，精确上界 32 次；256 地址指示的总探测次数 ≤ 256×32，而改造前最坏约 262k 次地址比较。内存为 8 KiB 常量。硬件占比待实测。）

**验收：** 查询复杂度下降（1023 项线性扫描 → 有界探测）；非法/重复/过期地址仍被可靠拒绝；无错误映射（命中必须与 `addresses[id]` 完全相等）。

**回归：** `test_rx_address_lookup.cpp`（初始池、迁移后、未知/未对齐/旧地址、重建、解析器 256 地址指示与步骤上界）、`test_rx_address_index_contract.py`（索引维护点与有界查找的源码契约）、`test_connection.cpp`（真实 RX 服务 2200 次 PADDR 迁移循环）、`test_rx_refill.cpp`、`test_hostile_input.cpp`、DMA quarantine/restart tests。

### P1-07 RX copy、DMA sync 与 allocation 成本审计（先测量再优化）

**源码位置：** `src/kext/Ath10kPCIDevice.cpp` 的 `allocateHTTRxPool()`、`serviceHTTRx()`、`serviceHTTRxOne()` 和 RX delivery 路径；`src/kext/Ath10kRxSetup.hpp`。

**已确认事实：**
- RX Pool 为 1023 个约 2 KiB Buffer，组织在 64 KiB DMA chunks 中，不是单个连续 2 MiB 分配。
- `serviceHTTRx()` 使用 `poolSynced[]` 跟踪每个 chunk 的同步；不能声称每个 MPDU 都对整个 chunk 同步。
- 已确认 RX 交付有 `mbuf_copyback`；reorder 还会复制整个固定 `RXBatch`。

**尚未证实、不得写成既定问题：**
- 尚无证据证明每帧固定发生三次全量复制。
- 本轮未找到 RX 路径中的 volatile byte wipe 证据。
- descriptor/refill/index 是否逐 MPDU 同步，仍需进一步逐调用路径核实。

**当前实施状态（2026-12-31）：** 先测量后优化，已完成计数与两处经源码确认的冗余消除。
- 计数（仅诊断构建）：`rxAssemblyCopyCalls/Bytes`（链式拼装复制）、`rxFrameCopies/Bytes`（`appendRXBatch` 逐帧复制，用批次 `count/used` 增量度量）、`rxMbufCopies/Bytes`（交付到 mbuf 的 `mbuf_copyback`）、`rxPayloadSyncs/Bytes`（取得 CPU 视图的 DMA sync，按 2 KiB Buffer 或 64 KiB chunk 如实计费）、`rxRingSyncs`/`rxIndexSyncs`，连同既有 `rxRefillBuffers/SyncFrames/ClearBytes` 一起发布为 `Ath10kPerfRx*` 属性。
- **已核实的每帧复制清单**（不再沿用“三次复制”的说法）：普通非链式帧 = 2 次（`appendRXBatch` 暂存 + `mbuf_copyback` 交付）；链式 MPDU = 3 次（增加拼装复制）；乱序保存再加 1 次紧凑条目复制（P1-05，仅乱序帧）。
- **已核实的 sync 边界**：每个 Buffer 首次被读取时同步一次（仍迁移到独立映射前是整 64 KiB chunk，迁移后是 2 KiB）；refill 每个 Buffer 先 `bzero(2048)` 再 `syncForDevice()`；每个完成批次同步一次 RX ring 与 write index，并在 ring 更新后执行 `OSSynchronizeIO()`。descriptor 与 payload 在同一个 2 KiB Buffer 内，不需要逐 MPDU 额外同步；没有发现 volatile byte wipe。
- **优化 1（确认冗余）**：链式拼装原先对每段整块复制 2 KiB，即使最后一段只用到几百字节。新增 `Ath10k::rxAssemblyPartBytes()`：第一段始终整段复制（解码器要读 300 字节描述符与 802.11 头），其余段按 `300 + indicated` 裁剪，用不到的段直接返回 0（连 DMA sync 都省掉），`status == 1` 的 raw/defrag 路径与长度未知时保持整段复制。实测（`tests/test_rx_copy_sync_bytes.cpp`）：1500 字节载荷的 2 段 MPDU 从 4096 字节降到 2048 字节（-50%），2300 字节载荷从 4096 降到 2600。
- **优化 2（确认冗余）**：链式 MPDU 的第一段在探测循环里已经 `syncFromDevice()`，拼装循环又经 `bufferData()` 同步了一次（同一 2 KiB Buffer 两次失效）。现在复用 `firstPart`，每个 Buffer 每批次只同步一次。
- 未做（无源码证据支持）：把 `bzero(2048)` 或 mbuf 交付复制去掉；改动 chunk 级同步粒度（迁移后已不再发生，重建为 32 个独立 DMA command 反而增加分配与映射成本）。
- **尚未完成：** 硬件侧的实际耗时占比（主机侧只固定了每帧复制字节数与 sync 次数）。

**实施任务：**
- [x] 加入计数/采样，测量每帧 copy 次数与字节数、DMA sync 次数与范围、分配次数和耗时。（字节级计数 + 既有 `rxRefillBuffers`/`rxReserve*`/`Duration rx`；分配次数在 P1-01/P0-02 已有计数。）
- [x] 追踪 descriptor、payload、refill 和 delivery 的 DMA ownership/sync 边界。（结论见上；descriptor 与 payload 同 Buffer，ring/index 每批次一次，refill 每 Buffer 一次。）
- [x] 只针对测量确认的冗余复制/同步做优化，维持 cache coherency 与 ownership 语义。（拼装尾部裁剪 + 首段重复同步；sync 顺序与 `OSSynchronizeIO()` 位置未改。）
- [x] 避免在没有源码证据时将“三次复制”或 volatile wipe 作为修复目标。（已用分阶段计数替换该说法；未找到 volatile wipe。）

**验收：** 有优化前后数据；无 DMA coherency、数据完整性或交付语义回归。主机侧已固定“前后字节数 + sync 次数”并有回归；硬件耗时占比待实测。

**回归：** `test_rx_copy_sync_bytes.cpp`（每段复制字节数、raw/未知长度不裁剪、越界截断、节省量固定）、`test_rx_copy_sync_accounting.py`（分阶段计数只在诊断构建、计数点必须紧跟真实复制点、首段不重复同步）、`test_connection.cpp`（真实 RX 服务全链路）、`test_network_rx.cpp`、`test_rx_refill.cpp`、`test_rx_pipeline.cpp`。

## 4. P2：PHY 能力与协商正确性

### P2-01 HT/VHT capability 逐项核验

**源码位置：** `src/kext/Ath10kConnection.hpp:855–860` 及 HT capability 构造附近（审计定位约 1804 行）。

**确认事实：** 当前本机 VHT 能力构造较保守，限制 MPDU/A-MPDU 声明并未声明部分 beamforming/STBC 能力。Peer VHT 字段来自对端信息，不能随意改写为本机能力。

**实施任务：**
- [ ] 从 QCA9377 silicon revision、固件 ABI 和实际驱动能力核实 RX/TX LDPC、RX/TX STBC、SU beamformer/beamformee。
- [ ] 核实最大 MPDU 与 RX Buffer/parser 能力，不能只改 capability bit。
- [ ] 正确区分本机本地能力、AP peer 广播能力和最终协商交集；beamformer/beamformee 方向分别处理。
- [ ] 不伪造或改写 AP 广播能力；A-MPDU exponent 作为最大能力，不等于每次聚合实际达到该大小。
- [ ] 在不同 AP、带宽和空间流配置下验证协商与实际速率。

**验收：** 只声明硬件/固件确实支持的能力；无超长帧越界；协商正确且吞吐有实测收益。

**回归：** `test_capability_limits.cpp`、`test_connection.cpp`、`test_rx_rate.cpp`、HT/VHT intersection、QCA9377 LDPC/STBC tests。

## 5. 跨项目实施要求与发布门槛

- [ ] 每个工作流单独 patch/commit，记录源码基线和回滚方式。
- [ ] 修改 DMA pool、TX slots、RX reorder 时，逐一核查所有权、同步方向、释放、quarantine、stop/reset/restart。
- [ ] 建立统一性能基线：吞吐、p50/p95/p99 延迟、丢包、CPU、MMIO 每包次数、DMA allocation failure、recovery 次数、最长关中断时长。
- [ ] Host 可测测试使用 ASan/UBSan；运行 Python regressions、静态检查、KEXT 构建和符号检查。
- [ ] 目标 Intel Mac 实测 KEXT load/unload、反复 sleep/wake、reconnect、firmware restart、双向流量和长时间 soak。
- [ ] 对 CE1 pool、TX window 的每个配置执行 DMA quarantine 和 teardown 测试。
- [ ] 未经实测，不将理论吞吐估算、假设 MMIO 延迟或潜在 panic 写成实测结论。
- [ ] PHY capability 修改必须有芯片/固件依据和 AP 互操作测试。

## 6. 实施顺序建议

1. P0-01 已改为安全回退：禁止锁内唤醒轮询并硬禁用 Target Idle Sleep；若未来恢复省电，必须先实现锁外异步唤醒状态机。P0-02 已实施 RX reserve pool、显式故障分级表、包级畸形帧丢弃与受控重建预算；驱动仍不会自行发起重建。P0-03 已默认启用栈保护并完成单机加载验证，仍需 macOS 11 二进制符号证据。
2. P1-01 CE1 pool 已实施（64 Buffer + 批量重投递；128 待硬件实测比较）；P1-02 TX MMIO 已实施（每包 2 索引快路径 + 64 包有界 snapshot，doorbell readback 暂保留，实测待硬件）；P1-03 TX window 已实施（默认 128，16/32/64 保留为回归配置，256 可配置待实测评估）；P1-04 Runtime 公平性已实施（时间预算 + 加权时间片 + 按类配额，unmask 后重查 cause）；P1-05 RX reorder 内存已实施（紧凑变长条目、全局 1 MiB + 每会话 256 KiB 配额、RXFrames 统一交付）；P1-06 RX DMA 地址反查已实施（4096 槽反向索引、50% 负载上限、32 次探测上限、精确确认 + 越界回退、重复地址位图）；P1-07 RX copy/sync 已测量并优化（分阶段计数、链式拼装按实际长度裁剪、首段重复 sync 消除）。
3. 下一步 P2-01 HT/VHT 能力协商核验（P1 中仅剩硬件实测项）。
4. P2-01 HT/VHT 能力协商。
5. 完成跨平台构建、目标硬件回归和长时间稳定性测试后再发布。

## 7. 需要用户确认的实施参数

- CE1 Buffer Pool：先 64，再按测量决定是否扩至 128。
- TX Window：源码默认已改为 128；256 需按完成延迟、内存和吞吐实测数据决定是否切换默认。
- Runtime 服务预算：`ATH10K_RUNTIME_SERVICE_BUDGET_US` 默认 3000（3 ms），可在 500..20000 内整体调整；时间片权重固定 1:2:1（WMI:RX:TX），调整预算不会改变各类的相对份额。
- RX reorder 预算：全局 `kReorderBudgetBytes = 1 MiB` 与每会话 `kReorderSessionBudgetBytes = kReorderBudgetBytes/4 = 256 KiB` 都是编译期常量，按条目实际 `allocBytes` 计费；如需放宽/收紧必须同时修改两个常量并保持 `static_assert`（会话配额 ≤ 全局预算、且能容纳多个满尺寸批次）。
- RX 地址反向索引：`kRxAddressSlots = 4096`（8 KiB 常量内存）与 `kRxAddressProbeLimit = 32` 是编译期常量，负载上限 `kRxAddressLoadLimit = 2048`；调小槽位会让 1023 个 Buffer 超过 50% 负载并频繁整体重建，调大探测上限只会增加最坏比较次数，两者都必须保持 `static_assert` 成立。
- RX 拼装复制裁剪：`Ath10k::rxAssemblyPartBytes()` 只在“非首段 + status != 1 + 指示长度非 0”时裁剪；首段整段复制是硬要求（300 字节描述符 + 802.11 头），放宽这条会让短帧的解码读取越界复制区。
- 交付方式：建议独立 Patch，保留原始源码和可回滚差异；也可同时提供完整源码包。

## 8. 本次审计边界声明

本文完整整理的是本轮对话中提出并复核的 QCA9377 性能、Runtime 稳定性和安全问题（六项初始性能问题加三项新增问题，并拆分为可执行子任务）。它不表示整个 Ath10kMac 仓库不存在其他历史问题，也不替代 `Ath10kMac-REFACTOR-PLAN.md` 中既有 R 系列维护记录。各条目的“当前实施状态”只覆盖其中列出的已提交改动与主机测试；真实硬件吞吐、空口条件和 PCIe/MMIO 时序仍必须实测，计划中未标注已实施的测试名称不代表测试已存在或通过。
