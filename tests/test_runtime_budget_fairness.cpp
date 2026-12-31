#include <cassert>
#include <cstdio>
#include <IOKit/IOTypes.h>
#include "Ath10kRuntimeScheduler.hpp"

// P1-04：Runtime 服务轮的时间预算、按类时间片/配额与饥饿统计。
// 纯头文件契约：所有判定都用显式时间戳，不依赖真实时钟。
int main()
{
    using Ath10k::RuntimeServiceClass;
    using Ath10k::RuntimeServiceState;

    // 1) 预算有界，且各类累计时间片为 25% / 75% / 100%。
    assert(Ath10k::kRuntimeServiceBudgetUs >= 500 && Ath10k::kRuntimeServiceBudgetUs <= 20000);
    const UInt64 budgetNS = Ath10k::kRuntimeServiceBudgetNS;
    assert(budgetNS == static_cast<UInt64>(Ath10k::kRuntimeServiceBudgetUs) * 1000u);
    const UInt64 start = 1000000;
    RuntimeServiceState state;
    state.begin(start);
    assert(state.active());
    assert(state.pass.deadlineFor(RuntimeServiceClass::WMI) == start + budgetNS / 4);
    assert(state.pass.deadlineFor(RuntimeServiceClass::RX) == start + budgetNS * 3 / 4);
    assert(state.pass.deadlineFor(RuntimeServiceClass::TX) == start + budgetNS);
    // 前一类到期不连带后一类；边界是闭区间。
    const UInt64 wmiDeadline = state.pass.deadlineFor(RuntimeServiceClass::WMI);
    const UInt64 rxDeadline = state.pass.deadlineFor(RuntimeServiceClass::RX);
    const UInt64 txDeadline = state.pass.deadlineFor(RuntimeServiceClass::TX);
    assert(RuntimeServiceState::expiredAt(wmiDeadline, wmiDeadline));
    assert(!RuntimeServiceState::expiredAt(rxDeadline, wmiDeadline));
    assert(!RuntimeServiceState::expiredAt(txDeadline, txDeadline - 1));
    assert(RuntimeServiceState::expiredAt(txDeadline, txDeadline));

    // 2) 每类都有明确条目配额；TX 配额必须覆盖软件窗口上限（P1-03 的 256）。
    assert(Ath10k::kRuntimeServiceQuota[Ath10k::runtimeServiceIndex(RuntimeServiceClass::WMI)] == 32);
    assert(Ath10k::kRuntimeServiceQuota[Ath10k::runtimeServiceIndex(RuntimeServiceClass::RX)] == 64);
    assert(Ath10k::kRuntimeServiceQuota[Ath10k::runtimeServiceIndex(RuntimeServiceClass::TX)] >= 256);

    // 3) 不在服务轮内（单独入口/测试）时仍按该类时间片约束，且截止时间
    //    必须在循环外只取一次（否则永远追不上当前时间）。
    RuntimeServiceState standalone;
    assert(!standalone.active());
    const UInt64 standaloneWMI = standalone.deadlineFor(RuntimeServiceClass::WMI, start);
    const UInt64 standaloneTX = standalone.deadlineFor(RuntimeServiceClass::TX, start);
    assert(standaloneWMI == start + budgetNS / 4);
    assert(standaloneTX == start + budgetNS);
    assert(!RuntimeServiceState::expiredAt(standaloneWMI, standaloneWMI - 1));
    assert(RuntimeServiceState::expiredAt(standaloneWMI, standaloneWMI));
    assert(!RuntimeServiceState::expiredAt(standaloneTX, standaloneTX - 1));

    // 4) 每轮耗时 / 处理量 / 让出次数 / 饥饿时间都被记录。
    RuntimeServiceState stats;
    stats.begin(0);
    stats.pass.served[Ath10k::runtimeServiceIndex(RuntimeServiceClass::RX)] = 60;
    stats.pass.remaining[Ath10k::runtimeServiceIndex(RuntimeServiceClass::RX)] = true;
    stats.end(1000 * 1000, 5000); // 1 ms 一轮
    assert(stats.stats.passes == 1 && stats.stats.lastPassUs == 1000 && stats.stats.maxPassUs == 1000);
    assert(stats.stats.lastServed[1] == 60 && stats.stats.maxServed[1] == 60);
    assert(stats.stats.pendingSinceMs[1] == 5000 && stats.stats.maxStarvedMs[1] == 0);
    assert(!stats.truncated);

    stats.begin(2000 * 1000);
    stats.pass.remaining[Ath10k::runtimeServiceIndex(RuntimeServiceClass::RX)] = true;
    stats.end(2500 * 1000, 5020);
    assert(stats.stats.maxPassUs == 1000); // 500 us 不抬高上限
    assert(stats.stats.maxStarvedMs[1] == 20);
    assert(stats.stats.pendingSinceMs[1] == 5000);

    // 让出：时间片/配额用尽时必须显式标记，下一次 begin() 清除。
    stats.begin(3000 * 1000);
    stats.truncate(RuntimeServiceClass::WMI);
    stats.truncate(RuntimeServiceClass::RX);
    assert(stats.truncated);
    assert(stats.pass.remaining[0] && stats.pass.remaining[1]);
    stats.end(4000 * 1000, 5040);
    assert(stats.stats.truncatedPasses == 1);
    assert(stats.stats.truncations[0] == 1 && stats.stats.truncations[1] == 1 && stats.stats.truncations[2] == 0);
    assert(stats.stats.maxPassUs == 1000);
    stats.begin(5000 * 1000);
    assert(!stats.truncated);

    // 该类不再有剩余工作时，饥饿计时归零。
    stats.pass.remaining[1] = false;
    stats.end(6000 * 1000, 5100);
    assert(stats.stats.pendingSinceMs[1] == 0);
    assert(stats.stats.maxStarvedMs[1] == 40); // 上一轮 truncate 继续累计到 5040
    assert(stats.stats.maxStarvedMs[0] == 0);  // WMI 在 5040 让出后未再积压

    // 5) 禁止无界服务：单项配额有限，整轮预算有限（< 20 ms）。
    assert(Ath10k::kRuntimeServiceQuota[Ath10k::runtimeServiceIndex(RuntimeServiceClass::RX)] < 256);
    assert(Ath10k::kRuntimeServiceBudgetUs < 20000);

    std::puts("Runtime service budget/fairness passed (weighted class slices, per-class quotas, bounded pass, truncation and starvation stats).");
    return 0;
}
