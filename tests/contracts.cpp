#include <QtTest>
#include <limits>
#include "TopConfig.h"
#include "ConfigValues.h"

class CollectorContracts : public QObject {
	Q_OBJECT
private slots:
	void initTestCase() {
		QVERIFY(QCoreApplication::instance() == nullptr);
	}
	void intervals_data() {
		QTest::addColumn<QVariant>("input"); QTest::addColumn<int>("expected");
		QTest::newRow("integer") << QVariant(17) << 17;
		QTest::newRow("string") << QVariant("2500") << 2500;
		QTest::newRow("integral-double") << QVariant(23.0) << 23;
		QTest::newRow("max") << QVariant(std::numeric_limits<int>::max()) << std::numeric_limits<int>::max();
		QTest::newRow("bad") << QVariant("bad") << 1000;
		QTest::newRow("zero") << QVariant(0) << 1000;
		QTest::newRow("negative") << QVariant(-2) << 1000;
		QTest::newRow("overflow") << QVariant(qlonglong(std::numeric_limits<int>::max()) + 1) << 1000;
		QTest::newRow("huge") << QVariant("18446744073709551616") << 1000;
		QTest::newRow("fraction") << QVariant(2.5) << 1000;
		QTest::newRow("bool") << QVariant(true) << 1000;
		QTest::newRow("false") << QVariant(false) << 1000;
		QTest::newRow("fraction-string") << QVariant("2.5") << 1000;
		QTest::newRow("unsigned-overflow") << QVariant::fromValue(std::numeric_limits<qulonglong>::max()) << 1000;
		QTest::newRow("invalid") << QVariant() << 1000;
		QTest::newRow("nan") << QVariant(std::numeric_limits<double>::quiet_NaN()) << 1000;
	}
	void intervals() {
		QFETCH(QVariant, input); QFETCH(int, expected);
		QCOMPARE(normalizedPollInterval(input), expected);
	}
	void intervalSetters() {
		auto* config = TopConfig::instance(); config->set_pollIntervalMs(1000);
		QSignalSpy changed(config, &TopConfig::pollIntervalMsChanged);
		config->set_pollIntervalMs(7);
		QCOMPARE(config->pollIntervalMs(), 7); QCOMPARE(changed.size(), 1);
		TopConfig::setI("poll_interval_ms", 7); QCOMPARE(changed.size(), 1);
		TopConfig::setI("poll_interval_ms", -1);
		QCOMPARE(config->pollIntervalMs(), 1000); QCOMPARE(changed.size(), 2);
		config->set_pollIntervalMs(0); QCOMPARE(changed.size(), 2);
		TopConfig::setI("poll_interval_ms", 25);
		QCOMPARE(config->pollIntervalMs(), 25); QCOMPARE(changed.size(), 3);
		config->set_pollIntervalMs(-10);
		QCOMPARE(config->pollIntervalMs(), 1000); QCOMPARE(changed.size(), 4);
		TopConfig::setI("unrelated_integer", -8);
		QCOMPARE(TopConfig::getI("unrelated_integer"), -8);
		config->set_netIface("fixture0");
		QCOMPARE(config->netIface(), QString("fixture0"));
	}
	void intervalStringAndBoolSetters() {
		auto* config = TopConfig::instance();
		config->set_pollIntervalMs(25);
		QSignalSpy changed(config, &TopConfig::pollIntervalMsChanged);
		TopConfig::setS("poll_interval_ms", "bad");
		QCOMPARE(config->pollIntervalMs(), 1000); QCOMPARE(changed.size(), 1);
		TopConfig::setS("poll_interval_ms", "0");
		QCOMPARE(config->pollIntervalMs(), 1000); QCOMPARE(changed.size(), 1);
		TopConfig::setS("poll_interval_ms", "2500");
		QCOMPARE(config->pollIntervalMs(), 2500); QCOMPARE(changed.size(), 2);
		TopConfig::setS("poll_interval_ms", "2500");
		QCOMPARE(changed.size(), 2);
		TopConfig::setB("poll_interval_ms", true);
		QCOMPARE(config->pollIntervalMs(), 1000); QCOMPARE(changed.size(), 3);
		TopConfig::setI("poll_interval_ms", 30);
		QCOMPARE(config->pollIntervalMs(), 30); QCOMPARE(changed.size(), 4);
		TopConfig::setB("poll_interval_ms", false);
		QCOMPARE(config->pollIntervalMs(), 1000); QCOMPARE(changed.size(), 5);
		TopConfig::setB("poll_interval_ms", true);
		QCOMPARE(config->pollIntervalMs(), 1000); QCOMPARE(changed.size(), 5);

		config->set_netIface("before");
		config->set_showBattery(false);
		QSignalSpy ifaceChanged(config, &TopConfig::netIfaceChanged);
		QSignalSpy batteryChanged(config, &TopConfig::showBatteryChanged);
		TopConfig::setS("net_iface", "fixture1");
		TopConfig::setB("show_battery", true);
		QCOMPARE(config->netIface(), QString("fixture1"));
		QCOMPARE(config->showBattery(), true);
		QCOMPARE(ifaceChanged.size(), 0);
		QCOMPARE(batteryChanged.size(), 0);
		QCOMPARE(changed.size(), 5);
	}
};
// No application/event dispatcher: fixture updates cannot boot collectors.
QTEST_APPLESS_MAIN(CollectorContracts)
#include "contracts.moc"
