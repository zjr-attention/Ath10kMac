#include <cassert>
#include <cstdint>
#include <cstring>
using UInt32 = uint32_t;
using UInt64 = uint64_t;
#include "../src/kext/Ath10kRecoveryPolicy.hpp"

// P0-02 受控重建策略：预算有上限、两次重建之间有冷却窗口、只有稳定运行过一段
// 时间才归还预算；预算用尽后 fail-closed，不再触发复位/重载固件。
int main()
{
    Ath10k::RecoveryPolicy p {};
    UInt64 waitMs = 0xffffffffu;
    assert(Ath10k::recoveryRestartAllowed(p, 1000, waitMs) && waitMs == 0);

    // 首次重建扣一次预算，冷却窗口内拒绝，边界时刻放行。
    Ath10k::recoveryNoteRestartAccepted(p, 1000);
    assert(p.restarts == 1 && p.restarted && p.lastRestartMs == 1000 && !p.exhausted);
    assert(!Ath10k::recoveryRestartAllowed(p, 1000 + Ath10k::kRecoveryCooldownMs - 1, waitMs));
    assert(waitMs == 1 && !strcmp(Ath10k::recoveryRefusal(p), "recovery-cooldown"));
    assert(Ath10k::recoveryRestartAllowed(p, 1000 + Ath10k::kRecoveryCooldownMs, waitMs) && waitMs == 0);

    // 连续重建用满预算后拒绝，且冷却窗口结束后也不会自行恢复。
    Ath10k::RecoveryPolicy exhausted {};
    for (UInt32 i = 0; i < Ath10k::kRecoveryMaxRestarts; ++i) {
        assert(Ath10k::recoveryRestartAllowed(exhausted, 1000ull * (i + 1) * Ath10k::kRecoveryCooldownMs, waitMs));
        Ath10k::recoveryNoteRestartAccepted(exhausted, 1000ull * (i + 1) * Ath10k::kRecoveryCooldownMs);
    }
    assert(exhausted.restarts == Ath10k::kRecoveryMaxRestarts && exhausted.exhausted);
    assert(!Ath10k::recoveryRestartAllowed(exhausted, 1000ull * 100 * Ath10k::kRecoveryCooldownMs, waitMs));
    assert(!strcmp(Ath10k::recoveryRefusal(exhausted), "recovery-exhausted"));

    // 稳定运行超过窗口后停止：崩溃循环被打破，预算归还。
    Ath10k::RecoveryPolicy stable {};
    for (UInt32 i = 0; i < Ath10k::kRecoveryMaxRestarts; ++i)
        Ath10k::recoveryNoteRestartAccepted(stable, 1000ull * (i + 1) * Ath10k::kRecoveryCooldownMs);
    assert(stable.exhausted);
    Ath10k::recoveryNoteRuntimeActive(stable, 500000);
    Ath10k::recoveryNoteRuntimeStop(stable, 500000 + Ath10k::kRecoveryStableMs);
    assert(stable.restarts == 0 && !stable.exhausted && !stable.activeSinceMs);
    assert(Ath10k::recoveryRestartAllowed(stable, 500000 + Ath10k::kRecoveryStableMs, waitMs));

    // 立即再次停止说明上次重建没有解决问题：预算不归还。
    Ath10k::RecoveryPolicy unstable {};
    Ath10k::recoveryNoteRestartAccepted(unstable, 1000);
    Ath10k::recoveryNoteRuntimeActive(unstable, 2000);
    Ath10k::recoveryNoteRuntimeStop(unstable, 2000 + Ath10k::kRecoveryStableMs - 1);
    assert(unstable.restarts == 1 && !unstable.activeSinceMs);

    // 从未激活过的运行时停止不改变预算。
    Ath10k::RecoveryPolicy neverActive {};
    Ath10k::recoveryNoteRestartAccepted(neverActive, 1000);
    Ath10k::recoveryNoteRuntimeStop(neverActive, 1000 + Ath10k::kRecoveryStableMs * 10);
    assert(neverActive.restarts == 1 && !neverActive.exhausted);
    return 0;
}
