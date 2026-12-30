# M1-06：QCA9377 睡眠 / 唤醒异常记录

**状态：挂起（Suspended）**  
**记录日期：2026-12-30**  
**目标网卡：QCA9377 / en2**  
**网卡 MAC：** `3c:a0:67:c7:91:1f`

## 1. 任务背景

本任务用于调查 macOS 睡眠及唤醒过程中，QCA9377 无线网卡的设备状态、驱动运行状态和网络接口状态是否能够稳定恢复。

当前阶段已完成一轮睡眠/唤醒日志采集和初步分析，但尚未确认异常的根本原因，也没有形成完整的修复及回归验证结果。

现阶段决定暂时挂起 M1-06，将资源优先投入其他驱动稳定性和连接功能任务。挂起不代表问题已解决。

## 2. 已观察到的现象

### 2.1 睡眠与唤醒过程

Stage2 日志记录的主要时间线如下：

| 时间 | 观察事件 |
|---|---|
| 00:28:28 | 执行 `pmset sleepnow` |
| 00:28:58 | 系统进入睡眠 |
| 00:30:25 | 系统唤醒 |
| 00:30:25 | 应用检测到网络接口未激活，开始恢复流程 |
| 00:30:26 | 应用启动 Wake Recovery |
| 00:30:27 | 驱动重启请求返回 `0x0` |
| 00:30:30 | Wi-Fi 状态读取不可用 |
| 00:30:42 | 开始扫描 |
| 00:31:01 | 扫描完成，发现 18 个网络 |
| 00:31:02 | 发起连接请求 |
| 00:31:05 | 出现 `link-authorized` |
| 00:31:06 | 出现 `traffic sample-ready` |

### 2.2 网络接口状态变化

日志中的 en2 状态快照显示：

1. 睡眠前：接口处于 active 状态，IPv4 地址为 `192.168.1.8`，默认路由使用 en2。
2. 唤醒早期：接口仍处于 active 状态，原 IPv4 地址及默认路由仍然存在。
3. 唤醒后约 8 秒：接口仍处于 active 状态。
4. 唤醒后约 39 秒：接口变为 inactive，IPv4 地址和默认路由不再存在。
5. 唤醒后约 101 秒：接口重新 active，IPv4 地址及默认路由恢复。

网卡 MAC 地址保持为 `3c:a0:67:c7:91:1f`。

**阶段性现象：唤醒后网络接口出现 active → inactive → active 的状态变化。**

快照采集过程存在耗时，不能仅凭文件名或采集阶段标签将这些时间点视为精确的内核状态切换时间。

### 2.3 驱动状态

IORegistry 诊断记录中观察到：

- 睡眠前：`Ath10kRecoveryPhase = ready`。
- 唤醒早期：驱动仍报告 ready。
- 唤醒后约 8 秒：出现 `probe-running`，描述为 Firmware 和 Runtime 初始化进行中。
- 后续快照：重新报告 `ready`。
- WMI 初始化状态显示成功。
- PowerStatus 显示 active。

部分快照显示：

- `Ath10kIRQEnabled = No`
- `Ath10kRuntimeIRQMode = msi-worker`

这两个字段不能单独证明 IRQ 失效，需要结合 MSI Worker 实际运行状态、计数器和 IRQ 生命周期代码进一步确认。

## 3. 当前证据与结论边界

### 3.1 已有证据

- 系统确实执行了睡眠和唤醒过程。
- 驱动收到了系统睡眠及唤醒相关电源通知。
- 唤醒后应用启动了恢复流程。
- 扫描能够完成，并发现附近无线网络。
- 连接请求被接受，日志出现 `link-authorized`。
- 网络接口在唤醒后曾经 inactive，随后重新 active。
- 后续快照中 IPv4 地址和默认路由重新出现。

### 3.2 尚未证实的事项

目前没有充分证据证明：

- PCIe 设备在睡眠/唤醒期间发生了掉线或重新枚举。
- 驱动存在 DMA 所有权错误或 DMA Sync 失败。
- HTT RX/TX 环形队列发生异常。
- MSI IRQ 在唤醒后未能恢复。
- Firmware 发生崩溃或 WMI 超时。
- 网络接口 inactive 是驱动主动执行、系统网络栈行为，还是电源管理流程导致。
- `link-authorized` 之后 DHCP、路由和实际数据传输均已成功恢复。

日志中出现的 `wifip2pd` PM timeout、网络栈 `No network route` 等信息，不能直接认定为 QCA9377 驱动故障。

### 3.3 当前判断

**问题分类：睡眠/唤醒后的网络接口及运行状态恢复异常，根因未定。**

当前证据更适合将问题定位在系统唤醒、驱动 Runtime 恢复、网络接口生命周期及网络栈恢复之间的交界处。不能据此认定是某一个模块的确定性缺陷。

当前 Stage2 诊断环境记录为 Darwin 24.6.0、`RELEASE_X86_64`，并出现 `AppleIntelKBLGraphicsFramebuffer`。因此该轮记录属于 Intel 平台环境，不能作为 Apple Silicon / M1 平台验证结果。

## 4. 后续调查计划

恢复 M1-06 时，按以下顺序执行。

### 阶段 A：确认设备和驱动生命周期

检查：

- PCI 设备是否持续存在。
- `Ath10kPCIDevice` 是否持续 registered、matched、active。
- BAR 映射及 PCI 配置空间访问是否正常。
- `start()`、`stop()`、`free()` 是否被意外触发。
- `probeTarget()` 是否在唤醒后重复执行。
- 设备重新初始化是否与系统 PM 通知顺序一致。

目标：区分 PCI 设备消失、驱动实例重建和普通 Runtime 重启。

### 阶段 B：检查 Runtime 恢复流程

沿以下调用链检查：

`powerNotification()` → `requestPowerEvent()` → Power Event 状态处理 → `probeTarget()` → Firmware 初始化 → WMI 初始化 → IRQ 恢复 → 网络接口恢复。

重点核查：

- SystemSleep 与 SystemWake 的事件顺序。
- DeviceOff 与 DeviceOn 是否重复或遗漏。
- PM 状态未就绪时是否错误执行 MMIO。
- DMA quarantine 状态是否被正确处理。
- Firmware、WMI、HTT 和 CE 的恢复顺序。
- Runtime IRQ 是否真正启动，而不只是状态字段更新。

### 阶段 C：检查网络接口生命周期

重点检查：

- `enable()` / `disable()`。
- `networkLink(bool)`。
- `publishConnection()`。
- `setNetworkEnabled()`。
- `attachInterface()` / `detachInterface()`。
- 接口 active/inactive 状态变化与驱动内部状态是否一致。

目标：确认 en2 inactive 是谁触发的，以及接口重新 active 的必要条件是否全部满足。

### 阶段 D：补充统一时间线日志

后续版本增加或核对以下事件日志：

- `PM_WILL_SLEEP`
- `PM_HAS_POWERED_ON`
- `DEVICE_OFF_ENTER`
- `DEVICE_ON_ENTER`
- `DEVICE_ON_COMPLETE`
- `PROBE_ENTER`
- `FIRMWARE_READY`
- `WMI_READY`
- `IRQ_ENABLE`
- `IRQ_DISABLE`
- `NETWORK_ENABLE`
- `NETWORK_DISABLE`
- `NETWORK_LINK_UP`
- `NETWORK_LINK_DOWN`
- `INTERFACE_ATTACH`
- `INTERFACE_DETACH`

所有事件应使用统一时间基准，并记录设备状态、Runtime 状态和关键返回值。

### 阶段 E：重新执行睡眠/唤醒验证

恢复测试时至少采集：

1. 睡眠前接口、PCI、驱动和网络状态。
2. 睡眠通知及设备电源状态。
3. 唤醒通知及 PCI 恢复状态。
4. Firmware、WMI、HTT、CE、IRQ 恢复结果。
5. en2 接口状态变化。
6. DHCP/IP 和默认路由恢复情况。
7. 实际 TX/RX 计数器变化。
8. 唤醒后持续联网稳定性。

验收必须覆盖多次睡眠/唤醒循环，而不是只验证一次唤醒成功。

## 5. 恢复调查时的验收标准

| 编号 | 验收项目 | 通过条件 |
|---|---|---|
| A | PCI 设备 | 唤醒后设备持续可识别，无意外掉线 |
| B | 驱动生命周期 | 驱动无意外 stop/free 或重复初始化 |
| C | Firmware / WMI | Runtime 初始化完成，WMI 可正常工作 |
| D | IRQ | MSI Worker / IRQ 路径恢复，能够处理实际事件 |
| E | DMA / HTT | 无未处理的 DMA 所有权错误、同步错误或队列异常 |
| F | 网络接口 | en2 稳定 active，不再出现无法解释的 inactive |
| G | 网络连接 | 重新连接成功，DHCP/IP 和默认路由正常 |
| H | 数据通路 | 实际 TX/RX 计数持续增长 |
| I | 稳定性 | 多次睡眠/唤醒循环均通过 |

所有验收项目完成后，才可以将 M1-06 标记为通过。

## 6. 当前任务管理状态

**当前状态：挂起，不阻塞其他任务。**

挂起期间：

- 不修改睡眠/唤醒状态机。
- 不调整 PM 参数及 PCIe 电源策略。
- 不因本问题修改 DMA、IRQ 或网络接口代码。
- 保留已有日志和诊断材料。
- 优先推进 M1-05、P0 回归测试及连接数据通路验证。

恢复条件：

1. 其他优先级任务完成阶段性收尾。
2. 确认需要继续投入睡眠/唤醒专项调查。
3. 使用明确的源码版本重新执行阶段 A 至阶段 E。

**最终备注：本问题尚未解决，当前仅完成现象记录和初步定位。后续恢复调查时，应先复核原始日志和当前源码版本，避免将 Intel 平台诊断结果误用为 M1 平台结论。**
