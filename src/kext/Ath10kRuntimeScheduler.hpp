#pragma once
#include <IOKit/IOTypes.h>

// P1-04：Runtime 服务工作的“时间预算 + 按类配额”。
//
// IRQ action 与 Timer 共用同一个 WorkLoop。旧实现只用固定包预算约束 RX
// （kHTTRxBudget = 64），但单包成本随聚合、解密、重组负载变化，固定条数
// 既不保证单轮服务时长有界，也不保证 WMI / TX completion 与 RX 之间公平。
//
// 这里同时约束：
//   1) 每轮总时长上限（ATH10K_RUNTIME_SERVICE_BUDGET_US）；
//   2) 每类条目上限（WMI / RX / TX completion）；
//   3) 每类累计时间片（权重 1:2:1，RFC 式加权轮转的简化实现）：前一类
//      提前完成的时间可以被后一类使用，但任何一类都不能独占整轮预算。
//
// 处理顺序保持不变（WMI → RX → TX），因为 WMI 事件会推进 RX setup 状态机；
// 公平性由“时间片上限”保证：任一类达到自己的累计上限就必须让出，剩余工作
// 交给 1 ms 的续调度，禁止无界 while(pending) 循环。

namespace Ath10k {

#ifndef ATH10K_RUNTIME_SERVICE_BUDGET_US
#define ATH10K_RUNTIME_SERVICE_BUDGET_US 3000
#endif
static_assert(ATH10K_RUNTIME_SERVICE_BUDGET_US >= 500 && ATH10K_RUNTIME_SERVICE_BUDGET_US <= 20000,
              "runtime service budget must stay within 500..20000 us");

static constexpr UInt32 kRuntimeServiceBudgetUs = ATH10K_RUNTIME_SERVICE_BUDGET_US;
static constexpr UInt64 kRuntimeServiceBudgetNS = static_cast<UInt64>(kRuntimeServiceBudgetUs) * 1000u;

enum class RuntimeServiceClass : UInt32 {
    WMI = 0,
    RX = 1,
    TX = 2,
};
static constexpr UInt32 kRuntimeServiceClassCount = 3;

// 累计权重 1:2:1 → WMI 必须在 25%、RX 在 75%、TX 在 100% 预算前让出。
static constexpr UInt32 kRuntimeServiceWeight[kRuntimeServiceClassCount] = { 1, 2, 1 };
static constexpr UInt32 kRuntimeServiceWeightTotal = 4;

// 单轮每类条目配额。RX 必须与 kHTTRxBudget 一致（在 Ath10kRxSetup.hpp 校验）。
// TX completion 只做 slot 标志扫描，成本远低于 RX 单帧处理，因此配额取软件窗口
// 上限（P1-03 允许的最大 256，在 Ath10kConnection.hpp 校验），保证整窗完成
// 可以在同一轮内回收；真正的时长上界是 TX 时间片。
static constexpr UInt32 kRuntimeServiceQuota[kRuntimeServiceClassCount] = { 32, 64, 256 };

inline constexpr UInt32 runtimeServiceIndex(RuntimeServiceClass c) { return static_cast<UInt32>(c); }

struct RuntimeServicePass {
    bool active = false;
    UInt64 startNS = 0;
    UInt64 classDeadlineNS[kRuntimeServiceClassCount] {};
    UInt32 served[kRuntimeServiceClassCount] {};
    // 该类别在本轮结束时仍有未处理工作（配额/时间片用尽），需要续调度。
    bool remaining[kRuntimeServiceClassCount] {};

    void begin(UInt64 nowNS)
    {
        active = true;
        startNS = nowNS;
        UInt64 cumulative = 0;
        for (UInt32 i = 0; i < kRuntimeServiceClassCount; ++i) {
            cumulative += kRuntimeServiceWeight[i];
            classDeadlineNS[i] = nowNS + kRuntimeServiceBudgetNS * cumulative / kRuntimeServiceWeightTotal;
            served[i] = 0;
            remaining[i] = false;
        }
    }
    UInt64 deadlineFor(RuntimeServiceClass c) const { return classDeadlineNS[runtimeServiceIndex(c)]; }
    bool expired(RuntimeServiceClass c, UInt64 nowNS) const
    {
        return active && nowNS >= classDeadlineNS[runtimeServiceIndex(c)];
    }
    bool quotaReached(RuntimeServiceClass c) const
    {
        return served[runtimeServiceIndex(c)] >= kRuntimeServiceQuota[runtimeServiceIndex(c)];
    }
};

struct RuntimeServiceStats {
    UInt32 passes = 0;                                       // 已完成的服务轮数
    UInt32 truncatedPasses = 0;                              // 因预算/配额提前让出的轮数
    UInt32 truncations[kRuntimeServiceClassCount] {};        // 按类别累计让出次数
    UInt32 reschedules = 0;                                  // 续调度次数（1 ms 重试）
    UInt32 lastPassUs = 0, maxPassUs = 0;                    // 每轮耗时
    UInt32 lastServed[kRuntimeServiceClassCount] {};         // 上一轮各类处理量
    UInt32 maxServed[kRuntimeServiceClassCount] {};          // 单轮最大处理量
    UInt32 maxStarvedMs[kRuntimeServiceClassCount] {};       // 最长饥饿时间
    UInt64 pendingSinceMs[kRuntimeServiceClassCount] {};     // 内部：饥饿计时起点
};

struct RuntimeServiceState {
    RuntimeServicePass pass;
    RuntimeServiceStats stats;
    // 上一轮是否有类别因配额/时间片提前结束。IRQ/timer handoff 用它决定
    // 是否安排 1 ms 续调度；下一次 begin() 清除。
    bool truncated = false;

    void begin(UInt64 nowNS)
    {
        pass = RuntimeServicePass {};
        pass.begin(nowNS);
        truncated = false;
    }
    bool active() const { return pass.active; }

    // 不在服务轮内（单独调用/测试入口）时仍按该类的时间片上限约束。
    // 返回值是绝对截止时间：调用方在进入循环前取一次，循环内只比较时间戳，
    // 否则每轮重新计算会让截止时间永远追不上当前时间。
    UInt64 deadlineFor(RuntimeServiceClass c, UInt64 nowNS) const
    {
        if (pass.active)
            return pass.deadlineFor(c);
        UInt64 cumulative = 0;
        for (UInt32 i = 0; i <= runtimeServiceIndex(c); ++i)
            cumulative += kRuntimeServiceWeight[i];
        return nowNS + kRuntimeServiceBudgetNS * cumulative / kRuntimeServiceWeightTotal;
    }
    static bool expiredAt(UInt64 deadlineNS, UInt64 nowNS) { return nowNS >= deadlineNS; }
    bool quotaReached(RuntimeServiceClass c) const { return pass.quotaReached(c); }

    void truncate(RuntimeServiceClass c)
    {
        truncated = true;
        pass.remaining[runtimeServiceIndex(c)] = true;
        ++stats.truncations[runtimeServiceIndex(c)];
    }

    void end(UInt64 endNS, UInt64 nowMs)
    {
        ++stats.passes;
        const UInt64 elapsedNS = endNS >= pass.startNS ? endNS - pass.startNS : 0;
        stats.lastPassUs = static_cast<UInt32>(elapsedNS / 1000u);
        if (stats.lastPassUs > stats.maxPassUs)
            stats.maxPassUs = stats.lastPassUs;
        if (truncated)
            ++stats.truncatedPasses;
        for (UInt32 i = 0; i < kRuntimeServiceClassCount; ++i) {
            stats.lastServed[i] = pass.served[i];
            if (pass.served[i] > stats.maxServed[i])
                stats.maxServed[i] = pass.served[i];
            if (pass.remaining[i]) {
                if (!stats.pendingSinceMs[i]) {
                    stats.pendingSinceMs[i] = nowMs;
                } else if (nowMs >= stats.pendingSinceMs[i]) {
                    const UInt64 starvedMs = nowMs - stats.pendingSinceMs[i];
                    if (starvedMs > stats.maxStarvedMs[i])
                        stats.maxStarvedMs[i] = static_cast<UInt32>(starvedMs);
                }
            } else {
                stats.pendingSinceMs[i] = 0;
            }
        }
        pass.active = false;
    }
};

} // namespace Ath10k
