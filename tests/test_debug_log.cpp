#include <cstdint>
unsigned ath10kMockIOLogCalls = 0;
#include "Ath10kDebug.hpp"

int main()
{
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Error, "raw error\n");
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Warn, "raw warning\n");
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Info, "raw info\n");
    ATH10K_LOG_RAW_AT(Ath10k::LogLevel::Verbose, "raw verbose\n");
    ATH10K_LOG_ERROR("test", "tagged error");
    ATH10K_LOG_INFO("test", "tagged info");
    ATH10K_LOG_VERBOSE("test", "tagged verbose");
#if ATH10K_DEBUG_LOG
    const unsigned expected = (ATH10K_DEBUG_LEVEL >= 0 ? 2u : 0u) + (ATH10K_DEBUG_LEVEL >= 1 ? 1u : 0u) + (ATH10K_DEBUG_LEVEL >= 2 ? 2u : 0u) + (ATH10K_DEBUG_LEVEL >= 3 ? 2u : 0u);
#else
    const unsigned expected = 0;
#endif
    return ath10kMockIOLogCalls == expected ? 0 : 1;
}
