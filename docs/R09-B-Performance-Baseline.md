# Ath10kMac R09-B 性能基线报告

- 审核对象：`Ath10kMac.zip`
- ZIP SHA-256：`75801a8b4adf0c56be3f824004051ab931f11d4bcbe0702596c534810b7b0f91`
- 归档条目：3,342
- ZIP 完整性：通过（`ZipFile.testzip()` 无损坏条目）
- 审核环境：Linux x86_64 / GCC 14.2 / Python 3.13
- 审核方式：静态源码计数、项目回归测试；未连接目标 Mac/无线网卡
- 本轮原则：不修改生产源码，不把静态估算写成实测性能

## 1. 基线结论

R09-B 当前能建立的是**代码路径和回归测试基线**，不是硬件吞吐基线。以下指标必须在目标 Mac 上测量后才能填写：RX/TX Mbps、PPS、CPU 占用、P50/P95/P99 延迟、实际 MMIO 频率、IRQ 频率、DMA 分配频率。

## 2. 自动化测试

| 测试 | 结果 | 说明 |
|---|---|---|
| ZIP 完整性 | PASS | 3,342 个归档条目，无损坏 |
| pytest | PASS | 342 passed，26 subtests passed，12.42 s |
| unittest | PASS | 314 tests，14.24 s |
| `test-user-access.py` | PASS | 独立执行通过 |
| 完整 `scripts/run-tests.sh` | INCOMPLETE | 前段通过；在后续长序列/编译阶段被执行时限终止，未取得完整结束状态 |
| macOS KEXT 原生构建 | NOT RUN | 当前环境为 Linux，无 `xcrun`/macOS SDK |
| 真实硬件网络压测 | NOT RUN | 当前环境无目标 Mac 和 QCA 网卡 |

注意：第一次完整脚本执行出现 ASan runtime link-order 报错；设置 `ASAN_OPTIONS=detect_leaks=0:verify_asan_link_order=0` 后，脚本通过 Python unittest 阶段及若干 host C++ 测试，但整体仍超过执行时限。不能把该状态记为全套通过或源码失败。

## 3. 静态热点基线（源码可证）

| ID | 路径/位置 | 源码可证行为 | 当前基线 | 备注 |
|---|---|---|---|---|
| B-01 | `src/kext/Ath10kPCIDevice.cpp:2912,2921` | 每次 `serviceHTTRxOne()` 清零整个 `_rxServiceScratch` 和 `_rxServiceData` | 每个 MPDU 触发 | Scratch 为固定大小结构；需确认字段是否均需清零 |
| B-02 | `src/kext/Ath10kRX.hpp:120-135` | `beginTransaction()` 和 `cancelTransaction()` 都对 `pendingEntry` 调用 `clearEntry()`；后者清零整个 Entry | 每次事务至少两次清理调用 | Entry inactive 时是否可跳过，需先证明不变量 |
| B-03 | `src/kext/Ath10kPCIDevice.cpp:3096-3107` | `_httRecycled[id]` 未分配时在 RX refill 热路径分配；随后清零 2 KiB 并 syncForDevice | 每个首次触达的 buffer 一次 lazy allocation；每次 refill 清零 2 KiB | 单次 `serviceHTTRxOne()` 的 logical buffer 上限由 `kServiceBuffers=256` 限制，不是 1023 |
| B-04 | `src/network/ethernet/Ath10kNetwork.cpp:2078-2081` | TX 提交前读取并校验 CE4 完整 Snapshot | 每包一次完整 Snapshot | `readCESnapshot()` 定义于 `Ath10kCE.hpp` |
| B-05 | `src/network/ethernet/Ath10kNetwork.cpp:2128-2144` | 每包 CE4 Doorbell 写入后 Readback；Readback 异常只计数/告警，不回滚 | 每包一次 write + 一次 readback | 只有 write 未获授权才回滚 descriptor ownership |
| B-06 | `src/network/ethernet/Ath10kNetwork.cpp:2151-2198` | TX pending 时 `serviceDataTX()` 读取 CE4 Snapshot | 每次调用一次 | 调用点在 `Ath10kNetwork.cpp:954` 和 `Ath10kPCIDevice.cpp:1262`；需以真实 worker 轨迹确认是否同一 pass 两次都执行 |
| B-07 | `src/kext/Ath10kPCIDevice.cpp:1870` / `2367` | CE1/CE2 repost 路径读取 CE Snapshot | 每次 repost 一次 | 具体每消息调用频率需硬件计数 |
| B-08 | `src/kext/Ath10kPCIDevice.cpp:1376` | Timer 周期依状态为 1/10/100 ms | 状态驱动 | Connected 且 IRQ 未 armed 时 1 ms；pending 时 1 ms；sleep 100 ms；否则 10 ms |
| B-09 | `src/kext/Ath10kRxSetup.hpp:16` / `Ath10kPCIDevice.cpp:2863` | RX 单次 service budget 为 64 MPDUs | 64 MPDUs/pass | `Ath10kHTTRxBudgetHits` 可观察预算命中 |
| B-10 | `src/kext/Ath10kRX.hpp:489,596` | Reorder batch 释放/清理时 wipe 整个 RXBatch | 仅发生于 reorder-held batch 被释放/清理时 | 不是每个普通 in-order MPDU 都发生；使用 `Ath10kRxReorderQueued/Held` 判断实际频度 |
| B-11 | `src/kext/Ath10kConnection.hpp:445-470` | `wipeConnectionSecrets()` 清除特定密钥/EAPOL 字段并重置状态 | 断连/终止路径 | 不会逐字节清零整个 ConnectionState；旧审核文档对此描述不准确 |

## 4. 目标 Mac 需要采集的指标

每轮测试记录以下字段；每种场景至少重复 3 次，报告中使用中位数并保留原始记录。

- 设备/系统：Mac 型号、CPU、RAM、macOS build、QCA PCI ID/subsystem、固件 profile、驱动版本。
- 网络：AP 型号、频段、信道、带宽、加密方式、信号强度、客户端到 AP 距离。
- 流量：iperf3 TCP 单向 RX、单向 TX、双向；UDP 固定速率丢包；空闲和负载 ping。
- 系统：CPU 总占用、kernel 占用、温度/频率（如可取得）。
- 驱动计数器：`Ath10kDataRxPackets/Bytes`、`Ath10kDataTxPackets/Bytes`、`Ath10kHTTRxBudgetHits`、`Ath10kRuntimeWorkerCount/TotalNS/MaxNS`、`Ath10kDataTxLatencyTotalMs/MaxMs`、`Ath10kRxDeliveryTotalNS/MaxNS`、`Ath10kRuntimeIRQWorkers/Reschedules`、`Ath10kWMIRuntimePollCount/PollIntervalMs`、`Ath10kRxReserveAvailable/Hits/Misses/Refills/Failures`、`Ath10kRxReorderQueued/Held/Released`。

### 建议测试矩阵

1. 空闲 5 分钟（基线 CPU/轮询/定时器）。
2. RX-only 60 秒，重复 3 次。
3. TX-only 60 秒，重复 3 次。
4. 双向 TCP 60 秒，重复 3 次。
5. UDP 从低速逐级增加到稳定上限，观察丢包和预算命中。
6. 同时运行 ping，记录空载与满载 P50/P95/P99。
7. 断开/重连 10 次；睡眠/唤醒 5 次（验证没有功能回归）。

## 5. R09-C 优化准入条件

在取得硬件基线前，不修改以下行为：
- DMA ownership 转移、`syncForDevice/FromDevice`、ring commit 顺序。
- CE Doorbell 写入被拒绝时的 rollback 语义。
- RX defrag/reorder 对敏感数据的安全清理。
- IRQ mask/ack/unmask 顺序和 deferred work 状态机。

允许进入 R09-C 的第一批低风险候选：
1. 在确认 `pendingEntry` inactive 时始终已清零的状态不变量后，避免重复清理 inactive entry；补充单元测试。
2. 将 `_rxServiceScratch` 的初始化改为按本次实际使用元素/字段清零；保留所有失败路径初始化保证。
3. TX CE 静态寄存器配置缓存方案先做设计和测试，不直接删减运行时校验。
4. 为 Snapshot、MMIO、清零、DMA 分配增加可开关的计数/采样诊断，先测频率，再做批量化。

## 6. 当前结论

R09-B 已建立静态调用路径基线和 Python 测试基线。实际性能数值仍为空，原因是当前审核环境没有目标 macOS 硬件。R09-C 可以先做不改变 DMA/IRQ/ownership 语义的微小优化，但涉及 CE 快照删减、doorbell readback、DMA 缓冲区清零或 IRQ 调度的修改，必须等待硬件基线和专项回归。
