#include <QtTest>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include "ProcessActions.h"
#include "collect/ProcStat.h"
#include "collect/cpu_mem.h"
#include "collect/proc.h"
#include <algorithm>
#include <csignal>
#include <unistd.h>

namespace {
// Only these test-owned QProcess children are ever terminated by this fixture.
class OwnedChild {
public:
	QProcess process;
	~OwnedChild() {
		if (process.state() != QProcess::NotRunning) {
			process.kill();
			process.waitForFinished(5000);
		}
	}
	bool start(const QString& mode, const QString& heldFile) {
		process.start(QCoreApplication::applicationFilePath(), {"--owned-child", mode, heldFile});
		if (!process.waitForStarted(5000)) return false;
		QByteArray output = process.readAllStandardOutput();
		while (!output.contains("READY\n")) {
			if (!process.waitForReadyRead(5000)) return false;
			output += process.readAllStandardOutput();
		}
		return true;
	}
	ProcessActions::Target target(const QString& name) const {
		const auto stat = Proc::readStatAt("/proc", process.processId());
		if (!stat) return {};
		return {QString::fromStdString(Proc::identityToken(stat->identity)), quint64(stat->identity.pid), name, true};
	}
};

class ProcRootScope {
public:
	const std::filesystem::path previous = Shared::procPath;
	explicit ProcRootScope(const std::filesystem::path& root) { Shared::procPath = root; }
	~ProcRootScope() { Shared::procPath = previous; }
};

int runOwnedChild(const QStringList& args) {
	if (args.size() != 4) return 2;
	if (std::signal(SIGTERM, args.at(2) == "ignore" ? SIG_IGN : SIG_DFL) == SIG_ERR) return 3;
	QFile held(args.at(3));
	if (!held.open(QIODevice::ReadOnly)) return 4;
	if (::write(STDOUT_FILENO, "READY\n", 6) != 6) return 5;
	for (;;) ::pause();
}
}

class LinuxProcessActionTests : public QObject {
	Q_OBJECT
private slots:
	void ownedChildrenExitAndEscalateIndependently() {
		QTemporaryDir directory;
		QVERIFY(directory.isValid());
		const auto heldPath = directory.filePath("held file.txt");
		QFile held(heldPath);
		QVERIFY(held.open(QIODevice::WriteOnly));
		held.close();
		OwnedChild responsive, ignoring, unaffected;
		QVERIFY(responsive.start("respond", heldPath));
		QVERIFY(ignoring.start("ignore", heldPath));
		QVERIFY(unaffected.start("respond", heldPath));
		const auto a = responsive.target("responsive A");
		const auto b = ignoring.target("ignoring B");
		const auto c = unaffected.target("unaffected C");
		QVERIFY(a.represented && b.represented && c.represented);
		{
			ProcRootScope root("/proc");
			const auto files = Proc::open_files(*Proc::parseIdentity(b.identity.toStdString()));
			QVERIFY2(files.valid, files.error.c_str());
			QVERIFY(std::find(files.files.begin(), files.files.end(), heldPath.toStdString()) != files.files.end());
		}
		// No engine or Shared initialization: production actions must use real /proc.
		ProcRootScope unavailable(directory.filePath("not-proc").toStdString());
		ProcessActions actions;
		QList<QVariantMap> results;
		connect(&actions, &ProcessActions::resultChanged, &actions, [&] { results.append(actions.lastResult()); });
		QVERIFY2(actions.renice(c, 19), qPrintable(actions.lastResult().value("message").toString()));
		const auto reprioritized = Proc::readStatAt("/proc", c.pid);
		QVERIFY(reprioritized.has_value());
		QCOMPARE(reprioritized->nice, int64_t(19));
		QVERIFY2(actions.beginEnd(a), qPrintable(actions.lastResult().value("message").toString()));
		QVERIFY2(actions.beginEnd(b), qPrintable(actions.lastResult().value("message").toString()));
		// Real notifier and real 3000 ms timer exercise the production adapter. Timeout
		// bounds waiting for completion; no elapsed-time performance assertion.
		QTRY_VERIFY_WITH_TIMEOUT(hasPhase(results, a.identity, "exited"), 10000);
		QTRY_VERIFY_WITH_TIMEOUT(hasPhase(results, b.identity, "exited"), 10000);
		QVERIFY(hasMessage(results, a.identity, "TERM sent"));
		QVERIFY(!hasMessage(results, a.identity, "KILL sent"));
		QVERIFY(hasMessage(results, b.identity, "KILL sent"));
		QTRY_COMPARE(responsive.process.state(), QProcess::NotRunning);
		QTRY_COMPARE(ignoring.process.state(), QProcess::NotRunning);
		const auto survivor = Proc::readStatAt("/proc", c.pid);
		QVERIFY(survivor && Proc::isLiveState(survivor->state));
		QVERIFY(survivor->identity == *Proc::parseIdentity(c.identity.toStdString()));
		QVERIFY(!actions.beginEnd(a));
		QCOMPARE(actions.lastResult().value("phase").toString(), "failed");
		QCOMPARE(actions.lastResult().value("name").toString(), "responsive A");
		QCOMPARE(Shared::procPath, std::filesystem::path(directory.filePath("not-proc").toStdString()));
	}
private:
	static bool hasPhase(const QList<QVariantMap>& results, const QString& identity, const QString& phase) {
		return std::any_of(results.begin(), results.end(), [&](const auto& result) {
			return result.value("identity").toString() == identity && result.value("phase").toString() == phase;
		});
	}
	static bool hasMessage(const QList<QVariantMap>& results, const QString& identity, const QString& text) {
		return std::any_of(results.begin(), results.end(), [&](const auto& result) {
			return result.value("identity").toString() == identity && result.value("message").toString().contains(text);
		});
	}
};

int main(int argc, char** argv) {
	QCoreApplication application(argc, argv);
	if (application.arguments().contains("--owned-child")) return runOwnedChild(application.arguments());
	LinuxProcessActionTests tests;
	return QTest::qExec(&tests, argc, argv);
}
#include "process_actions_linux.moc"
