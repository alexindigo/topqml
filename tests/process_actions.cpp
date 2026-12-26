#include <QtTest>
#include <QSocketNotifier>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTimer>
#include "ProcessActions.h"
#include "collect/ProcStat.h"
#include <cerrno>
#include <fcntl.h>
#include <map>
#include <limits>
#include <signal.h>
#include <unistd.h>

namespace {
struct FakeState {
	struct Handle { pid_t pid; Proc::Identity openedIdentity; int writer; bool alive = true; };
	struct Signal { int fd; int number; Proc::Identity openedIdentity; };
	std::map<pid_t, ProcessSyscalls::IdentityRead> identities;
	std::map<int, Handle> handles;
	QList<Signal> deliveries;
	QList<QPair<pid_t, int>> priorities;
	QStringList calls;
	int opens = 0, closes = 0;
	int openError = 0, signalError = 0, priorityError = 0, pollError = 0;
	bool replaceOnOpen = false, openAlive = true;
};

class FakeSyscalls final : public ProcessSyscalls {
public:
	explicit FakeSyscalls(std::shared_ptr<FakeState> state) : state(std::move(state)) {}
	Handle open(pid_t pid) override {
		state->calls << "open";
		++state->opens;
		if (state->openError) return {-1, state->openError};
		int ends[2];
		if (::pipe2(ends, O_CLOEXEC | O_NONBLOCK) < 0) return {-1, errno};
		state->handles.emplace(ends[0], FakeState::Handle{pid, state->identities.at(pid).identity, ends[1], state->openAlive});
		if (state->replaceOnOpen) ++state->identities.at(pid).identity.startTicks;
		return {ends[0], 0};
	}
	IdentityRead readIdentity(pid_t pid) override {
		state->calls << "identity";
		const auto found = state->identities.find(pid);
		return found == state->identities.end() ? IdentityRead{{}, '0', ESRCH} : found->second;
	}
	int sendSignal(int fd, int signal) override {
		state->calls << "signal";
		state->deliveries.append({fd, signal, state->handles.at(fd).openedIdentity});
		return state->signalError;
	}
	Liveness liveness(int fd) override {
		state->calls << "live";
		return {state->handles.at(fd).alive, state->pollError};
	}
	int setPriority(pid_t pid, int priority) override {
		state->calls << "priority";
		state->priorities.append({pid, priority});
		return state->priorityError;
	}
	void close(int fd) override {
		state->calls << "close";
		const auto found = state->handles.find(fd);
		if (found == state->handles.end()) qFatal("double close in action owner");
		::close(found->second.writer);
		::close(fd);
		state->handles.erase(found);
		++state->closes;
	}
private:
	std::shared_ptr<FakeState> state;
};

ProcessActions::Target target(pid_t pid, uint64_t ticks = 100, const QString& name = "fixture") {
	return {QString::fromStdString(Proc::identityToken({pid, ticks})), quint64(pid), name, true};
}

struct Fixture {
	std::shared_ptr<FakeState> state = std::make_shared<FakeState>();
	ProcessActions actions{std::make_unique<FakeSyscalls>(state)};
	Fixture() {
		state->identities.emplace(41, ProcessSyscalls::IdentityRead{{41, 100}, 'S', 0});
		state->identities.emplace(42, ProcessSyscalls::IdentityRead{{42, 100}, 'S', 0});
	}
	quint64 id() const { return actions.lastResult().value("operationId").toString().toULongLong(); }
	QString phase() const { return actions.lastResult().value("phase").toString(); }
};
}

class ProcessActionTests : public QObject {
	Q_OBJECT
private slots:
	void explicitStatRootAndErrors() {
		QTemporaryDir root;
		QVERIFY(root.isValid());
		QVERIFY(QDir(root.path()).mkdir("41"));
		const auto path = std::filesystem::path(root.path().toStdString());
		int error = -1;
		QVERIFY(!Proc::readStatAt(path, 0, &error));
		QCOMPARE(error, EINVAL);
		QVERIFY(!Proc::readStatAt(path, 41, &error));
		QCOMPARE(error, ENOENT);
		QFile stat(root.filePath("41/stat"));
		QVERIFY(stat.open(QIODevice::WriteOnly));
		const QByteArray text("41 (name with ) parens) S 1 0 0 0 0 0 0 0 0 0 1 2 0 0 20 0 1 0 0 4096 1\n");
		QCOMPARE(stat.write(text), qint64(text.size()));
		stat.close();
		const auto parsed = Proc::readStatAt(path, 41, &error);
		QVERIFY(parsed.has_value());
		QCOMPARE(error, 0);
		QCOMPARE(parsed->identity.startTicks, uint64_t(0));
		QVERIFY(stat.open(QIODevice::WriteOnly | QIODevice::Truncate));
		QCOMPARE(stat.write("malformed"), qint64(9)); stat.close();
		QVERIFY(!Proc::readStatAt(path, 41, &error));
		QCOMPARE(error, EINVAL);
	}
	void invalidTargetsNeverReachSyscalls() {
		Fixture f;
		QSignalSpy results(&f.actions, &ProcessActions::resultChanged);
		for (const QString& token : {QString("0:1"), QString("-1:1"), QString("2147483648:1"),
			QString("41:18446744073709551616"), QString("41:no"), QString{}}) {
			QVERIFY(!f.actions.beginEnd({token, 0, "confirmed A", true}));
			QCOMPARE(f.phase(), "failed");
			QCOMPARE(f.actions.lastResult().value("identity").toString(), token);
			QCOMPARE(f.actions.lastResult().value("name").toString(), "confirmed A");
		}
		auto missing = target(41); missing.represented = false;
		QVERIFY(!f.actions.beginEnd(missing));
		auto inconsistent = target(41); inconsistent.pid = 42;
		QVERIFY(!f.actions.sendSignal(inconsistent, SIGTERM));
		QCOMPARE(results.size(), 8);
		QCOMPARE(f.state->opens, 0);
		QVERIFY(f.state->deliveries.isEmpty());
	}
	void acquisitionChecksExpectedIdentity() {
		Fixture f;
		f.state->replaceOnOpen = true;
		QVERIFY(!f.actions.beginEnd(target(41)));
		QCOMPARE(f.phase(), "failed");
		QVERIFY(f.actions.lastResult().value("message").toString().contains("identity changed"));
		QVERIFY(f.state->deliveries.isEmpty());
		QCOMPARE(f.state->closes, 1);
		QCOMPARE(f.state->calls, QStringList({"open", "identity", "close"}));
	}
	void zeroAndFullWidthTicksStayExact() {
		for (uint64_t ticks : {uint64_t(0), std::numeric_limits<uint64_t>::max()}) {
			Fixture f;
			f.state->identities.at(41).identity.startTicks = ticks;
			const auto expected = target(41, ticks);
			QVERIFY(f.actions.beginEnd(expected));
			QCOMPARE(f.actions.lastResult().value("identity").toString(), expected.identity);
			QCOMPARE(f.state->deliveries.first().openedIdentity.startTicks, ticks);
		}
	}
	void deadAndUnreadableIdentities() {
		for (char state : {'X', 'x', 'Z'}) {
			Fixture f;
			f.state->identities.at(41).state = state;
			QVERIFY(!f.actions.beginEnd(target(41)));
			QVERIFY(f.state->deliveries.isEmpty());
			QCOMPARE(f.state->closes, 1);
		}
		Fixture f;
		f.state->identities.at(41).error = EACCES;
		QVERIFY(!f.actions.beginEnd(target(41)));
		QVERIFY(f.actions.lastResult().value("message").toString().contains("errno 13"));
		QCOMPARE(f.state->closes, 1);
	}
	void exitedOrUnreadableHandleNeverSignals() {
		for (int error : {0, EIO}) {
			Fixture f;
			f.state->openAlive = false;
			f.state->pollError = error;
			QVERIFY(!f.actions.beginEnd(target(41)));
			QCOMPARE(f.phase(), "failed");
			QVERIFY(f.state->deliveries.isEmpty());
			QCOMPARE(f.state->closes, 1);
		}
	}
	void independentOperationsAndImmutableHandles() {
		Fixture f;
		auto view = std::make_unique<QObject>();
		int observed = 0;
		connect(&f.actions, &ProcessActions::resultChanged, view.get(), [&observed] { ++observed; });
		QVERIFY(f.actions.beginEnd(target(41, 100, "A")));
		const auto a = f.id();
		const auto aFd = f.state->deliveries.last().fd;
		QVERIFY(f.actions.beginEnd(target(42, 100, "B")));
		const auto b = f.id();
		const auto bFd = f.state->deliveries.last().fd;
		QVERIFY(a != b);
		QVERIFY(aFd != bFd);
		QCOMPARE(observed, 4);
		view.reset();
		// The PID now denotes another incarnation, but the held handle still denotes A.
		f.state->identities.at(41).identity.startTicks = 200;
		f.actions.expire(a);
		QCOMPARE(f.state->deliveries.last().fd, aFd);
		QCOMPARE(f.state->deliveries.last().number, SIGKILL);
		QCOMPARE(f.state->deliveries.last().openedIdentity.startTicks, uint64_t(100));
		QCOMPARE(f.actions.lastResult().value("name").toString(), "A");
		QCOMPARE(f.phase(), "signal-sent");
		f.actions.expire(b);
		QCOMPARE(f.state->deliveries.last().fd, bFd);
		QCOMPARE(f.state->deliveries.size(), 4);
		f.actions.expire(a); // No repeated escalation.
		QCOMPARE(f.state->deliveries.size(), 4);
		f.state->handles.at(aFd).alive = false;
		f.actions.observeExit(a);
		QCOMPARE(f.phase(), "exited");
		QCOMPARE(f.state->handles.size(), size_t(1));
		f.state->handles.at(bFd).alive = false;
		f.actions.observeExit(b);
		QCOMPARE(f.state->closes, 2);
		QCOMPARE(observed, 4);
	}
	void duplicateKeepsOriginalTargetAndDeadline() {
		Fixture f;
		QVERIFY(f.actions.beginEnd(target(41, 100, "first name")));
		const auto id = f.id();
		const auto timers = f.actions.findChildren<QTimer*>();
		QCOMPARE(timers.size(), 1);
		QCOMPARE(timers.first()->interval(), 3000);
		QCOMPARE(timers.first()->timerType(), Qt::PreciseTimer);
		QVERIFY(timers.first()->isSingleShot());
		const auto timerId = timers.first()->timerId();
		auto duplicate = target(41, 100, "later name"); duplicate.represented = false;
		QVERIFY(!f.actions.beginEnd(duplicate));
		QCOMPARE(f.id(), id);
		QCOMPARE(f.actions.lastResult().value("name").toString(), "first name");
		QCOMPARE(f.state->opens, 1);
		QCOMPARE(f.state->deliveries.size(), 1);
		QCOMPARE(timers.first()->timerId(), timerId);
		QCOMPARE(f.actions.findChildren<QTimer*>().size(), 1);
		// The original operation still owns expiry; no new operation/deadline was created.
		f.actions.expire(id);
		QCOMPARE(f.state->deliveries.size(), 2);
		QCOMPARE(f.state->deliveries.last().number, SIGKILL);
	}
	void exitCancelsEscalationAndNotifierCompletes() {
		Fixture f;
		QVERIFY(f.actions.beginEnd(target(41)));
		const auto id = f.id();
		const auto fd = f.state->deliveries.first().fd;
		f.actions.observeExit(id); // Spurious wakeup does not finish a live handle.
		QCOMPARE(f.phase(), "signal-sent");
		f.state->handles.at(fd).alive = false;
		const char exited = 1;
		QCOMPARE(::write(f.state->handles.at(fd).writer, &exited, 1), ssize_t(1));
		QTRY_COMPARE(f.phase(), "exited");
		f.actions.expire(id);
		QCOMPARE(f.state->deliveries.size(), 1);
		QCOMPARE(f.state->closes, 1);
		QVERIFY(f.actions.findChildren<QTimer*>().isEmpty());
		QVERIFY(f.actions.findChildren<QSocketNotifier*>().isEmpty());
	}
	void errorsCloseHandlesAndRemainTruthful() {
		for (int error : {ENOSYS, EPERM, ESRCH}) {
			Fixture f;
			f.state->openError = error;
			QVERIFY(!f.actions.beginEnd(target(41)));
			QCOMPARE(f.phase(), "failed");
			QVERIFY(!f.actions.lastResult().value("ok").toBool());
			QVERIFY(f.state->deliveries.isEmpty());
			QCOMPARE(f.state->closes, 0);
		}
		for (int error : {EPERM, ENOSYS, ESRCH}) {
			Fixture f;
			f.state->signalError = error;
			QVERIFY(!f.actions.beginEnd(target(41)));
			QCOMPARE(f.phase(), "failed");
			QCOMPARE(f.state->closes, 1);
			QVERIFY(f.state->handles.empty());
		}
		for (int error : {EPERM, ESRCH}) {
			Fixture f;
			QVERIFY(f.actions.beginEnd(target(41)));
			const auto id = f.id();
			f.state->signalError = error;
			f.actions.expire(id);
			QCOMPARE(f.phase(), error == ESRCH ? "exited" : "failed");
			QCOMPARE(f.state->closes, 1);
			f.actions.expire(id);
			QCOMPARE(f.state->deliveries.size(), 2);
		}
		Fixture f;
		QVERIFY(f.actions.beginEnd(target(41)));
		f.state->pollError = EIO;
		f.actions.expire(f.id());
		QCOMPARE(f.phase(), "failed");
		QCOMPARE(f.state->deliveries.size(), 1);
		QCOMPARE(f.state->closes, 1);
	}
	void ownerDestructionOnlyCloses() {
		auto state = std::make_shared<FakeState>();
		state->identities.emplace(41, ProcessSyscalls::IdentityRead{{41, 100}, 'S', 0});
		{
			ProcessActions actions(std::make_unique<FakeSyscalls>(state));
			QVERIFY(actions.beginEnd(target(41)));
		}
		QCOMPARE(state->deliveries.size(), 1);
		QCOMPARE(state->closes, 1);
		QVERIFY(state->handles.empty());
	}
	void compatibilitySignalsUseHandles() {
		Fixture f;
		QVERIFY(f.actions.sendSignal(target(41), SIGSTOP));
		QCOMPARE(f.state->deliveries.first().number, SIGSTOP);
		QCOMPARE(f.phase(), "signal-sent");
		QCOMPARE(f.state->closes, 1);
		QVERIFY(f.actions.sendSignal(target(41), 0));
		QCOMPARE(f.phase(), "signal-sent");
		const auto opens = f.state->opens;
		QVERIFY(!f.actions.sendSignal(target(41), -1));
		QVERIFY(!f.actions.sendSignal(target(41), NSIG));
		QCOMPARE(f.state->opens, opens);
	}
	void reniceChecksIdentityBoundsAndErrno() {
		Fixture f;
		QVERIFY(!f.actions.renice(target(41), -21));
		QVERIFY(!f.actions.renice(target(41), 20));
		QCOMPARE(f.state->opens, 0);
		QVERIFY(f.actions.renice(target(41), 19));
		QCOMPARE(f.state->priorities, (QList<QPair<pid_t, int>>{{41, 19}}));
		QCOMPARE(f.state->calls, QStringList({"open", "identity", "live", "priority", "close"}));
		QCOMPARE(f.phase(), "accepted");
		f.state->priorityError = EACCES;
		QVERIFY(!f.actions.renice(target(41), -20));
		QCOMPARE(f.phase(), "failed");
		QVERIFY(f.actions.lastResult().value("message").toString().contains("errno 13"));
		f.state->replaceOnOpen = true;
		QVERIFY(!f.actions.renice(target(41), 0));
		QCOMPARE(f.state->priorities.size(), 2);
		QCOMPARE(f.state->closes, 3);
	}
	void resultObserverCanCompleteSynchronously() {
		Fixture f;
		connect(&f.actions, &ProcessActions::resultChanged, &f.actions, [&f] {
			if (f.phase() != "accepted") return;
			f.state->handles.begin()->second.alive = false;
			f.actions.observeExit(f.id());
		});
		QVERIFY(f.actions.beginEnd(target(41)));
		QCOMPARE(f.phase(), "exited");
		QCOMPARE(f.state->deliveries.size(), 1);
		QCOMPARE(f.state->closes, 1);
	}
};

QTEST_GUILESS_MAIN(ProcessActionTests)
#include "process_actions.moc"
