#pragma once

#include <IOKit/IOTypes.h>

#ifdef KERNEL
#include <IOKit/IOLib.h>
#endif

// 驱动调试日志开关。默认随构建开启，输出 error/warn/info 级别；
// 运行稳定后可执行 `make kext DEBUG_LOG=0` 完全编译掉日志调用。
#ifndef ATH10K_DEBUG_LOG
#define ATH10K_DEBUG_LOG 1
#endif
#ifndef ATH10K_DEBUG_LEVEL
#define ATH10K_DEBUG_LEVEL 2
#endif
// Release builds keep lifecycle milestones plus Error/Warn output; debug
// builds enable all level-filtered output up to Verbose.
#ifndef ATH10K_LIFECYCLE_LOG
#define ATH10K_LIFECYCLE_LOG 0
#endif
// R09-D 热路径侦测计数：只在 debug 构建（DEBUG_LEVEL>=3，build-kext.sh debug）
// 编译进去；release 构建既不分配字段也不发布属性，保持零开销。
#ifndef ATH10K_PERF_COUNTERS
#define ATH10K_PERF_COUNTERS (ATH10K_DEBUG_LOG && ATH10K_DEBUG_LEVEL >= 3)
#endif
// 诊断属性发布：IORegistry 上的计数、阶段快照与 PM 追踪只服务现场排查，不参与
// 任何状态决策。release 内核构建完全不生成这些发布（连参数都不评估），debug
// 构建（DEBUG_LEVEL>=3）与 host 回归测试保留，以便验证真实发布路径。
#ifndef ATH10K_DIAGNOSTICS
#if defined(KERNEL)
#define ATH10K_DIAGNOSTICS (ATH10K_DEBUG_LOG && ATH10K_DEBUG_LEVEL >= 3)
#else
#define ATH10K_DIAGNOSTICS 1
#endif
#endif

#if ATH10K_DIAGNOSTICS
#define ATH10K_DIAG_PROP(...) setProperty(__VA_ARGS__)
#define ATH10K_DIAG_PROP_AT(object, ...) (object).setProperty(__VA_ARGS__)
#else
#define ATH10K_DIAG_PROP(...) \
    do {                      \
    } while (0)
#define ATH10K_DIAG_PROP_AT(object, ...) \
    do {                                 \
    } while (0)
#endif

namespace Ath10k {

enum class LogLevel : UInt32 { Error = 0,
                               Warn = 1,
                               Info = 2,
                               Verbose = 3 };

inline bool logEnabled(LogLevel level)
{
    return static_cast<UInt32>(level) <= ATH10K_DEBUG_LEVEL;
}

// 采样限流：首次一定放行，之后每 every 次放行一次。同一调用点可能被 IRQ
// 半边与 work loop 并发推进，非原子自增属于 C++ 数据竞争（UB），因此使用
// relaxed 原子增量；该值只决定是否输出，不参与任何驱动状态决策。
inline bool logRateLimit(UInt32 &seen, UInt32 every)
{
    const UInt32 current = __atomic_add_fetch(&seen, 1u, __ATOMIC_RELAXED);
    return current == 1u || (every > 1u && (current % every) == 0u);
}

// Keep format arguments type-checked and considered used by host-extracted
// production methods and DEBUG_LOG=0 builds, while emitting no output.
inline void logDiscard(const char *, ...) { }

} // namespace Ath10k

// 生产内核构建才展开日志；host 测试和 DEBUG_LOG=0 构建下不产生任何代码。
#if ATH10K_DEBUG_LOG && defined(KERNEL)

#define ATH10K_DEBUG_AT(level, tag, fmt, ...)                       \
    do {                                                            \
        if (Ath10k::logEnabled(level))                              \
            IOLog("Ath10kMac: [%s] " fmt "\n", tag, ##__VA_ARGS__); \
    } while (0)

// 高频异常路径使用限流版本，输出中的 seen 是本调用点累计触发次数。
#define ATH10K_DEBUG_RL_AT(level, tag, every, fmt, ...)                  \
    do {                                                                 \
        static UInt32 ath10kDebugSeen = 0;                               \
        if (Ath10k::logRateLimit(ath10kDebugSeen, every))                \
            ATH10K_DEBUG_AT(level, tag, "seen=%u " fmt, ath10kDebugSeen, \
                            ##__VA_ARGS__);                              \
    } while (0)

// Use this for legacy/raw diagnostic strings that already contain their
// component prefix. It preserves the original text while honoring the same
// compile-time switch and level filter as tagged logs.
#define ATH10K_LOG_RAW_AT(level, fmt, ...) \
    do {                                   \
        if (Ath10k::logEnabled(level))     \
            IOLog(fmt, ##__VA_ARGS__);     \
    } while (0)

#if ATH10K_LIFECYCLE_LOG
#define ATH10K_LOG_RAW_LIFECYCLE(fmt, ...) \
    do {                                   \
        IOLog(fmt, ##__VA_ARGS__);         \
    } while (0)
#define ATH10K_LOG_LIFECYCLE(tag, fmt, ...) \
    do {                                    \
        IOLog("Ath10kMac: [%s] " fmt "\n", tag, ##__VA_ARGS__); \
    } while (0)
#else
#define ATH10K_LOG_RAW_LIFECYCLE(fmt, ...)      \
    do {                                        \
        if (false)                              \
            Ath10k::logDiscard(fmt, ##__VA_ARGS__); \
    } while (0)
#define ATH10K_LOG_LIFECYCLE(tag, fmt, ...)     \
    do {                                        \
        if (false)                              \
            Ath10k::logDiscard(fmt, ##__VA_ARGS__); \
    } while (0)
#endif

#else

#define ATH10K_DEBUG_AT(level, tag, fmt, ...) \
    do {                                      \
    } while (0)
#define ATH10K_DEBUG_RL_AT(level, tag, every, fmt, ...) \
    do {                                                \
    } while (0)
#define ATH10K_LOG_RAW_AT(level, fmt, ...)          \
    do {                                            \
        if (false)                                  \
            Ath10k::logDiscard(fmt, ##__VA_ARGS__); \
    } while (0)
#define ATH10K_LOG_RAW_LIFECYCLE(fmt, ...)          \
    do {                                            \
        if (false)                                  \
            Ath10k::logDiscard(fmt, ##__VA_ARGS__); \
    } while (0)
#define ATH10K_LOG_LIFECYCLE(tag, fmt, ...)         \
    do {                                            \
        if (false)                                  \
            Ath10k::logDiscard(fmt, ##__VA_ARGS__); \
    } while (0)

#endif

#define ATH10K_LOG_ERROR(tag, fmt, ...) \
    ATH10K_DEBUG_AT(Ath10k::LogLevel::Error, tag, fmt, ##__VA_ARGS__)
#define ATH10K_LOG_WARN(tag, fmt, ...) \
    ATH10K_DEBUG_AT(Ath10k::LogLevel::Warn, tag, fmt, ##__VA_ARGS__)
#define ATH10K_LOG_INFO(tag, fmt, ...) \
    ATH10K_DEBUG_AT(Ath10k::LogLevel::Info, tag, fmt, ##__VA_ARGS__)
#define ATH10K_LOG_VERBOSE(tag, fmt, ...) \
    ATH10K_DEBUG_AT(Ath10k::LogLevel::Verbose, tag, fmt, ##__VA_ARGS__)

#define ATH10K_LOG_ERROR_RL(tag, every, fmt, ...) \
    ATH10K_DEBUG_RL_AT(Ath10k::LogLevel::Error, tag, every, fmt, ##__VA_ARGS__)
#define ATH10K_LOG_WARN_RL(tag, every, fmt, ...) \
    ATH10K_DEBUG_RL_AT(Ath10k::LogLevel::Warn, tag, every, fmt, ##__VA_ARGS__)
#define ATH10K_LOG_INFO_RL(tag, every, fmt, ...) \
    ATH10K_DEBUG_RL_AT(Ath10k::LogLevel::Info, tag, every, fmt, ##__VA_ARGS__)
