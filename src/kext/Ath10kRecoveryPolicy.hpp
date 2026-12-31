#pragma once

namespace Ath10k {
// 受控重建/重连策略（P0-02）。重建意味着复位目标、重载固件并重新建立 CE/HTT
// 环，代价很高；固件反复崩溃时不能无限重建。策略状态放在驱动实例之外，因为
// 每次重建都会销毁并重新匹配设备实例。
static constexpr UInt32 kRecoveryMaxRestarts = 3;
static constexpr UInt64 kRecoveryCooldownMs = 20000;
static constexpr UInt64 kRecoveryStableMs = 60000;

struct RecoveryPolicy {
    UInt32 restarts = 0;
    UInt64 lastRestartMs = 0;
    UInt64 activeSinceMs = 0;
    bool restarted = false, exhausted = false;
};
// 单一定义：重建期间实例会被替换，计数器必须跟着 KEXT 而不是设备实例存活。
extern RecoveryPolicy g_recoveryPolicy;

inline void recoveryNoteRuntimeActive(RecoveryPolicy &p, UInt64 nowMs)
{
    if (!p.activeSinceMs)
        p.activeSinceMs = nowMs ? nowMs : 1;
}
// 只有“稳定运行过一段时间的运行时随后才停”才算崩溃循环被打破并归还预算；
// 立即再次停止说明上一次重建没有解决问题，预算继续被占用。
inline void recoveryNoteRuntimeStop(RecoveryPolicy &p, UInt64 nowMs)
{
    if (p.activeSinceMs && nowMs >= p.activeSinceMs && nowMs - p.activeSinceMs >= kRecoveryStableMs) {
        p.restarts = 0;
        p.exhausted = false;
    }
    p.activeSinceMs = 0;
}
inline bool recoveryRestartAllowed(const RecoveryPolicy &p, UInt64 nowMs, UInt64 &waitMs)
{
    waitMs = 0;
    if (p.exhausted)
        return false;
    if (p.restarted && nowMs >= p.lastRestartMs && nowMs - p.lastRestartMs < kRecoveryCooldownMs) {
        waitMs = kRecoveryCooldownMs - (nowMs - p.lastRestartMs);
        return false;
    }
    return true;
}
inline void recoveryNoteRestartAccepted(RecoveryPolicy &p, UInt64 nowMs)
{
    p.lastRestartMs = nowMs;
    p.restarted = true;
    ++p.restarts;
    // 用满预算的那次仍会执行，之后再请求一律拒绝（fail-closed）。
    if (p.restarts >= kRecoveryMaxRestarts)
        p.exhausted = true;
}
// 仅在 recoveryRestartAllowed() 返回 false 时使用，供日志与诊断属性命名拒绝原因。
inline const char *recoveryRefusal(const RecoveryPolicy &p)
{
    return p.exhausted ? "recovery-exhausted" : "recovery-cooldown";
}
}
