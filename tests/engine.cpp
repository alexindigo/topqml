#include <QtTest>
#include <QTemporaryDir>
#include <QFile>
#include <QScopeGuard>
#include <atomic>
#include <memory>
#include "../src/backend/TopEngine.cpp"
#include "../src/collect/cpu_mem.h"
#include "../src/collect/ProcStat.h"

static void queueTick() {
	QMetaObject::invokeMethod(QCoreApplication::instance(), [] {
		QMetaObject::invokeMethod(engine().worker, "tick", Qt::QueuedConnection);
	}, Qt::QueuedConnection);
}

class CollectorEngineTest : public QObject {
	Q_OBJECT
private slots:
	void earlyAndRepeatedOpenFiles() {
		// A named file: QTemporaryFile uses O_TMPFILE, whose descriptor the
		// kernel reports as "#inode (deleted)" even after it is given a name.
		QTemporaryDir directory; QVERIFY(directory.isValid());
		QFile fixture(directory.filePath("held-open")); QVERIFY(fixture.open(QIODevice::WriteOnly));
		const quint64 pid = QCoreApplication::applicationPid();
		// Shared::procPath is initialized by worker startup, which has not happened yet.
		QFile ownStat(QString("/proc/%1/stat").arg(pid)); QVERIFY(ownStat.open(QIODevice::ReadOnly));
		const auto stat = Proc::parseStat(ownStat.readAll().toStdString()); QVERIFY(stat);
		ownStat.close();
		const auto identity = stat->identity;
		// A saved Pause is already in effect when the engine starts. It
		// freezes membership after the first scan, not an empty startup list.
		auto* config = TopConfig::instance();
		const auto restorePause = qScopeGuard([config] { config->set_pauseProcList(false); });
		config->set_pauseProcList(true);
		// Requests queued before engine wiring must reach the one real worker.
		TopEngine::selectProcess(identity, 50);
		TopEngine::requestOpenFiles(identity, 51);
		auto& model = ProcessModel::instance();
		auto workerReply = std::make_shared<std::atomic<bool>>(false);
		auto* worker = engine().worker;
		// Finish startup before observing ordered ticks; explicit ticks avoid timing races.
		QMetaObject::invokeMethod(worker, &CollectorWorker::stop, Qt::BlockingQueuedConnection);
		// Both delivery and inspection of these lists belong to the test thread.
		QList<OpenFilesSnapshot> rawReplies;
		QList<ProcDetailSnapshot> rawDetails;
		QStringList order;
		QObject observer;
		QObject::connect(worker, &CollectorWorker::openFilesUpdated, &observer,
			[&rawReplies](const OpenFilesSnapshot& reply) { rawReplies.append(reply); }, Qt::QueuedConnection);
		const auto processConnection = QObject::connect(worker, &CollectorWorker::procUpdated, &observer,
			[&order](const ProcSnapshot&) { order.append("process"); }, Qt::QueuedConnection);
		const auto detailConnection = QObject::connect(worker, &CollectorWorker::procDetailUpdated, &observer,
			[&order, &rawDetails](const ProcDetailSnapshot& detail) {
				rawDetails.append(detail);
				order.append("detail");
			}, Qt::QueuedConnection);
		const auto connection = QObject::connect(worker, &CollectorWorker::openFilesUpdated,
			&observer, [workerReply, worker](const OpenFilesSnapshot&) {
				*workerReply = QThread::currentThread() == worker->thread()
					&& QThread::currentThread() != QCoreApplication::instance()->thread();
			}, Qt::DirectConnection);
		QTRY_COMPARE(rawReplies.size(), 1);
		QVERIFY(config->pauseProcList());
		QVERIFY(model.totalProcs() > 0);
		const auto early = rawReplies.first();
		QCOMPARE(early.pid, pid); QCOMPARE(early.startTicks, quint64(identity.startTicks)); QCOMPARE(early.generation, quint64(51));
		QVERIFY(early.valid); QVERIFY(early.error.isEmpty()); QVERIFY(early.files.contains(fixture.fileName()));
		QTRY_VERIFY(workerReply->load());
		queueTick();
		QTRY_VERIFY(!rawDetails.isEmpty() && rawDetails.last().generation == 50);
		const auto selectedDetail = rawDetails.last();
		QVERIFY(selectedDetail.valid); QCOMPARE(selectedDetail.pid, pid); QCOMPARE(selectedDetail.startTicks, quint64(identity.startTicks));
		QTRY_VERIFY(!order.isEmpty() && order.last() == "detail");
		for (int i = 0; i < order.size(); ++i) QCOMPARE(order.at(i), i % 2 == 0 ? QString("process") : QString("detail"));
		model.requestOpenFiles(pid); // PID wrapper resolves a live row even without selection.
		QTRY_COMPARE(rawReplies.size(), 2);
		QCOMPARE(rawReplies.last().startTicks, quint64(identity.startTicks));
		QVERIFY(model.selectedIdentity().isEmpty()); QVERIFY(model.openFiles().isEmpty());
		model.setSelectedPid(pid);
		QCOMPARE(model.selectedIdentity(), QString::fromStdString(Proc::identityToken(identity)));
		QTRY_VERIFY(model.openFilesValid());
		QVERIFY(model.openFiles().contains(fixture.fileName()));
		queueTick();
		QTRY_VERIFY(model.detailValid());
		model.requestOpenFiles(pid);
		QVERIFY(!model.openFilesValid());
		QTRY_VERIFY(model.openFilesValid());
		QVERIFY(model.openFiles().contains(fixture.fileName()));
		const auto count = rawReplies.size();
		TopEngine::requestOpenFiles({identity.pid, identity.startTicks + 1}, 90);
		QTRY_COMPARE(rawReplies.size(), count + 1);
		const auto stale = rawReplies.last();
		QVERIFY(!stale.valid); QVERIFY(stale.files.isEmpty()); QVERIFY(!stale.error.isEmpty());
		QCOMPARE(stale.generation, quint64(90));
		QVERIFY(model.openFiles().contains(fixture.fileName())); // mismatched reply cannot clear current files
		TopEngine::selectProcess({identity.pid, identity.startTicks + 1}, 91);
		queueTick();
		QTRY_COMPARE(rawDetails.last().generation, quint64(91));
		QVERIFY(!rawDetails.last().valid);
		QVERIFY(model.detailValid()); // stale selection reply is ignored, too
		model.setSelectedPid(0);
		QObject::disconnect(connection);
		QObject::disconnect(processConnection);
		QObject::disconnect(detailConnection);
	}
	void successfulEmptyAndFailedScans() {
		QTemporaryDir fixture; QVERIFY(fixture.isValid());
		QFile stat(fixture.filePath("stat")); QVERIFY(stat.open(QIODevice::WriteOnly));
		QVERIFY(stat.write("cpu 1000 0 0 0 0 0 0 0\n") > 0); stat.close();
		QFile meminfo(fixture.filePath("meminfo")); QVERIFY(meminfo.open(QIODevice::WriteOnly));
		const QByteArray memory = "MemTotal: 102400 kB\nMemFree: 51200 kB\nMemAvailable: 76800 kB\n"
			"Cached: 25600 kB\nSwapTotal: 0 kB\nSwapFree: 0 kB\n";
		QCOMPARE(meminfo.write(memory), qint64(memory.size())); meminfo.close();
		auto* worker = engine().worker;
		QMetaObject::invokeMethod(worker, &CollectorWorker::stop, Qt::BlockingQueuedConnection);
		auto& model = ProcessModel::instance();
		ProcSnapshot represented; ProcSnapshot::Row row;
		row.pid = 42; row.startTicks = 10; row.state = 'S'; row.name = "retained on error";
		represented.rows = {row}; model.update(represented);
		QList<ProcSnapshot> snapshots;
		QObject observer;
		QObject::connect(worker, &CollectorWorker::procUpdated, &observer,
			[&snapshots](const ProcSnapshot& snapshot) { snapshots.append(snapshot); }, Qt::QueuedConnection);
		const auto collectAt = [worker](const QString& root) {
			QMetaObject::invokeMethod(worker, [worker, root] {
				const auto previous = Shared::procPath;
				const auto restore = qScopeGuard([previous] { Shared::procPath = previous; });
				Shared::procPath = root.toStdString();
				QMetaObject::invokeMethod(worker, "tick", Qt::DirectConnection);
			}, Qt::BlockingQueuedConnection);
		};
		// CPU/memory succeed; absent uptime fails specifically inside Proc::collect.
		collectAt(fixture.path());
		QTRY_COMPARE(snapshots.size(), 1);
		const auto failed = snapshots.first();
		QVERIFY(!failed.valid); QVERIFY(failed.error.contains("uptime", Qt::CaseInsensitive));
		// Drain the queued model update before checking retention.
		QCoreApplication::sendPostedEvents(&model, QEvent::MetaCall);
		QCOMPARE(model.rowCount(), 1);
		QCOMPARE(model.data(model.index(0, 0), ProcessModel::NameRole).toString(), QString("retained on error"));
		QFile uptime(fixture.filePath("uptime")); QVERIFY(uptime.open(QIODevice::WriteOnly));
		QVERIFY(uptime.write("1000.0 0.0\n") > 0); uptime.close();
		collectAt(fixture.path());
		QTRY_COMPARE(snapshots.size(), 2);
		const auto empty = snapshots.at(1);
		QVERIFY(empty.valid); QVERIFY(empty.error.isEmpty()); QVERIFY(empty.rows.isEmpty());
		QTRY_COMPARE(model.rowCount(), 0);
	}
};
QTEST_GUILESS_MAIN(CollectorEngineTest)
#include "engine.moc"
