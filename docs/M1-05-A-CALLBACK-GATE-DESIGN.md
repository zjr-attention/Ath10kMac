# M1-05-A：Callback Lifetime Gate 设计与源码复核

日期：2026-12-30  
基线：资料库 `Ath10kMac.zip` version 4  
状态：设计收敛；生产代码未修改；M1-05 未关闭

## 1. 本轮源码复核范围

复核文件：

- `src/runtime/Ath10kRuntime.cpp`
- `src/runtime/Ath10kRXReserveRuntime.hpp`
- `src/kext/Ath10kPCIDevice.cpp`
- `src/kext/Ath10kPCIDevice.hpp`

复核确认：RX Reserve Timer 的 EventSource owner 是独立 `Ath10kRXReserveTimerContext`，但其 `device` 成员仍是非拥有裸指针。WMI Timer 和 Runtime IRQ EventSource 的 owner 仍直接是 `Ath10kPCIDevice`。

因此当前不是一个统一的 callback owner，而是至少三个不同回调入口：

1. WMI Timer：owner 为 `Ath10kPCIDevice`，回调进入 `wmiTimerFired()`。
2. Runtime IRQ：EventSource owner 为 `Ath10kPCIDevice`，回调进入 IRQ filter/action。
3. RX Reserve Timer：owner 为 `Ath10kRXReserveTimerContext`，随后读取 `context->device` 并进入设备成员函数。

WMI WorkLoop 与 RX Reserve WorkLoop 独立。任一 WorkLoop 的 barrier 不能替代另一 WorkLoop 的 drain。

## 2. 本轮新增确认的失败传播缺口

### 2.1 WMI teardown

`releaseWMIRuntime()` 调用 WMI WorkLoop `runAction(controlWMIRuntime, ...)` 后未检查返回值，仍继续取消/移除/释放 WMI Timer、IRQ EventSource、锁和 WorkLoop。

### 2.2 RX Reserve teardown

`releaseRXReserve()` 在 `pauseRXReserve()` 失败时返回，但函数返回类型为 `void`。`stop()` / `free()` 无法区分 Reserve 已释放与仍保留资源。

### 2.3 Runtime stop 内部

`endWMIRuntime()` 在 WMI WorkLoop 上调用 `pauseRXReserve()`，但未检查其结果。该调用涉及另一个 WorkLoop 的同步操作，失败状态目前没有被提升为统一 teardown 状态。

### 2.4 对象生命周期

`stop()` / `free()` 在调用 `releaseWMIRuntime()` 和 `releaseRXReserve()` 后仍继续后续 teardown。若任何 callback drain 失败，当前代码没有统一的“禁止释放依赖资源”决策。

## 3. Callback Lifetime Gate 必须满足的语义

Gate 必须独立于 `Ath10kPCIDevice` 的内嵌存储，且其生命周期不能依赖设备对象仍然存活。不能先从裸指针读取设备，再对设备执行 `retain()`；这不能关闭读取与 retain 之间的竞态。

建议的最小语义：

- `closeAdmission()`：原子地禁止新的 callback 取得设备访问许可。
- `tryEnter()`：仅在 admission 开放时取得一个 callback lease；成功后 lease 必须保证设备访问对象在整个 callback 期间有效。
- `leave()`：释放 lease，并唤醒等待者。
- `waitForZero()`：等待所有已取得 lease 的 callback 退出。
- `isQuiescent()`：仅在 admission 已关闭且活动 lease 数为零时成立。

Gate 的 owner/anchor 必须由独立引用计数对象持有；EventSource 的 owner 生命周期必须通过明确的 IOKit retain/release 规则保证。不得假设 EventSource 自动 retain owner，除非 SDK 契约明确保证。

## 4. Teardown 顺序要求

1. 将设备生命周期状态切换为 `Quiescing`，禁止新的数据路径操作。
2. 分别关闭 WMI Timer、Runtime IRQ、RX Reserve Timer 的 callback admission。
3. 分别在各自 WorkLoop 上执行 barrier/drain；记录每个结果，不合并为单个布尔值。
4. 等待各 Gate 的 active lease 归零。
5. 只有所有 callback 域均 quiescent 后，才移除并释放 EventSource、Timer、Gate owner 和锁。
6. 随后停止 DMA 消费者并验证硬件 quiesce；只有 DMA 安全条件满足才释放 DMA。
7. 最后解除 BAR 映射和 PCI 资源。

若 drain 或 lease 等待失败：

- 不得释放 callback owner、EventSource、Gate、锁、DMA 或 BAR 等仍可能被访问的资源。
- 必须将 teardown 状态保留为 `Quarantined`，并禁止 rematch/reprobe。
- `free()` 路径不能简单 `return` 来假装对象销毁被取消；必须依赖独立 owner/anchor 的真实引用关系阻止 callback 使用已销毁对象。
- 若 IOKit 生命周期无法保证设备对象被保留，则必须将 callback 从设备对象中彻底解耦，不能靠裸指针补丁解决。

## 5. 实施前必须解决的 IOKit 问题

- 确认 `IOTimerEventSource::timerEventSource()` 对 owner 的 retain 语义；不能根据 `OSObject*` 参数推断其拥有关系。
- 确认 `IOWorkLoop::runAction()` 的失败条件及其返回时对已排队 action 的保证。
- 确认 EventSource `disable()`、`removeEventSource()`、`release()` 对正在执行 callback 的同步保证。
- 确认 stop 后 provider 解绑与对象引用计数的实际顺序。
- 在目标 macOS SDK 下编译验证所有 OSObject 子类、锁和事件源操作。

这些契约未核实前，不应将 retain/release 或锁封装直接合入生产路径。

## 6. 本轮测试

从 version 4 源码包解压后运行：

```sh
python3 -m unittest discover -s tests -p 'test_*.py'
```

结果：333 tests passed。O0 最大测量栈帧 1312 bytes；O2 最大测量栈帧 1024 bytes。

该结果是 Python 回归，不是 macOS Kext SDK 构建，也不是 IOKit callback 并发/失败注入验证。

## 7. 验收矩阵

- [ ] WMI Timer callback 执行中触发 stop/free。
- [ ] Runtime IRQ filter/action 与 teardown 并发。
- [ ] RX Reserve callback 执行中触发 stop/free。
- [ ] WMI WorkLoop barrier 失败。
- [ ] RX Reserve WorkLoop barrier 失败。
- [ ] 任一 drain 失败后验证 callback owner、EventSource、锁、DMA、BAR 均未提前释放。
- [ ] drain 重试成功后完成资源释放。
- [ ] 部分初始化失败、重复 stop、重复 free、reprobe/rematch。
- [ ] 目标 macOS SDK Kext 编译。
- [ ] 真实设备反复 start/stop 与网络数据路径压力测试。

## 8. 结论

本轮将 Callback Gate 的语义和 teardown 依赖关系具体化，并新增确认 `endWMIRuntime()` 忽略 RX Reserve drain 结果这一处缺口。生产 C++ 未修改。M1-05 仍未关闭；M1-06 继续挂起。
