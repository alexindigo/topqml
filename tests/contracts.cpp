#include <QtTest>
#include <QFile>
#include <QTemporaryDir>
#include <limits>
#include "TopConfig.h"
#include "ConfigValues.h"
#include "collect/SampleHistory.h"
#include "Monitors.h"
#include "DiskNetMonitors.h"
#include "ProcessModel.h"
#include "collect/DiskRates.h"
#include "collect/disk_net.h"

static bool writeFixture(const QString& path, const QByteArray& contents) {
	QFile file(path);
	return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(contents) == contents.size();
}

static QByteArray blockCounters(quint64 read, quint64 write, quint64 ticks = 0) {
	return "0 0 " + QByteArray::number(read) + " 0 0 0 " + QByteArray::number(write)
		+ " 0 0 " + QByteArray::number(ticks) + " 0\n";
}

static QByteArray zfsCounters(quint64 read, quint64 write) {
	return "header\nname type data\ndataset_name 7 fixture\nnwrites 4 0\nnwritten 4 "
		+ QByteArray::number(write) + "\nnreads 4 0\nnread 4 " + QByteArray::number(read) + "\n";
}

class CollectorContracts : public QObject {
	Q_OBJECT
private slots:
	void initTestCase() {
		QVERIFY(QCoreApplication::instance() == nullptr);
	}
	void pressureRing() {
		QList<double> ring;
		for (int i = 0; i < VostopHistoryDepth + 2; ++i) appendPressureSample(ring, true, i);
		QCOMPARE(ring.size(), VostopHistoryDepth);
		QCOMPARE(ring.first(), 2.0);
		QCOMPARE(ring.last(), double(VostopHistoryDepth + 1));
		for (int i = 0; i < ring.size(); ++i) QCOMPARE(ring.at(i), double(i + 2));
		appendPressureSample(ring, false, 99);
		QVERIFY(ring.isEmpty());
		appendPressureSample(ring, true, 7);
		QCOMPARE(ring, QList<double>{7});
	}
	void monitorPublications() {
		auto& cpu = CpuMonitor::instance();
		auto& mem = MemMonitor::instance();
		auto& disk = DiskMonitor::instance();
		CpuSnapshot c; MemSnapshot m; DiskSnapshot d;
		c.perCore = {10}; c.coreHistories = {{5, 10}};
		cpu.update(c);
		QSignalSpy cores(&cpu, &CpuMonitor::perCoreChanged);
		c.coreHistories = {{8, 10}};
		cpu.update(c);
		QCOMPARE(cores.size(), 1);
		QCOMPARE(cpu.coreHistories().first().value<QList<double>>(), QList<double>({8, 10}));
		QSignalSpy cp(&cpu, &CpuMonitor::pressureChanged);
		QSignalSpy mp(&mem, &MemMonitor::pressureChanged);
		QSignalSpy dp(&disk, &DiskMonitor::ioPressureChanged);
		for (int step = 0; step < 4; ++step) {
			if (step == 0) c.pressure.valid = m.pressure.valid = d.ioPressureValid = true;
			if (step == 1) c.pressureHistory = m.pressureHistory = d.ioPressureHistory = {0, 0};
			if (step == 2) c.pressure.hasFull = m.pressure.hasFull = d.ioPressureHasFull = true;
			if (step == 3) c.pressure.valid = m.pressure.valid = d.ioPressureValid = false;
			cpu.update(c); mem.update(m); disk.update(d);
			QCOMPARE(cp.size(), step + 1); QCOMPARE(mp.size(), step + 1); QCOMPARE(dp.size(), step + 1);
		}
		QCOMPARE(cpu.pressureHistory(), c.pressureHistory);
		QCOMPARE(mem.pressureHistory(), m.pressureHistory);
		QCOMPARE(disk.ioPressureHistory(), d.ioPressureHistory);
		cpu.update(c); mem.update(m); disk.update(d);
		QCOMPARE(cp.size(), 4); QCOMPARE(mp.size(), 4); QCOMPARE(dp.size(), 4);
	}
	void gpuRole() {
		auto& model = ProcessModel::instance();
		ProcSnapshot s; ProcSnapshot::Row row;
		row.pid = 42; row.gpuPct = 37.5; s.rows.append(row);
		model.update(s);
		QCOMPARE(model.roleNames().value(ProcessModel::GpuPctRole), QByteArray("gpuPct"));
		QCOMPARE(model.data(model.index(0, 0), ProcessModel::GpuPctRole).toDouble(), 37.5);
		QSignalSpy changes(&model, &QAbstractItemModel::dataChanged);
		s.rows[0].gpuPct = -1;
		row.pid = 43; s.rows.append(row); // keep GPU column visible
		model.update(s);
		QCOMPARE(changes.size(), 1);
		QCOMPARE(model.data(model.index(0, 0), ProcessModel::GpuPctRole).toDouble(), -1.0);
		QVERIFY(!model.data(model.index(0, ProcessModel::GpuCol), Qt::DisplayRole).isValid());
	}
	void rejectedActionsKeepCapturedTargetAndPublishResults() {
		auto& model = ProcessModel::instance();
		ProcSnapshot snapshot;
		ProcSnapshot::Row a, b;
		a.pid = 41; a.startTicks = 100; a.name = "A confirmed"; a.state = 'S';
		b.pid = 42; b.startTicks = 200; b.name = "B selected"; b.state = 'S';
		snapshot.rows = {a, b};
		model.update(snapshot);
		QVERIFY(model.selectIdentity("41:100"));
		const auto captured = model.captureSelectedTarget();
		QVERIFY(model.selectIdentity("42:200"));
		QVERIFY(!model.reniceIdentity("41:100", 20));
		QCOMPARE(model.lastActionResult().value("identity").toString(), "41:100");
		QCOMPARE(model.lastActionResult().value("name").toString(), "A confirmed");
		QSignalSpy results(&model, &ProcessModel::lastActionResultChanged);
		// A is removed/reused between confirmation and acceptance. No real syscall
		// may run in this app-less fixture; rejection is entirely at the row boundary.
		a.startTicks = 101; a.name = "replacement";
		snapshot.rows = {a, b};
		model.update(snapshot);
		QVERIFY(!model.endProcess(captured.value("identity").toString(), captured.value("name").toString()));
		QCOMPARE(results.size(), 1);
		QCOMPARE(model.lastActionResult().value("name").toString(), "A confirmed");
		QCOMPARE(model.lastActionResult().value("identity").toString(), "41:100");
		QCOMPARE(model.lastActionResult().value("phase").toString(), "failed");
		QCOMPARE(model.selectedIdentity(), "42:200");
		snapshot.rows = {b}; model.update(snapshot);
		QVERIFY(!model.endProcess("41:100", "A confirmed"));
		QCOMPARE(model.lastActionResult().value("name").toString(), "A confirmed");
		QVERIFY(!model.endProcess("41:100"));
		QCOMPARE(model.lastActionResult().value("name").toString(), "41");
		QVERIFY(!model.reniceIdentity("41:100", 0));
		QVERIFY(!model.killProcess(41, 15));
		QCOMPARE(model.lastActionResult().value("pid").toULongLong(), qulonglong(41));
		QVERIFY(!model.renice(0, 0));
		QVERIFY(!model.killProcess(std::numeric_limits<quint64>::max(), 15));
		// Current live row is resolved by both numeric wrappers, then input bounds
		// reject before handle acquisition. Result forwarding retains that row name.
		QVERIFY(!model.killProcess(42, -1));
		QCOMPARE(model.lastActionResult().value("identity").toString(), "42:200");
		QCOMPARE(model.lastActionResult().value("name").toString(), "B selected");
		QVERIFY(!model.renice(42, 20));
		QCOMPARE(model.lastActionResult().value("identity").toString(), "42:200");
		QVERIFY(!model.reniceIdentity("42:200", -21));
		QCOMPARE(results.size(), 10);
		b.state = 'Z'; snapshot.rows = {b}; model.update(snapshot);
		QVERIFY(!model.endProcess("42:200", "B selected"));
		QCOMPARE(results.size(), 11);
		QVERIFY(!model.endProcess("42:200"));
		QCOMPARE(model.lastActionResult().value("name").toString(), "B selected");
		QCOMPARE(results.size(), 12);
		const auto last = model.lastActionResult();
		model.update(ProcSnapshot{});
		QCOMPARE(model.lastActionResult(), last);
	}
	void selectionIdentityAndReplies() {
		auto& model = ProcessModel::instance();
		model.update({});
		ProcSnapshot snapshot;
		ProcSnapshot::Row a, b;
		a.pid = 42; a.startTicks = 9007199254740993ULL; a.name = "row A"; a.state = 'S';
		b.pid = 43; b.startTicks = 0; b.name = "row B"; b.state = 'I';
		snapshot.rows = {a, b}; model.update(snapshot);
		QCOMPARE(model.roleNames().value(ProcessModel::IdentityRole), QByteArray("identity"));
		QCOMPARE(model.data(model.index(0, 0), ProcessModel::IdentityRole).toString(), QString("42:9007199254740993"));
		QSignalSpy identities(&model, &ProcessModel::selectedIdentityChanged);
		QSignalSpy pids(&model, &ProcessModel::selectedPidChanged);
		QSignalSpy details(&model, &ProcessModel::detailChanged);
		QSignalSpy files(&model, &ProcessModel::openFilesChanged);
		QVERIFY(model.selectIdentity("42:9007199254740993"));
		QCOMPARE(identities.size(), 1); QCOMPARE(pids.size(), 1);
		QCOMPARE(details.size(), 1); QCOMPARE(files.size(), 1);
		const auto captured = model.captureSelectedTarget();
		QCOMPARE(captured.value("identity").toString(), model.selectedIdentity());
		QCOMPARE(captured.value("name").toString(), QString("row A"));
		QCOMPARE(captured.value("pid").toULongLong(), quint64(42));
		ProcDetailSnapshot detail;
		detail.pid = a.pid; detail.startTicks = a.startTicks; detail.generation = model.m_selectionGeneration;
		detail.valid = true; detail.state = 'S'; detail.name = "async A"; detail.status = "sleeping";
		detail.elapsed = "1h"; detail.parent = "parent"; detail.ppid = 1; detail.memBytes = 4096; detail.threads = 2;
		OpenFilesSnapshot reply;
		reply.pid = a.pid; reply.startTicks = a.startTicks; reply.generation = model.m_openFilesGeneration;
		reply.valid = true; reply.files = {"/fixture/A"};
		model.detailUpdated(detail); model.openFilesUpdated(reply);
		QVERIFY(model.detailValid()); QCOMPARE(model.detailName(), QString("async A"));
		QVERIFY(model.openFilesValid()); QCOMPARE(model.openFiles(), reply.files);
		QCOMPARE(model.captureSelectedTarget().value("name").toString(), QString("row A"));
		model.setSelectedPid(42);
		QCOMPARE(identities.size(), 1); // no new request for the same incarnation
		QVERIFY(model.selectIdentity("43:0"));
		QVERIFY(!model.detailValid()); QVERIFY(!model.openFilesValid()); QVERIFY(model.openFilesError().isEmpty());
		QVERIFY(model.detailName().isEmpty()); QVERIFY(model.detailStatus().isEmpty());
		QVERIFY(model.detailElapsed().isEmpty()); QVERIFY(model.detailParent().isEmpty()); QVERIFY(model.detailState().isEmpty());
		QCOMPARE(model.detailPpid(), quint64(0)); QCOMPARE(model.detailMemBytes(), quint64(0)); QCOMPARE(model.detailThreads(), quint64(0));
		QVERIFY(model.openFiles().isEmpty());
		const auto afterB = details.size(); const auto filesAfterB = files.size();
		model.detailUpdated(detail); model.openFilesUpdated(reply);
		QCOMPARE(details.size(), afterB); QCOMPARE(files.size(), filesAfterB);
		QVERIFY(model.selectIdentity("42:9007199254740993"));
		const auto afterA = details.size(); const auto filesAfterA = files.size();
		model.detailUpdated(detail); model.openFilesUpdated(reply); // A->B->A rejects both earlier generations
		QCOMPARE(details.size(), afterA); QCOMPARE(files.size(), filesAfterA);
		detail.generation = model.m_selectionGeneration; model.detailUpdated(detail);
		reply.generation = model.m_openFilesGeneration; model.openFilesUpdated(reply);
		QVERIFY(model.detailValid()); QVERIFY(model.openFilesValid());
		auto wrongDetail = detail; ++wrongDetail.startTicks; wrongDetail.name = "wrong incarnation";
		auto wrongFiles = reply; ++wrongFiles.startTicks; wrongFiles.files = {"wrong incarnation"};
		model.detailUpdated(wrongDetail); model.openFilesUpdated(wrongFiles);
		QCOMPARE(model.detailName(), QString("async A")); QCOMPARE(model.openFiles(), reply.files);
		model.requestOpenFiles(42);
		const auto beforeStale = files.size(); model.openFilesUpdated(reply);
		QCOMPARE(files.size(), beforeStale);
		reply.generation = model.m_openFilesGeneration; reply.files.clear(); model.openFilesUpdated(reply);
		QVERIFY(model.openFilesValid()); QVERIFY(model.openFiles().isEmpty()); QVERIFY(model.openFilesError().isEmpty());
		reply.valid = false; reply.error = "permission denied"; reply.files = {"must not leak"}; model.openFilesUpdated(reply);
		QVERIFY(!model.openFilesValid()); QVERIFY(model.openFiles().isEmpty());
		QCOMPARE(model.openFilesError(), QString("permission denied"));
		detail.valid = false; model.detailUpdated(detail); QVERIFY(model.detailName().isEmpty());
		QVERIFY(model.selectIdentity("")); QVERIFY(model.captureSelectedTarget().isEmpty());
		QVERIFY(model.openFilesError().isEmpty());
	}
	void selectionReuseExitAndScanErrors() {
		auto& model = ProcessModel::instance(); model.update({});
		ProcSnapshot snapshot; ProcSnapshot::Row row;
		row.pid = 42; row.startTicks = 10; row.state = 'S'; row.name = "original";
		snapshot.rows = {row}; snapshot.numpids = snapshot.totalProcs = 1; snapshot.threadsTotal = 2;
		model.update(snapshot); model.setSelectedPid(42);
		QCOMPARE(model.selectedIdentity(), QString("42:10"));
		for (const auto& token : {"0:10", "-1:10", "2147483648:10", "42:-1", "42:18446744073709551616", "42:11", "42:10:1"})
			QVERIFY(!model.selectIdentity(QString::fromLatin1(token)));
		QCOMPARE(model.selectedIdentity(), QString("42:10"));
		ProcSnapshot failed; failed.valid = false; failed.error = "scan failed";
		model.update(failed);
		QCOMPARE(model.rowCount(), 1); QCOMPARE(model.totalProcs(), 1); QCOMPARE(model.selectedIdentity(), QString("42:10"));
		QSignalSpy changes(&model, &QAbstractItemModel::dataChanged);
		QSignalSpy selection(&model, &ProcessModel::selectedIdentityChanged);
		snapshot.rows[0].startTicks = 11; model.update(snapshot);
		QCOMPARE(changes.size(), 1); QCOMPARE(selection.size(), 1);
		QCOMPARE(model.selectedPid(), quint64(0)); QVERIFY(model.captureSelectedTarget().isEmpty());
		QVERIFY(!model.selectIdentity("42:10")); model.setSelectedPid(42);
		QCOMPARE(model.selectedIdentity(), QString("42:11"));
		for (char dead : {'X', 'x', 'Z'}) {
			snapshot.rows[0].state = dead; model.update(snapshot);
			QVERIFY(model.selectedIdentity().isEmpty()); QVERIFY(!model.selectIdentity("42:11"));
			model.setSelectedPid(42); QCOMPARE(model.selectedPid(), quint64(0));
			snapshot.rows[0].state = 'S'; model.update(snapshot); model.setSelectedPid(42);
		}
		ProcDetailSnapshot detail;
		detail.pid = 42; detail.startTicks = 11; detail.generation = model.m_selectionGeneration;
		detail.state = 'S'; detail.valid = true; detail.name = "exiting";
		model.detailUpdated(detail); QVERIFY(model.detailValid());
		QSignalSpy detailChanges(&model, &ProcessModel::detailChanged);
		QSignalSpy fileChanges(&model, &ProcessModel::openFilesChanged);
		model.update({});
		QCOMPARE(model.rowCount(), 0); QCOMPARE(model.totalProcs(), 0); QCOMPARE(model.threadsTotal(), quint64(0));
		QVERIFY(model.selectedIdentity().isEmpty()); QVERIFY(model.captureSelectedTarget().isEmpty());
		QVERIFY(!model.detailValid()); QVERIFY(model.detailName().isEmpty());
		QCOMPARE(detailChanges.size(), 1); QCOMPARE(fileChanges.size(), 1);
		row.pid = std::numeric_limits<quint64>::max(); snapshot.rows = {row}; model.update(snapshot);
		QVERIFY(model.data(model.index(0, 0), ProcessModel::IdentityRole).toString().isEmpty());
		model.setSelectedPid(row.pid); QCOMPARE(model.selectedPid(), quint64(0));
		model.update({});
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
	void diskRates() {
		for (const double elapsed : {1.0, 2.0, 7.5}) {
			Disk::CounterSample sample;
			QCOMPARE(Disk::counterRate(sample, 100, 10, 1), 0LL);
			QCOMPARE(Disk::counterRate(sample, 100 + uint64_t(1024 * elapsed), 10 + elapsed, 1), 1024LL);
		}
		Disk::CounterSample sectors, bytes;
		Disk::counterRate(sectors, 10, 1, 512); Disk::counterRate(bytes, 5120, 1, 1);
		QCOMPARE(Disk::counterRate(sectors, 14, 3, 512), 1024LL);
		QCOMPARE(Disk::counterRate(bytes, 7168, 3, 1), 1024LL);
		QCOMPARE(Disk::counterRate(bytes, 20, 4, 1), 0LL);
		QCOMPARE(Disk::counterRate(bytes, 30, 4, 1), 0LL);
		QCOMPARE(Disk::counterRate(bytes, 40, 3, 1), 0LL);
		bytes = {};
		QCOMPARE(Disk::counterRate(bytes, 9000, 20, 1), 0LL);
		QCOMPARE(Disk::counterRate(bytes, 10000, 22, 1), 500LL);
		Disk::CounterSample large;
		Disk::counterRate(large, 0, 1, 512);
		QCOMPARE(Disk::counterRate(large, std::numeric_limits<uint64_t>::max(), 2, 512), std::numeric_limits<long long>::max());
	}
	void diskCollectorPaths() {
		QTemporaryDir directory;
		QVERIFY(directory.isValid());
		const QString path = directory.filePath("stat");
		Disk::disk_info block;
		block.stat = path.toStdString();
		QVERIFY(writeFixture(path, blockCounters(10, 20)));
		QVERIFY(Disk::collectDiskIo(block, false, 1));
		QCOMPARE(block.io_read.back(), 0LL);
		QVERIFY(writeFixture(path, blockCounters(14, 28, 200)));
		QVERIFY(Disk::collectDiskIo(block, false, 3));
		QCOMPARE(block.io_read.back(), 1024LL);
		QCOMPARE(block.io_write.back(), 2048LL);
		QCOMPARE(block.io_activity.back(), 10LL);
		QVERIFY(writeFixture(path, "truncated\n"));
		QVERIFY(!Disk::collectDiskIo(block, false, 4));
		QCOMPARE(block.io_read.back(), 0LL);
		QCOMPARE(block.io_write.back(), 0LL);
		QVERIFY(writeFixture(path, blockCounters(100, 100)));
		QVERIFY(Disk::collectDiskIo(block, false, 10));
		QCOMPARE(block.io_read.back(), 0LL);
		QVERIFY(writeFixture(path, blockCounters(104, 108)));
		Disk::disk_info other;
		other.stat = path.toStdString();
		QVERIFY(Disk::collectDiskIo(other, false, 11));
		QVERIFY(Disk::collectDiskIo(block, false, 12));
		QCOMPARE(block.io_read.back(), 1024LL);
		QVERIFY(writeFixture(path, blockCounters(1, 1)));
		QVERIFY(Disk::collectDiskIo(block, false, 13));
		QCOMPARE(block.io_read.back(), 0LL);
		for (int i = 0; i < VostopHistoryDepth + 1; ++i)
			QVERIFY(Disk::collectDiskIo(block, false, 14 + i));
		QCOMPARE(block.io_read.size(), size_t(VostopHistoryDepth));
		QCOMPARE(block.io_write.size(), size_t(VostopHistoryDepth));
		QCOMPARE(block.io_activity.size(), size_t(VostopHistoryDepth));

		const QString first = directory.filePath("objset-1");
		const QString second = directory.filePath("objset-2");
		QVERIFY(writeFixture(first, zfsCounters(100, 200)));
		QVERIFY(writeFixture(second, zfsCounters(500, 700)));
		Disk::disk_info dataset, pool;
		dataset.fstype = pool.fstype = "zfs";
		dataset.stat = first.toStdString(); pool.stat = directory.path().toStdString();
		QVERIFY(Disk::collectDiskIo(dataset, false, 1));
		QVERIFY(Disk::collectDiskIo(pool, true, 1));
		QVERIFY(writeFixture(first, zfsCounters(2148, 4296)));
		QVERIFY(writeFixture(second, zfsCounters(2548, 4796)));
		QVERIFY(Disk::collectDiskIo(dataset, false, 3));
		QVERIFY(Disk::collectDiskIo(pool, true, 3));
		QCOMPARE(dataset.io_read.back(), 1024LL);
		QCOMPARE(dataset.io_write.back(), 2048LL);
		QCOMPARE(pool.io_read.back(), 2048LL); // sum raw counters, normalize once
		QCOMPARE(pool.io_write.back(), 4096LL);
		QVERIFY(writeFixture(second, "bad\n"));
		QVERIFY(!Disk::collectDiskIo(pool, true, 4));
		QCOMPARE(pool.io_read.back(), 0LL);
		QVERIFY(writeFixture(second, zfsCounters(5000, 6000)));
		QVERIFY(Disk::collectDiskIo(pool, true, 8));
		QCOMPARE(pool.io_read.back(), 0LL);
		QVERIFY(QFile::remove(first));
		QVERIFY(!Disk::collectDiskIo(dataset, false, 9));
		QCOMPARE(dataset.io_read.back(), 0LL);
		dataset.stat = second.toStdString();
		QVERIFY(Disk::collectDiskIo(dataset, false, 10));
		QCOMPARE(dataset.io_read.back(), 0LL);
		pool.stat = directory.filePath("missing-pool").toStdString();
		QVERIFY(!Disk::collectDiskIo(pool, true, 10));
		QCOMPARE(pool.io_read.back(), 0LL);
	}
};
// No application/event dispatcher: fixture updates cannot boot collectors.
QTEST_APPLESS_MAIN(CollectorContracts)
#include "contracts.moc"
