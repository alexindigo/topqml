#include "ProcessActions.h"
#include "../collect/ProcStat.h"

#include <cerrno>
#include <poll.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {
class LinuxProcessSyscalls final : public ProcessSyscalls {
public:
	Handle open(pid_t pid) override {
#ifdef SYS_pidfd_open
		const int fd = static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
		const int error = fd < 0 ? errno : 0;
		return {fd, error};
#else
		(void)pid;
		return {-1, ENOSYS};
#endif
	}
	IdentityRead readIdentity(pid_t pid) override {
		// Independent of Shared::procPath and collector initialization.
		int error = 0;
		const auto stat = Proc::readStatAt("/proc", pid, &error);
		if (!stat) return {{}, '0', error};
		return {stat->identity, stat->state, 0};
	}
	int sendSignal(int fd, int signal) override {
#ifdef SYS_pidfd_send_signal
		const int rc = static_cast<int>(::syscall(SYS_pidfd_send_signal, fd, signal, nullptr, 0));
		return rc < 0 ? errno : 0;
#else
		(void)fd; (void)signal;
		return ENOSYS;
#endif
	}
	Liveness liveness(int fd) override {
		pollfd event{fd, POLLIN, 0};
		int rc;
		do { rc = ::poll(&event, 1, 0); } while (rc < 0 && errno == EINTR);
		if (rc < 0) return {false, errno};
		if (event.revents & POLLNVAL) return {false, EBADF};
		if (event.revents & POLLERR) return {false, EIO};
		return {(event.revents & (POLLIN | POLLHUP)) == 0, 0};
	}
	int setPriority(pid_t pid, int priority) override {
		const int rc = ::setpriority(PRIO_PROCESS, pid, priority);
		return rc < 0 ? errno : 0;
	}
	void close(int fd) override { ::close(fd); }
};
}

std::unique_ptr<ProcessSyscalls> makeLinuxProcessSyscalls() {
	return std::make_unique<LinuxProcessSyscalls>();
}
