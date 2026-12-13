#pragma once
#include <stdint.h>
#include <cmath>

namespace AthApp {
// User-visible download byte rate. Never subtract across driver instances,
// counter resets, missing samples, or long polling gaps.
struct TrafficRate {
    uint64_t generation = 0, rx = 0;
    double at = 0, down = 0;
    bool valid = false;
    void reset() { *this = TrafficRate{}; }
    bool sample(uint64_t gen, uint64_t received, double now) {
	const double dt = now - at;
	const bool usable = valid && generation == gen && received >= rx &&
			    std::isfinite(dt) && dt > 0 && dt <= 5.0;
	down = usable ? double(received - rx) / dt : 0;
	generation = gen;
	rx = received;
	at = now;
	valid = std::isfinite(now);
	return usable;
    }
};
} // namespace AthApp
