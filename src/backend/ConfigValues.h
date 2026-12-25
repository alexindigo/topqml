#pragma once

#include <QVariant>
#include <cmath>
#include <limits>

// Shared with consumers that load persisted settings, before a typed setter
// can lose conversion errors or round a fractional value.
inline int normalizedPollInterval(const QVariant& value) {
	if (!value.isValid() || value.metaType().id() == QMetaType::Bool)
		return 1000;
	bool ok = false;
	if (value.metaType().id() == QMetaType::Double || value.metaType().id() == QMetaType::Float) {
		const double number = value.toDouble(&ok);
		if (!ok || !std::isfinite(number) || number <= 0
			|| number > std::numeric_limits<int>::max() || std::trunc(number) != number)
			return 1000;
		return static_cast<int>(number);
	}
	const qlonglong number = value.toLongLong(&ok);
	return ok && number > 0 && number <= std::numeric_limits<int>::max()
		? static_cast<int>(number) : 1000;
}
