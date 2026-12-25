/*
 * topqml — TopConfig singleton (implementation).
 */
#include "TopConfig.h"

#include <QQmlEngine>

TopConfig* TopConfig::instance() {
	static TopConfig inst;
	return &inst;
}

TopConfig* TopConfig::create(QQmlEngine* engine, QJSEngine* jsEngine) {
	Q_UNUSED(engine);
	Q_UNUSED(jsEngine);
	TopConfig* obj = instance();
	QQmlEngine::setObjectOwnership(obj, QQmlEngine::CppOwnership);
	return obj;
}

TopConfig::TopConfig(QObject* parent)
	: QObject(parent) {
	//? btop defaults via vostop; no persistence — consumers own policy
	QWriteLocker lock(&m_lock);
#define X(type, Name, key, def) \
	m_cache.insert(QStringLiteral(key), QVariant::fromValue<type>(def));
	TOPCONFIG_DSL
#undef X
}

bool TopConfig::getB(const QString& key) {
	TopConfig* c = instance();
	QReadLocker lock(&c->m_lock);
	return c->m_cache.value(key).toBool();
}

QString TopConfig::getS(const QString& key) {
	TopConfig* c = instance();
	QReadLocker lock(&c->m_lock);
	return c->m_cache.value(key).toString();
}

int TopConfig::getI(const QString& key) {
	TopConfig* c = instance();
	QReadLocker lock(&c->m_lock);
	return c->m_cache.value(key).toInt();
}

void TopConfig::setB(const QString& key, bool v) {
	instance()->setStaticValue(key, QVariant::fromValue(v));
}

void TopConfig::setS(const QString& key, const QString& v) {
	instance()->setStaticValue(key, QVariant::fromValue(v));
}

void TopConfig::setI(const QString& key, int v) {
	instance()->setStaticValue(key, QVariant::fromValue(v));
}

void TopConfig::setStaticValue(const QString& key, const QVariant& value) {
	if (key == QStringLiteral("poll_interval_ms")) {
		set_pollIntervalMs(normalizedPollInterval(value));
		return;
	}
	QWriteLocker lock(&m_lock);
	m_cache.insert(key, value);
}

#define X(type, Name, key, def) \
	void TopConfig::set_##Name(const type& v) { \
		const QVariant value = QStringLiteral(key) == QStringLiteral("poll_interval_ms") \
			? QVariant(normalizedPollInterval(QVariant::fromValue(v))) : QVariant::fromValue(v); \
		{ \
			QWriteLocker lock(&m_lock); \
			if (m_cache.value(QStringLiteral(key)).value<type>() == value.value<type>()) return; \
			m_cache.insert(QStringLiteral(key), value); \
		} \
		emit Name##Changed(); \
	}
TOPCONFIG_DSL
#undef X
