# M1-05：PCI 原始 IRQ Handler 生命周期复核

日期：2026-12-30
基线：当前资料库 `Ath10kMac.zip` version 5（materialized 并核对 ZIP 内容）
状态：**风险确认；生产修复未实施；M1-05 保持 OPEN**

## 1. 本次核对范围

- `src/kext/Ath10kPCIDevice.cpp`：`interruptHandler()`、`prepareIRQParity()`、`teardownIRQParity()`。
- `src/runtime/Ath10kRuntime.cpp`：bootstrap raw handler 到 `IOFilterInterruptEventSource` 的交接。
- `src/runtime/Ath10kPower.cpp`：`quarantineRuntimeWithoutMMIO()`。
- `MacKernelSDK/Headers/IOKit/IOService.h`：`registerInterrupt()` / `unregisterInterrupt()` API 注释。

## 2. 已确认事实

1. 原始 handler 的 target 是 `Ath10kPCIDevice*`，handler 一进入就将 `target` 转为设备对象并访问成员；没有独立 callback context 或在途 lease。
2. `prepareIRQParity()` 在 MSI 注册后若校验失败，会直接调用 `unregisterInterrupt(msi)`，忽略返回值并清除 `_irqRegistered`。
3. `teardownIRQParity()` 对 `unregisterInterrupt()` 的返回值不作检查，随后无条件清除 `_irqRegistered`。
4. `quarantineRuntimeWithoutMMIO()` 同样忽略注销结果并清除 `_irqRegistered`。
5. Runtime IRQ handoff 路径会检查 `unregisterInterrupt()` 是否成功；但这并不能修复上述其他 teardown 分支，也没有证明 raw handler 的在途调用已退出。
6. 当前 SDK `IOService.h` 对 `unregisterInterrupt()` 只描述为移除先前注册的 handler，并列出无效 source 的返回码；没有说明调用返回时所有已进入 handler 均已退出，也没有说明注册时会 retain target。

## 3. 生命周期结论

不能把 `unregisterInterrupt() == kIOReturnSuccess` 当成 callback quiescence 屏障。仅在 handler 内对 `this` 做 `retain()` 也不充分：handler 必须先解引用 target 才能执行 retain，而 target 的存活恰是需要证明的前提。

建议采用独立的 `OSObject` callback context 作为 raw handler target：

- context 在注册前创建并由驱动持有明确引用；
- context 自己管理关闭 admission、在途 lease 计数和设备引用；
- handler 只先访问 context，再在 gate 内取得设备 lease；
- teardown 先关闭 admission、屏蔽硬件中断，再注销 handler；
- 不能仅凭注销成功释放 context，必须有经过目标 SDK/运行时验证的在途回调排空机制；
- 若平台 API 无法提供可靠的 handler drain，需采用独立于设备对象的长期存活 context/owner，并将其与设备资源释放彻底解耦。

## 4. 不能直接套用的做法

- 在当前 handler 中对 `this` 做原子计数：计数操作本身仍需先安全访问 `this`。
- 注销成功后立即释放 callback context：SDK 注释未承诺同步等待在途 handler。
- 注销失败仍清除 `_irqRegistered`：会丢失重试依据并可能误释放资源。
- 只置 `_dmaQuarantine`：它不保护 C++ 对象、callback context 或锁的生命周期。

## 5. 当前测试与边界

本次从资料库重新物化的 version 5 源码树，Python 全量回归为 **333/333 通过**。该包中 `teardownIRQParity()` 仍为 `void`，且上述三个路径仍有忽略 unregister 结果的问题。因此，前序对话中提及的 350 项回归及 IRQ handler self-retain 改动，并未出现在当前资料库 version 5 ZIP 中；本次没有把未实际存在的改动当作已提交。

尚未完成：独立 IRQ callback context 的生产实现、并发故障注入、目标 macOS SDK 编译、真实设备 stop/unload/rematch 验证。

M1-06 睡眠/唤醒任务继续挂起。
