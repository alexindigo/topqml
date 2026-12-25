#pragma once

#include <QList>
#include "cpu_mem.h"

inline void appendPressureSample(QList<double>& ring, bool valid, double sample) {
	if (!valid) {
		ring.clear();
		return;
	}
	ring.append(sample);
	while (ring.size() > VostopHistoryDepth) ring.removeFirst();
}
