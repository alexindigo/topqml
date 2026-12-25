#pragma once

#include <cstdint>
#include <cmath>
#include <limits>

namespace Disk {
struct CounterSample {
	uint64_t counter = 0;
	double seconds = 0;
	bool valid = false;
};

// Keep raw counters and each device's monotonic timestamp, never a rate as
// the next baseline. Reset/first/nonpositive elapsed samples publish zero.
inline long long counterRate(CounterSample& previous, uint64_t counter, double seconds, uint64_t bytesPerUnit) {
	const double elapsed = seconds - previous.seconds;
	long double rate = 0;
	if (previous.valid && counter >= previous.counter && elapsed > 0 && std::isfinite(elapsed))
		rate = static_cast<long double>(counter - previous.counter) * bytesPerUnit / elapsed;
	previous = {counter, seconds, std::isfinite(seconds)};
	return rate >= std::numeric_limits<long long>::max() ? std::numeric_limits<long long>::max()
		: static_cast<long long>(rate);
}
}
