#pragma once
#include "Ath10kDebug.hpp"
#include "Ath10kHTC.hpp"
#include "Ath10kRXRate.hpp"

#ifndef ATH10K_RUNTIME_IRQ
#define ATH10K_RUNTIME_IRQ 1
#endif
#ifndef ATH10K_RX_BATCH
#define ATH10K_RX_BATCH 1
#endif
#ifndef ATH10K_RX_RESERVE
#define ATH10K_RX_RESERVE 1
#endif
namespace Ath10k {
static constexpr UInt32 kRXReserveCapacity = 256, kRXReserveLowWater = 128, kRXReserveRefillBudget = 64;
static constexpr UInt32 kRXDeliveryBatchLimit = 64, kOutputQueueCapacity = 256;
struct Duration {
    UInt64 totalNS = 0, maxNS = 0;
    UInt32 count = 0;
    void add(UInt64 ns)
    {
        totalNS += ns;
        if (ns > maxNS)
            maxNS = ns;
        ++count;
    }
};
struct PerformanceState {
    // Reserve counters are protected by the reserve lock; all other counters
    // belong to the controller's shared work-loop gate.
    UInt32 reserveRefills = 0, reserveFailures = 0, reserveHits = 0, reserveMisses = 0;
    UInt32 rxFlushes = 0, rxFlushMax = 0, rxDirect = 0, rxAssembly = 0, txWakeups = 0;
#if ATH10K_PERF_COUNTERS
    // R09-D 侦测计数：只在 debug 构建存在，仅用于采样判断，不参与任何状态决策。
    UInt32 serviceTxCalls = 0, ceSnapshots = 0, ceDoorbells = 0, ceDoorbellMismatches = 0;
    // P1-02：TX 热路径每包 MMIO 明细。dataTxIndexReads 每个快路径包 +2，
    // dataTxSnapshotReads 每个结构复验包 +1，doorbell 写/读回各 +1，
    // 结合 dataTxSubmits 可算出每包平均 MMIO 读写次数。
    UInt32 dataTxSubmits = 0, dataTxIndexReads = 0, dataTxSnapshotReads = 0;
    UInt32 dataTxDoorbellWrites = 0, dataTxDoorbellReads = 0;
    UInt32 rxRefillBuffers = 0, rxRefillSyncFrames = 0;
    UInt64 rxRefillClearBytes = 0;
    // P1-07：RX copy/sync 成本明细。copy 按阶段拆分——assembly（多 buffer
    // 链接拼装）、frame（appendRXBatch 逐帧复制）与 mbuf（交付拷贝），乱序
    // 保存的复制在 RXReorder::copiedBytes。sync 拆分 payload（2 KiB Buffer）、
    // RX ring 与 write index。全部为诊断计数，不参与状态决策。
    UInt32 rxAssemblyCopyCalls = 0, rxFrameCopies = 0, rxMbufCopies = 0;
    UInt32 rxPayloadSyncs = 0, rxRingSyncs = 0, rxIndexSyncs = 0;
    UInt64 rxAssemblyCopyBytes = 0, rxFrameCopyBytes = 0, rxMbufCopyBytes = 0;
    UInt64 rxPayloadSyncBytes = 0;
#endif
    Duration worker {}, rx {}, delivery {};
    RXRateState rate {};
};
UInt64 uptimeNS();
} // namespace Ath10k
