# M1-05：IRQ / WorkLoop / WMI Timer / RX Reserve Teardown 审计

日期：2026-12-30  
基线：资料库 `Ath10kMac.zip`（version 1）  
状态：**源码审计完成；安全修复未关闭；不得标记为 teardown-safe**

## 1. 本轮结论

本轮检查了 `src/kext/Ath10kPCIDevice.cpp`、`src/kext/Ath10kPCIDevice.hpp`、`src/runtime/Ath10kRuntime.cpp`、`src/runtime/Ath10kRXReserveRuntime.hpp` 及相关测试。

Python 回归：`python3 -m unittest discover -s tests -p 'test_*.py'`，333 项通过；脚本报告 O0 最大测量栈帧 1312 bytes、O2 1024 bytes。该结果只说明 Python/源码契约及其调用的宿主测试通过，不等于 macOS Kext 构建、IOKit 并发语义或真实硬件 teardown 已验证。

## 2. 已确认的代码事实

### 2.1 WMI Runtime

`Ath10kPCIDevice::releaseWMIRuntime()` 当前返回 `void`。它调用 `_wmiWorkLoop->runAction(controlWMIRuntime, ...)` 后未检查 `IOReturn`，随后继续取消/禁用并移除 Timer、停止并移除 Runtime IRQ EventSource、释放 IRQ Lock、Wake Lock 和 WorkLoop。

`stop()` 与 `free()` 均调用该函数，但没有可供上层判断 WMI drain 是否成功的结果。

### 2.2 RX Reserve

`Ath10kRXReserveRuntime::drain()` 使用 WorkLoop `runAction(barrierAction, ...)` 作为串行化屏障；失败时返回 false，成功后停止 Timer 并标记 `_drained`。

`Ath10kPCIDevice::releaseRXReserve()` 当前返回 `void`。它在 `pauseRXReserve()` 失败时提前返回，因此保留 Runtime handles；但调用方无法获知失败。`stop()` / `free()` 随后仍继续 DMA、BAR、PCI 及对象清理。

### 2.3 Timer Context

`Ath10kRXReserveTimerContext` 是独立 `OSObject`，但其中 `device` 是非拥有裸指针。Timer callback 从该指针取得 `Ath10kPCIDevice*` 后调用设备成员函数。现有注释依赖“成功 WorkLoop drain 后清空指针”的生命周期假设。若 drain 失败，不能证明后续设备对象销毁仍安全。

### 2.4 DMA / BAR

`stop()` / `free()` 的 DMA 释放主要由 `preparePowerTeardown()` 的 `releaseDMA` 决定；但该结果并不汇总 WMI WorkLoop 与 RX Reserve drain 的成功状态。BAR detach/unmap 与 PCI close 仍会继续执行。即使 DMA mapping 被 quarantine 保留，也不能自动保护设备对象、回调上下文、锁和 EventSource 的生命周期。

## 3. 风险判定

| 项目 | 判定 | 理由 |
|---|---|---|
| WMI WorkLoop barrier 失败传播 | 未满足 | 返回值被忽略 |
| RX Reserve barrier 失败传播 | 未满足 | 局部保留资源，但上层无失败结果 |
| Timer Context 对设备指针的生命周期 | 未证明安全 | 非拥有裸指针，依赖 drain 成功 |
| stop/free 统一 teardown 决策 | 未满足 | 两条路径未消费上述 drain 结果 |
| DMA quarantine | 部分保护 | 保护 DMA 所有权，不等价于 callback/object lifetime gate |
| IRQ disarm/remove | 正常路径有序 | 失败路径及移除语义仍需目标 SDK/运行时验证 |

这些是源码层面的风险判断，不是已复现的 use-after-free 或硬件故障报告。

## 4. 为什么本轮不直接提交表面修复

简单地把 `releaseWMIRuntime()` / `releaseRXReserve()` 改成 `bool`，并在失败时从 `stop()` 返回，不能解决 `free()`：IOKit 最终仍需完成对象销毁。若回调仍可能访问设备对象，仅保留对象成员资源并不足以延长对象本身的生命周期。

同样，单纯将 Timer Context 的 `device` 置空不能撤销已进入 callback 并已读取旧指针的执行路径。必须先建立可证明的 callback lifetime gate，或采用由独立 owner 管理且能在 teardown 失败时安全存活的回调上下文；还必须定义无法 drain 时 IOKit provider/对象引用如何被安全保留，以及何时允许重试/释放。

在未验证 `IOWorkLoop::runAction`、`removeEventSource`、`IOService::stop/free` 的目标 macOS SDK 契约前，贸然改动可能把“未确认释放”变成真实 UAF。因此本轮没有修改生产 C++ 源码。

## 5. 完成修复前必须满足的验收条件

1. WMI 与 RX Reserve 的 drain 结果进入同一个 teardown coordinator，且所有失败都可观测。
2. Timer callback 在取得设备访问权前必须成功获取生命周期 lease；teardown 关闭 gate 后禁止新 lease，并等待已取得 lease 全部退出。
3. WorkLoop barrier 失败时，callback owner、Timer、EventSource、锁、WorkLoop、设备对象引用关系有明确保留策略；不得释放仍可能被访问的资源。
4. `stop()` 与 `free()` 使用一致的状态机；不能假设 `stop()` 一定成功后 `free()` 就安全。
5. DMA、RX packet reserve、BAR、PCI provider 的释放必须依赖消费者退出与硬件 quiesce 的独立证明。
6. 故障注入覆盖 WMI barrier fail、RX barrier fail、callback in-flight、stop/free 交错、重试、重复 stop/free、部分初始化失败。
7. 在目标 macOS SDK 上完成 Kext 编译；在真实设备上验证 stop/unload/rematch 与多轮运行；ASan/UBSan 宿主测试只能作为补充。

## 6. 当前状态

- M1-05 源码审计：完成。
- M1-05 teardown 安全修复：未完成，不得关闭。
- 本轮 Python 回归：333/333 通过。
- macOS Kext 构建与真实设备 teardown：未验证。
- M1-02 / M1-04：保持当前源码基线，不在本轮改动。
- M1-06 睡眠/唤醒：继续挂起。

## 7. 后续执行顺序

1. 对照项目实际部署的 macOS SDK，核实 IOWorkLoop barrier、removeEventSource、Timer disable/cancel 与 IOService stop/free 的契约。
2. 设计独立 callback owner/lifetime lease，先用宿主模型测试状态机与引用计数，不先接入硬件资源释放。
3. 将 WMI 与 RX Reserve 纳入统一 teardown coordinator。
4. 添加上述失败注入，再运行完整 C++ 与 Python 回归。
5. 通过目标 SDK 编译和硬件卸载/重匹配测试后，才允许把 M1-05 标记完成。

## 2026-12-30 follow-up: bootstrap IRQ ownership is still not teardown-safe

A fresh inspection of the Library `Ath10kMac.zip` v5 source snapshot and the active work tree found that the raw PCI IRQ path still has unchecked teardown results. This supersedes any interim progress notes that may describe an IRQ callback-context implementation: that implementation is not present in this source snapshot.

Concrete findings in `src/kext/Ath10kPCIDevice.cpp` and `src/runtime/Ath10kPower.cpp`:

- `interruptHandler()` receives `this` as the provider's raw `target`, casts it to `Ath10kPCIDevice`, then dereferences device members (`_irqObservedCount`, `_runtimeActive`, `_regs`, `_runtimeLastCE1Read`). There is no independent callback context or lifetime lease.
- `prepareIRQParity()` resets `_irqRegistered` at entry, even though a prior registration must first be proven removed. On the MSI validation-failure path it ignores `unregisterInterrupt()` and clears `_irqRegistered` unconditionally.
- `teardownIRQParity()` returns `void`, ignores `unregisterInterrupt()` status, and clears `_irqRegistered` regardless of whether the provider removed the handler.
- `quarantineRuntimeWithoutMMIO()` likewise ignores `unregisterInterrupt()` status and clears registration state.
- `startRuntimeCEIRQ()` does check the return from unregister during bootstrap-to-runtime handoff, but the callback target remains the device object and there is no documented in-flight drain contract.
- `restorePCIeBringupParity()` reports restoration based on the now-untrustworthy `_irqRegistered` flag.

The bundled `IOService.h` documents `unregisterInterrupt()` as removing the handler and lists `kIOReturnNoInterrupt` for an invalid source. It does not document a completion barrier for handlers already executing, nor a target-retain guarantee. Therefore neither successful unregister nor `this->retain()` performed inside the handler can, from the available contract, establish safe object lifetime.

### Required architecture before M1-05 can close

Use a separately allocated IRQ callback context that contains no device pointer and is safe to access independently of `Ath10kPCIDevice`. The primary interrupt handler must not dereference the device object. Any deferred work that needs the device must acquire a lifetime lease through a separately synchronized owner before dereferencing it. The owner must have a provable lifetime across provider unregister and all in-flight callbacks; if the target SDK cannot provide a drain guarantee, the design must explicitly retain/leak the small callback context or use another provider-supported lifetime primitive rather than freeing memory still reachable by an interrupt.

All IRQ teardown call sites must preserve registration state on unregister failure and propagate failure to the common teardown coordinator. `prepareIRQParity()` must refuse re-entry while a prior registration or teardown is unresolved. Runtime handoff, PM quarantine, normal stop, partial-start rollback, and final free must use the same ownership state machine.

### Evidence and status

- Re-ran `python3 -m unittest discover -s tests -p 'test_*.py'`: **333 tests passed**.
- This is host regression evidence only; it does not validate interrupt delivery races or Kext ABI/runtime behavior.
- No macOS Kext build was performed in this Linux environment.
- No device-side unload/rematch or repeated stop/free test was performed.
- **M1-05 remains OPEN. Do not deploy this snapshot as a teardown fix and do not mark the milestone complete.**

## 2026-12-30 IRQ teardown hardening (deployment gate remains open)

Production changes in this revision:
- `teardownIRQParity()` now returns a status and preserves `_irqRegistered` when `disableInterrupt()` or `unregisterInterrupt()` fails; failure sets DMA quarantine.
- MSI-to-INTx fallback stops if rollback unregister fails, rather than registering a second handler while the first may remain attached.
- PM quarantine preserves the IRQ registration identity on unregister failure so later teardown can retry.
- `restorePCIeBringupParity()` includes the IRQ teardown result in its restored status.
- IRQ host test injects unregister failure and verifies state retention plus successful retry.

Validation:
- Python unittest discovery: 333 passed.
- IRQ fallback production-method host test: passed under ASan/UBSan, including unregister-failure retry.
- `scripts/run-tests.sh`: Python and early C++ stages passed; the run was terminated by the execution timeout during the later C++ suite. This is not a full-suite pass.
- `scripts/build-kext.sh debug`: blocked because this Linux build environment has no `xcrun`/Apple Kext toolchain. No Kext binary was produced.

Remaining deployment blockers: macOS Kext build and target-machine stop/free/rematch verification; the provider API's in-flight interrupt-handler quiescence semantics are not established by the vendored headers. Do not treat this source snapshot as a deployable Kext.

## 2026-12-30 follow-up: prevent IRQ prepare from overwriting unresolved ownership

A further source-level defect was found in `prepareIRQParity()`: its entry reset `_irqRegistered`, `_irqIndex`, and the IRQ state before proving that the previous provider registration had been removed. A repeated prepare could therefore erase the only retry identity for a still-installed handler. The production method now refuses preparation while `_irqRegistered` or `_intxConfigChanged` is still set, sets DMA quarantine, and leaves the original registration identity untouched. The host fixture exercises repeated prepare and verifies that no duplicate registration occurs and teardown can still remove the original handler.

Validation in this follow-up:
- `python3 -m unittest discover -s tests -p 'test_*.py'`: 333 passed.
- `tests/test_irq_fallback.cpp` compiled and passed with ASan/UBSan using the host IOKit type shim.

This closes the state-overwrite defect only. It does not establish the provider's in-flight handler completion semantics and does not add an independent callback context. M1-05 remains open and the source is not deployment-approved.

## 2026-12-30 follow-up: WMI teardown return values are not propagated

A direct re-read of the active production implementation found that the WMI teardown path still treats synchronous WorkLoop operations as infallible:

- `releaseWMIRuntime()` ignores the result of `_wmiWorkLoop->runAction(controlWMIRuntime, ...)`.
- It ignores both `removeEventSource(_wmiTimer)` and `removeEventSource(_runtimeIRQ)` results, then clears attachment flags and releases the event source objects regardless.
- `stop()` and `free()` call `releaseWMIRuntime()` and `releaseRXReserve()` as fire-and-forget `void` methods. They continue into BAR detachment/unmapping, PCI close, and object teardown without a teardown-success result.
- `releaseRXReserve()` can return early when `beginRelease()` or `pauseRXReserve()` fails, but its `void` signature gives its callers no way to distinguish successful release from retained resources.

The vendored `IOWorkLoop.h` provides useful, specific contracts: `runAction()` returns the action's IOReturn; `removeEventSource()` is synchronous with WorkLoop acknowledgement and releases the event source before returning on successful removal; it returns `kIOReturnBadArgument` when the source cannot be found. Those contracts make checking the return values mandatory. They do not justify treating a failed removal as if the source had been detached.

No speculative code change was made here: merely changing these methods to `bool` is insufficient unless `stop()` and `free()` share a valid object-lifetime strategy for the failure path. In particular, returning early from `free()` without calling `super::free()` violates the OSObject destruction contract, while continuing normal destruction after a failed callback drain risks use-after-free. The next implementation unit must therefore introduce a single teardown state machine and a proven hold/ownership policy before wiring the status through final destruction.

### Current verified boundary

- The `IOWorkLoop` header contract is stronger than the raw PCI interrupt-provider contract: successful WorkLoop removal is documented as synchronous, but the raw `IOService::unregisterInterrupt()` contract still does not establish an in-flight callback completion barrier.
- The active WMI and RX Reserve release APIs do not propagate failure to `stop()` / `free()`.
- This is a source-audit finding, not a completed fix. M1-05 remains OPEN and this source must not be deployed as a teardown correction.


## 2026-12-30 follow-up: final-free contract constrains the hold strategy

The bundled `IOService.h` / `OSObject.h` headers were checked directly. The `IOService::free()` documentation explicitly says that `free` must not fail, all resources must be deallocated/released on completion, the superclass implementation performs the C++ delete, and `super::free()` must be called last. The `IOService::stop()` documentation places stop before client detachment/destruction.

Consequences for the implementation plan:

- A `return` from `Ath10kPCIDevice::free()` after failed WorkLoop/IRQ drain is not an acceptable safety mechanism; it violates the documented free contract and leaks an object at a terminal destruction point without a valid ownership protocol.
- A teardown hold, if used, must be acquired while the object is still alive (normally during `stop()` or an earlier coordinator transition), and it must have a defined release condition. It must not be acquired by resurrecting the object from `free()`.
- The hold cannot be released merely because `_dmaQuarantine` is false. CPU callback completion, WorkLoop event-source detachment, DMA quiescence, and provider closure are distinct conditions and need distinct evidence.
- If teardown cannot be proven safe, the design must prevent entry into final destruction by retaining a valid owner/reference before that point, and must define what event or retry can eventually release it. A permanent hold is a fail-safe containment policy only if its provider/driver lifecycle consequences are explicit; it is not a completed teardown.

This is a design constraint, not an implementation claim. No `free()` early-return workaround was introduced. M1-05 remains OPEN.


## 2026-12-30 follow-up: raw PCI IRQ callback no longer dereferences device

Production change in this revision:
- `interruptHandler()` now receives an independent `Ath10kIRQCallbackContext` rather than `Ath10kPCIDevice*`. The context contains only an atomic diagnostic counter; the primary raw callback does not dereference the device, BAR mapping, locks, or deferred-work owner.
- The context is allocated before the first raw IRQ registration and reused for subsequent prepare attempts. The provider registration target is this context for both MSI and INTx.
- Because the vendored `IOService::unregisterInterrupt()` contract still does not document completion of callbacks already in flight, a context that has ever been successfully registered is intentionally not released during device `free()`. It contains no device pointer, so a late callback cannot access a destroyed device. This is a bounded per-device-instance allocation leak, not a claim that provider callback draining has been proven.
- Raw callback counts are reported alongside the runtime event-source counter using an atomic read.

Validation:
- Python unittest discovery: 333/333 passed.
- `tests/test_irq_fallback.cpp`: passed with AddressSanitizer and UndefinedBehaviorSanitizer.
- `scripts/build-kext.sh debug`: payload preparation succeeded; compilation is blocked because this Linux environment has no `xcrun` / Apple Kext toolchain. No Kext binary was produced.

Remaining boundary:
- This change removes the raw callback's direct device-object UAF path; it does not complete the WMI/RX Reserve/stop/free teardown coordinator.
- Runtime `IOFilterInterruptEventSource` still uses the device as owner; its safety depends on successful synchronous WorkLoop event-source removal, which must be propagated through the common teardown decision.
- M1-05 remains OPEN and this source is not deployment-approved.

## 2026-12-30: teardown failure propagation implementation

Latest source changes:

- `releaseWMIRuntime()` and `releaseRXReserve()` now return status and callers can prevent later destruction when drain/removal fails.
- WMI WorkLoop gate, WMI timer removal, Runtime IRQ event-source removal, and RX Reserve timer removal are checked. Event-source owner, lock, and WorkLoop handles remain allocated when removal fails.
- `stop()` now retains the service and returns before BAR unmap, PCI close, DMA release, and rematch if DMA isolation or either asynchronous runtime drain is unverified. The self-retain is a terminal quarantine for that instance, not an automatic retry; it intentionally prevents `free()` from running against a live callback owner.
- RX Reserve partial-prepare rollback now reports cleanup failure as DMA quarantine rather than silently continuing.

Regression: Python 334/334; focused production C++ ASan/UBSan tests passed for RX Reserve Runtime (including injected event-source removal failure), Runtime IRQ, DMA policy, RX rate, IRQ fallback, target-init IRQ, PLL, PLL memory, and WMI Runtime. Full C++ regression script timed out before completion. Native Kext build cannot run in this Linux environment (`xcrun` absent). M1-05 is therefore not deployment-ready.
