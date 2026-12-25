#pragma once

#include "ProcessIdentity.h"
#include <QObject>
#include <QVariantMap>
#include <map>
#include <memory>

// Errors are captured at the syscall boundary, never read later from errno.
class ProcessSyscalls {
public:
	struct Handle { int fd = -1; int error = 0; };
	struct IdentityRead { Proc::Identity identity; char state = '0'; int error = 0; };
	struct Liveness { bool alive = false; int error = 0; };
	virtual ~ProcessSyscalls() = default;
	virtual Handle open(pid_t pid) = 0;
	virtual IdentityRead readIdentity(pid_t pid) = 0;
	virtual int sendSignal(int fd, int signal) = 0;
	virtual Liveness liveness(int fd) = 0;
	virtual int setPriority(pid_t pid, int priority) = 0;
	virtual void close(int fd) = 0;
};

std::unique_ptr<ProcessSyscalls> makeLinuxProcessSyscalls();

class ProcessActions : public QObject {
	Q_OBJECT
public:
	struct Target {
		QString identity;
		quint64 pid = 0;
		QString name;
		bool represented = false;
	};
	explicit ProcessActions(QObject* parent = nullptr);
	explicit ProcessActions(std::unique_ptr<ProcessSyscalls> syscalls, QObject* parent = nullptr);
	~ProcessActions() override;

	QVariantMap lastResult() const { return m_lastResult; }
	bool beginEnd(Target target);
	bool sendSignal(Target target, int signal);
	bool renice(Target target, int priority);
	// The event handlers are explicit so tests can drive ordering without waiting.
	void expire(quint64 operationId);
	void observeExit(quint64 operationId);

signals:
	void resultChanged();

private:
	struct Operation;
	std::unique_ptr<Operation> makeOperation(Target target);
	bool validate(Operation& operation);
	bool acquire(Operation& operation);
	void publish(const Operation& operation, const QString& phase, bool ok, const QString& message);
	bool fail(const Operation& operation, const QString& message, int error = 0);
	void complete(quint64 operationId, const QString& phase, bool ok, const QString& message, int error = 0);
	std::unique_ptr<ProcessSyscalls> m_syscalls;
	std::map<quint64, std::unique_ptr<Operation>> m_pending;
	quint64 m_nextId = 0;
	QVariantMap m_lastResult;
};
