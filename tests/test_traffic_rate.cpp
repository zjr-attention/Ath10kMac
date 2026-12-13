#include <cassert>
#include <cmath>
#include <limits>
#include "../app/Ath10kTrafficRate.hpp"
int main()
{
    AthApp::TrafficRate rate;
    assert(!rate.sample(1, 100, 1.0));
    assert(rate.sample(1, 1100, 2.0));
    assert(rate.down == 1000);
    assert(rate.sample(1, 1600, 3.5));
    assert(std::abs(rate.down - 500.0 / 1.5) < 1e-9);
    assert(rate.sample(1, 1600, 4.5) && rate.down == 0);
    // Restart, counter reset, stalled/suspended sampling, clock reversal.
    assert(!rate.sample(2, 9000000, 5.5) && rate.down == 0);
    assert(!rate.sample(2, 1, 6.5));
    assert(rate.sample(2, 2, 7.5) && rate.down == 1);
    assert(!rate.sample(2, 3, 13.5));
    assert(!rate.sample(2, 4, 13.5));
    assert(!rate.sample(2, 5, 12.5));
    assert(!rate.sample(2, 6, std::numeric_limits<double>::infinity()));
    assert(!rate.sample(2, 7, 14.5));
    assert(rate.sample(2, 8, 15.5) && rate.down == 1);
    rate.reset();
    assert(!rate.valid && !rate.sample(2, 100, 16.5));
    // 64-bit receive counters beyond 4 GiB are not truncated.
    rate.reset();
    assert(!rate.sample(3, UINT64_C(5000000000), 20));
    assert(rate.sample(3, UINT64_C(5000000123), 21));
    assert(rate.down == 123);
}
