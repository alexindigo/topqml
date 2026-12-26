#include "ProcessActions.h"
#include "../collect/ProcStat.h"

#include <QSocketNotifier>
#include <QTimer>
#include <cerrno>
#include <cstring>
#include <signal.h>
#include <utility>

namespace {
QString withError(const QString& message, int error) {
	return error ? message + QStringLiteral(": %1 (errno %2)").arg(QString::fromLocal8Bit(std::strerror(error))).arg(error)
		: message;
}
}

struct ProcessActions::Operation {
	const quint64 id;
	const Target target;
	Proc::Identity expected;
	ProcessSyscalls* syscalls;
	int fd = -1;
	QTimer timer;
	std::unique_ptr<QSocketNotifier> notifier;
	bool escalated = false;
	Operation(quint64 id, Target target, ProcessSyscalls* syscalls)
		: id(id), target(std::move(target)), syscalls(syscalls) {}
	~Operation() {
		timer.stop();
		notifier.reset();
		if (fd >= 0) syscalls->close(fd);
	}
};

ProcessActions::ProcessActions(QObject* parent)
	: ProcessActions(makeLinuxProcessSyscalls(), parent) {}

ProcessActions::ProcessActions(std::unique_ptr<ProcessSyscalls> syscalls, QObject* parent)
	: QObject(parent), m_syscalls(std::move(syscalls)) {}

ProcessActions::~ProcessActions() = default;

std::unique_ptr<ProcessActions::Operation> ProcessActions::makeOperation(Target target) {
	if (target.name.isEmpty()) target.name = target.pid ? QString::number(target.pid) : target.identity;
	return std::make_unique<Operation>(++m_nextId, std::move(target), m_syscalls.get());
}

void ProcessActions::publish(const Operation& operation, const QString& phase, bool ok, const QString& message) {
	m_lastResult = {{"operationId", QString::number(operation.id)}, {"identity", operation.target.identity},
		{"pid", QVariant::fromValue(operation.target.pid)}, {"name", operation.target.name},
		{"phase", phase}, {"ok", ok}, {"message", operation.target.name + QStringLiteral(": ") + message}};
	emit resultChanged();
}

bool ProcessActions::fail(const Operation& operation, const QString& message, int error) {
	publish(operation, QStringLiteral("failed"), false, withError(message, error));
	return false;
}

bool ProcessActions::validate(Operation& operation) {
	const auto expected = Proc::parseIdentity(operation.target.identity.toStdString());
	if (!expected || quint64(expected->pid) != operation.target.pid)
		return fail(operation, tr("Invalid process identity"));
	operation.expected = *expected;
	if (!operation.target.represented) return fail(operation, tr("Process is no longer a live model row"));
	return true;
}

bool ProcessActions::acquire(Operation& operation) {
	const auto handle = m_syscalls->open(operation.expected.pid);
	operation.fd = handle.fd;
	if (handle.error || handle.fd < 0) return fail(operation, tr("Cannot open process handle"), handle.error);
	const auto current = m_syscalls->readIdentity(operation.expected.pid);
	if (current.error) return fail(operation, tr("Cannot read process identity"), current.error);
	if (current.identity != operation.expected)
		return fail(operation, tr("Process identity changed"));
	if (!Proc::isLiveState(current.state)) return fail(operation, tr("Process has already exited"));
	const auto live = m_syscalls->liveness(operation.fd);
	if (live.error) return fail(operation, tr("Cannot check process handle"), live.error);
	if (!live.alive) return fail(operation, tr("Process has already exited"));
	return true;
}

bool ProcessActions::beginEnd(Target target) {
	auto operation = makeOperation(std::move(target));
	// Duplicate lookup precedes row validation: retain the first captured name and deadline
	// even when the collector has removed that row while its exit event is still queued.
	const auto expected = Proc::parseIdentity(operation->target.identity.toStdString());
	if (expected && quint64(expected->pid) == operation->target.pid) {
		for (const auto& [id, pending] : m_pending) {
			if (pending->expected == *expected) {
				publish(*pending, QStringLiteral("accepted"), true, tr("End Task already pending"));
				return false;
			}
		}
	}
	if (!validate(*operation) || !acquire(*operation)) return false;
	const int error = m_syscalls->sendSignal(operation->fd, SIGTERM);
	if (error) return fail(*operation, tr("Cannot send TERM"), error);
	const auto id = operation->id;
	operation->timer.setParent(this);
	operation->timer.setSingleShot(true);
	// A coarse timer may fire early, shortening the promised TERM grace period.
	operation->timer.setTimerType(Qt::PreciseTimer);
	operation->timer.setInterval(3000);
	connect(&operation->timer, &QTimer::timeout, this, [this, id] { expire(id); });
	operation->notifier = std::make_unique<QSocketNotifier>(operation->fd, QSocketNotifier::Read, this);
	connect(operation->notifier.get(), &QSocketNotifier::activated, this,
		[this, id](QSocketDescriptor, QSocketNotifier::Type) { observeExit(id); });
	operation->timer.start();
	m_pending.emplace(id, std::move(operation));
	publish(*m_pending.at(id), QStringLiteral("accepted"), true, tr("End Task accepted"));
	// A result observer can drive completion/re-enter the service synchronously.
	const auto found = m_pending.find(id);
	if (found != m_pending.end() && !found->second->escalated)
		publish(*found->second, QStringLiteral("signal-sent"), true, tr("TERM sent; waiting for exit"));
	return true;
}

void ProcessActions::complete(quint64 id, const QString& phase, bool ok, const QString& message, int error) {
	const auto found = m_pending.find(id);
	if (found == m_pending.end()) return;
	auto operation = std::move(found->second);
	m_pending.erase(found);
	operation->timer.stop();
	operation->notifier.reset();
	if (operation->fd >= 0) {
		m_syscalls->close(operation->fd);
		operation->fd = -1;
	}
	publish(*operation, phase, ok, withError(message, error));
}

void ProcessActions::observeExit(quint64 id) {
	const auto found = m_pending.find(id);
	if (found == m_pending.end()) return;
	const auto live = m_syscalls->liveness(found->second->fd);
	if (live.error) complete(id, QStringLiteral("failed"), false, tr("Cannot observe process exit"), live.error);
	else if (!live.alive) complete(id, QStringLiteral("exited"), true, tr("Process exited"));
}

void ProcessActions::expire(quint64 id) {
	observeExit(id);
	const auto found = m_pending.find(id);
	if (found == m_pending.end() || found->second->escalated) return;
	auto& operation = *found->second;
	operation.timer.stop();
	operation.escalated = true;
	const int error = m_syscalls->sendSignal(operation.fd, SIGKILL);
	if (error == ESRCH) complete(id, QStringLiteral("exited"), true, tr("Process exited before KILL"));
	else if (error) complete(id, QStringLiteral("failed"), false, tr("Cannot send KILL"), error);
	else publish(operation, QStringLiteral("signal-sent"), true, tr("KILL sent; waiting for exit"));
}

bool ProcessActions::sendSignal(Target target, int signal) {
	auto operation = makeOperation(std::move(target));
	if (!validate(*operation)) return false;
	if (signal < 0 || signal >= NSIG) return fail(*operation, tr("Invalid signal"));
	if (!acquire(*operation)) return false;
	const int error = m_syscalls->sendSignal(operation->fd, signal);
	if (error) return fail(*operation, tr("Cannot send signal"), error);
	publish(*operation, QStringLiteral("signal-sent"), true,
		signal == 0 ? tr("Signal permission check succeeded") : tr("Signal %1 sent; exit not confirmed").arg(signal));
	return true;
}

bool ProcessActions::renice(Target target, int priority) {
	auto operation = makeOperation(std::move(target));
	if (!validate(*operation)) return false;
	if (priority < -20 || priority > 19) return fail(*operation, tr("Priority must be between -20 and 19"));
	if (!acquire(*operation)) return false;
	// Linux has no pidfd setpriority. A residual PID-reuse race remains between
	// the identity/liveness validation above and this PID-only syscall.
	const int error = m_syscalls->setPriority(operation->expected.pid, priority);
	if (error) return fail(*operation, tr("Cannot change priority"), error);
	publish(*operation, QStringLiteral("accepted"), true, tr("Priority changed to %1").arg(priority));
	return true;
}
