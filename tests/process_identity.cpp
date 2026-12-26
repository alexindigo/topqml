#include <QtTest>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <stdexcept>
#include <atomic>
#include <thread>
#include <utility>
#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#include "TopConfig.h"
#include "collect/ProcStat.h"
#include "collect/proc.h"
#include "collect/cpu_mem.h"
#include "collect/gpu_procs.h"

static bool writeProcFixture(const QString& path, const QByteArray& content) {
	QFile file(path);
	return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(content) == content.size();
}

static QByteArray statFixture(quint64 start, quint64 cpu = 20, const QByteArray& name = "fixture", char state = 'S', quint64 ppid = 1) {
	// Fields 3..24, independently stated in Linux proc_pid_stat order.
	return "42 (" + name + ") " + state + " " + QByteArray::number(ppid)
		+ " 0 0 0 0 0 0 0 0 0 " + QByteArray::number(cpu)
		+ " 0 0 0 20 0 1 0 " + QByteArray::number(start) + " 4096 2\n";
}

// Opening the write end rendezvous with the collector's cmdline read. On any
// early test return, the nonblocking read end releases and joins the writer.
class MetadataReplacement {
public:
	explicit MetadataReplacement(QString processPath)
		: m_path(std::move(processPath)), m_writer(&MetadataReplacement::replace, this) {}
	~MetadataReplacement() { finish(); }
	void finish() {
		if (!m_writer.joinable()) return;
		m_cancelled = true;
		int reader;
		do {
			reader = ::open(QFile::encodeName(m_path + "/cmdline").constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		} while (reader < 0 && errno == EINTR);
		m_writer.join();
		if (reader >= 0) ::close(reader);
	}
	bool replaced() const { return m_replaced; } // read only after finish/join
private:
	void replace() {
		sigset_t blockedSignals;
		sigemptyset(&blockedSignals); sigaddset(&blockedSignals, SIGPIPE);
		if (pthread_sigmask(SIG_BLOCK, &blockedSignals, nullptr) != 0) return;
		int writer;
		do {
			writer = ::open(QFile::encodeName(m_path + "/cmdline").constData(), O_WRONLY | O_CLOEXEC);
		} while (writer < 0 && errno == EINTR);
		if (writer < 0) return;
		if (!m_cancelled) {
			const bool changed = writeProcFixture(m_path + "/stat", statFixture(20, 1, "replacement"));
			const QByteArray metadata("replacement-command");
			m_replaced = changed && ::write(writer, metadata.constData(), metadata.size()) == metadata.size();
		}
		::close(writer);
	}
	QString m_path;
	std::atomic<bool> m_cancelled{false};
	bool m_replaced = false;
	std::thread m_writer;
};

static bool writeDrmFixture(const QString& processPath, quint64 engine, quint64 memory) {
	return writeProcFixture(processPath + "/fdinfo/3", "drm-driver: i915\ndrm-pdev: fixture\ndrm-client-id: 1\ndrm-engine-render: "
		+ QByteArray::number(engine) + " ns\ndrm-resident-vram: " + QByteArray::number(memory) + "\n");
}

// Supply an old stat to the already-open reader, then leave a replacement stat
// at the same path. The second identity read must observe the replacement.
class StatReplacement {
public:
	explicit StatReplacement(QString path) : m_path(std::move(path)), m_writer(&StatReplacement::replace, this) {}
	~StatReplacement() { finish(); }
	void finish() {
		if (!m_writer.joinable()) return;
		m_cancelled = true;
		int reader;
		do { reader = ::open(QFile::encodeName(m_path).constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC); }
		while (reader < 0 && errno == EINTR);
		m_writer.join();
		if (reader >= 0) ::close(reader);
	}
	bool replaced() const { return m_replaced; }
private:
	void replace() {
		sigset_t blockedSignals;
		sigemptyset(&blockedSignals); sigaddset(&blockedSignals, SIGPIPE);
		if (pthread_sigmask(SIG_BLOCK, &blockedSignals, nullptr) != 0) return;
		int writer;
		do { writer = ::open(QFile::encodeName(m_path).constData(), O_WRONLY | O_CLOEXEC); }
		while (writer < 0 && errno == EINTR);
		if (writer < 0) return;
		if (!m_cancelled) {
			const auto old = statFixture(10);
			m_replaced = QFile::remove(m_path) && writeProcFixture(m_path, statFixture(20))
				&& ::write(writer, old.constData(), old.size()) == old.size();
		}
		::close(writer);
	}
	QString m_path;
	std::atomic<bool> m_cancelled{false};
	bool m_replaced = false;
	std::thread m_writer;
};

class ProcessIdentityTests : public QObject {
	Q_OBJECT
	QTemporaryDir m_root;
	std::filesystem::path m_oldRoot, m_oldPasswd;
	long m_oldPage = 0, m_oldClock = 0, m_oldCores = 0;

private slots:
	void initTestCase() {
		QVERIFY(QCoreApplication::instance() == nullptr);
		QVERIFY(m_root.isValid());
		m_oldRoot = Shared::procPath; m_oldPasswd = Shared::passwd_path;
		m_oldPage = Shared::pageSize; m_oldClock = Shared::clkTck; m_oldCores = Shared::coreCount;
		Shared::procPath = m_root.path().toStdString();
		Shared::passwd_path.clear();
		Shared::pageSize = 4096; Shared::clkTck = 100; Shared::coreCount = 1;
	}
	void cleanupTestCase() {
		Shared::procPath = m_oldRoot; Shared::passwd_path = m_oldPasswd;
		Shared::pageSize = m_oldPage; Shared::clkTck = m_oldClock; Shared::coreCount = m_oldCores;
	}
	void init() {
		QVERIFY(QDir(m_root.path() + "/42").removeRecursively());
		TopConfig::setB("pause_proc_list", false);
		TopConfig::setB("proc_filter_kernel", false);
		TopConfig::setB("proc_info_smaps", false);
		TopConfig::setS("proc_filter", "");
		Proc::detailed_pid = 0;
		QVERIFY(writeProcFixture(m_root.path() + "/stat", "cpu 1000 0 0 0 0 0 0 0\n"));
		QVERIFY(writeProcFixture(m_root.path() + "/uptime", "1000.0 0.0\n"));
		QVERIFY(writeProcFixture(m_root.path() + "/meminfo", "MemTotal: 102400 kB\n"));
		QVERIFY(Proc::collect().empty());
		QVERIFY(GpuProcs::collect(false).isEmpty());
		QVERIFY(QDir().mkpath(m_root.path() + "/42"));
		QVERIFY(writeProcFixture(m_root.path() + "/42/cmdline", QByteArray("old\0arg\0", 8)));
		QVERIFY(writeProcFixture(m_root.path() + "/42/status", "Name:\tfixture\nUid:\t0\t0\t0\t0\n"));
	}
	void parseStat() {
		const auto parsed = Proc::parseStat(statFixture(9007199254740993ULL, 77, "a ) (b\nc").toStdString());
		QVERIFY(parsed.has_value());
		QCOMPARE(parsed->identity.pid, pid_t(42));
		QCOMPARE(parsed->identity.startTicks, uint64_t(9007199254740993ULL));
		QCOMPARE(parsed->comm, std::string("a ) (b\nc"));
		QCOMPARE(parsed->state, 'S'); QCOMPARE(parsed->ppid, uint64_t(1));
		QCOMPARE(parsed->userTicks, uint64_t(77)); QCOMPARE(parsed->systemTicks, uint64_t(0));
		QCOMPARE(parsed->nice, int64_t(0)); QCOMPARE(parsed->threads, uint64_t(1));
		QCOMPARE(parsed->rssPages, int64_t(2));
		QVERIFY(Proc::parseStat(statFixture(0).toStdString()).has_value());
		QVERIFY(Proc::isLiveState('I')); QVERIFY(Proc::isLiveState('S'));
		QVERIFY(!Proc::isLiveState('X')); QVERIFY(!Proc::isLiveState('x')); QVERIFY(!Proc::isLiveState('Z'));
	}
	void malformedStat() {
		QVERIFY(!Proc::parseStat("42 (truncated) S 1"));
		QVERIFY(!Proc::parseStat("42 missing-parentheses S 1"));
		QVERIFY(!Proc::parsePid("42suffix")); QVERIFY(!Proc::parsePid("-1"));
		auto text = statFixture(10); text.replace("42 (", "0 (");
		QVERIFY(!Proc::parseStat(text.toStdString()));
		text = statFixture(10); text.replace("42 (", "2147483648 (");
		QVERIFY(!Proc::parseStat(text.toStdString()));
		text = statFixture(10); text.replace("10 4096", "18446744073709551616 4096");
		QVERIFY(!Proc::parseStat(text.toStdString()));
		text = statFixture(10); text.replace("10 4096", "-1 4096");
		QVERIFY(!Proc::parseStat(text.toStdString()));
		text = statFixture(10); text.replace("S 1", "SS 1");
		QVERIFY(!Proc::parseStat(text.toStdString()));
		text = statFixture(10); text.replace("20 0 1 0", "20 bogus 1 0");
		QVERIFY(!Proc::parseStat(text.toStdString()));
		QCOMPARE(Proc::counterDelta(4, 10), uint64_t(0));
		QCOMPARE(Proc::counterDelta(15, 10), uint64_t(5));
	}
	void identityTokens() {
		for (const auto ticks : {uint64_t(0), uint64_t(9007199254740993ULL), UINT64_MAX}) {
			const Proc::Identity expected{42, ticks};
			const auto token = Proc::identityToken(expected);
			const auto parsed = Proc::parseIdentity(token);
			QVERIFY(parsed); QVERIFY(*parsed == expected);
		}
		QCOMPARE(Proc::identityToken({42, 9007199254740993ULL}), std::string("42:9007199254740993"));
		QVERIFY(Proc::identityToken({0, 10}).empty()); QVERIFY(Proc::identityToken({-1, 10}).empty());
		for (const auto* token : {"", "42", ":10", "42:", "0:0", "-1:10", "2147483648:10",
			"42:18446744073709551616", "42:-1", "42:+1", "42:1x", "42:1:2", " 42:1", "42:1 "})
			QVERIFY(!Proc::parseIdentity(token));
	}
	void statReadFailureAfterOpen() {
		// A directory opens for reading on Linux but the read fails, just
		// as an already open proc file can fail when its task disappears.
		QVERIFY(QDir().mkpath(m_root.path() + "/42/stat"));
		int error = 0;
		QVERIFY(!Proc::readStatAt(Shared::procPath, 42, &error));
		QCOMPARE(error, EISDIR);
		const auto result = Proc::open_files({42, 1});
		QVERIFY(!result.valid);
		QVERIFY(result.files.empty());
		QVERIFY(!result.error.empty());
	}
	void openFilesIdentityAndErrors() {
		const auto processPath = m_root.path() + "/42";
		QVERIFY(writeProcFixture(processPath + "/stat", statFixture(0)));
		QVERIFY(QDir().mkpath(processPath + "/fd"));
		auto result = Proc::open_files({42, 0});
		QVERIFY(result.valid); QVERIFY(result.files.empty()); QVERIFY(result.error.empty());
		QVERIFY(QFile::link("/fixture/held-file", processPath + "/fd/3"));
		result = Proc::open_files({42, 0});
		QVERIFY(result.valid); QCOMPARE(result.files, std::vector<std::string>{"/fixture/held-file"});
		for (const auto identity : {Proc::Identity{42, 1}, Proc::Identity{0, 0}, Proc::Identity{-1, 0}}) {
			result = Proc::open_files(identity);
			QVERIFY(!result.valid); QVERIFY(result.files.empty()); QVERIFY(!result.error.empty());
		}
		QVERIFY(writeProcFixture(processPath + "/stat", statFixture(0, 20, "zombie", 'Z')));
		QVERIFY(!Proc::open_files({42, 0}).valid);
		QVERIFY(writeProcFixture(processPath + "/stat", statFixture(0)));
		QVERIFY(QDir(processPath + "/fd").removeRecursively());
		result = Proc::open_files({42, 0});
		QVERIFY(!result.valid); QVERIFY(result.files.empty()); QVERIFY(!result.error.empty());
		QVERIFY(QFile::remove(processPath + "/stat"));
		QVERIFY(!Proc::open_files({42, 0}).valid);
	}
	void openFilesReplacementDuringRead() {
		const auto processPath = m_root.path() + "/42";
		QVERIFY(QDir().mkpath(processPath + "/fd"));
		QVERIFY(QFile::link("/fixture/must-not-publish", processPath + "/fd/3"));
		const auto path = processPath + "/stat";
		QCOMPARE(::mkfifo(QFile::encodeName(path).constData(), 0600), 0);
		StatReplacement replacement(path);
		const auto result = Proc::open_files({42, 10});
		replacement.finish();
		QVERIFY(replacement.replaced());
		QVERIFY(!result.valid); QVERIFY(result.files.empty()); QVERIFY(!result.error.empty());
	}
	void statReplacementCancellation() {
		const auto path = m_root.path() + "/42/stat";
		QCOMPARE(::mkfifo(QFile::encodeName(path).constData(), 0600), 0);
		StatReplacement replacement(path);
		replacement.finish();
		QVERIFY(!replacement.replaced());
	}
	void readStatIdentityAndResidentMemory() {
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(0)));
		const auto stat = Proc::readStat(42);
		QVERIFY(stat); QCOMPARE(stat->identity.startTicks, uint64_t(0));
		QCOMPARE(Proc::collect()[0].mem, uint64_t(8192));
		QVERIFY(!Proc::readStat(0)); QVERIFY(!Proc::readStat(999));
		auto text = statFixture(0); text.replace("4096 2", "4096 -1");
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", text));
		QCOMPARE(Proc::collect()[0].mem, uint64_t(0));
		text = statFixture(0); text.replace("4096 2", "4096 9223372036854775807");
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", text));
		QVERIFY(writeProcFixture(m_root.path() + "/42/statm", "100 3\n"));
		QCOMPARE(Proc::collect()[0].mem, uint64_t(12288));
		text = statFixture(0); text.replace("42 (", "43 (");
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", text));
		QVERIFY(!Proc::readStat(42));
	}
	void reuseAndPartialReads() {
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(10, 500, "old")));
		auto rows = Proc::collect(); QCOMPARE(rows.size(), size_t(1));
		QCOMPARE(rows[0].cpu_s, uint64_t(10)); QCOMPARE(rows[0].cpu_p, 0.0);
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(20, 2, "new")));
		QVERIFY(writeProcFixture(m_root.path() + "/42/cmdline", "new-command"));
		rows = Proc::collect(); QCOMPARE(rows.size(), size_t(1));
		QCOMPARE(rows[0].name, std::string("new")); QCOMPARE(rows[0].cmd, std::string("new-command"));
		QCOMPARE(rows[0].cpu_s, uint64_t(20)); QCOMPARE(rows[0].cpu_p, 0.0);
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", "42 (partial) S 1"));
		QVERIFY(Proc::collect().empty());
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(30)));
		QVERIFY(QFile::remove(m_root.path() + "/42/status"));
		QVERIFY(Proc::collect().empty());
	}
	void aggregateReadFailure() {
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(10)));
		QCOMPARE(Proc::collect().size(), size_t(1));
		QVERIFY(writeProcFixture(m_root.path() + "/stat", "cpu 1 2\n"));
		QVERIFY_EXCEPTION_THROWN(Proc::collect(), std::runtime_error);
		QCOMPARE(Proc::collect(true).size(), size_t(1));
	}
	void identityChangesDuringMetadataRead() {
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(10, 500, "old")));
		QVERIFY(QFile::remove(m_root.path() + "/42/cmdline"));
		QCOMPARE(::mkfifo(QFile::encodeName(m_root.path() + "/42/cmdline").constData(), 0600), 0);
		MetadataReplacement writer(m_root.path() + "/42");
		const auto rows = Proc::collect();
		writer.finish();
		QVERIFY(writer.replaced());
		QVERIFY(rows.empty()); // the old stat plus replacement cmdline is never published
		QVERIFY(QFile::remove(m_root.path() + "/42/cmdline"));
		QVERIFY(writeProcFixture(m_root.path() + "/42/cmdline", "replacement-command"));
		const auto replacement = Proc::collect();
		QCOMPARE(replacement.size(), size_t(1));
		QCOMPARE(replacement[0].cpu_s, uint64_t(20));
		QCOMPARE(replacement[0].name, std::string("replacement"));
		QCOMPARE(replacement[0].cmd, std::string("replacement-command"));
	}
	void metadataWriterCancelsWithoutCollectorRead() {
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(10)));
		QVERIFY(QFile::remove(m_root.path() + "/42/cmdline"));
		QCOMPARE(::mkfifo(QFile::encodeName(m_root.path() + "/42/cmdline").constData(), 0600), 0);
		MetadataReplacement writer(m_root.path() + "/42");
		writer.finish(); // same teardown used when a test returns early
		QVERIFY(!writer.replaced());
		const auto stat = Proc::readStat(42);
		QVERIFY(stat); QCOMPARE(stat->identity.startTicks, uint64_t(10));
	}
	void gpuCacheReuseAndDisappearance() {
		const auto processPath = m_root.path() + "/42";
		QVERIFY(QDir().mkpath(processPath + "/fd"));
		QVERIFY(QDir().mkpath(processPath + "/fdinfo"));
		QCOMPARE(::symlink("/dev/dri/renderD128", QFile::encodeName(processPath + "/fd/3").constData()), 0);
		QVERIFY(writeProcFixture(processPath + "/stat", statFixture(0)));
		QVERIFY(writeDrmFixture(processPath, 100, 400));
		auto gpu = GpuProcs::collect(true);
		QVERIFY(gpu.contains(42)); QCOMPARE(gpu[42].startTicks, quint64(0));
		QCOMPARE(gpu[42].busyPct, 0.0); QCOMPARE(gpu[42].memBytes, quint64(400));
		QVERIFY(writeDrmFixture(processPath, 1000000000000ULL, 400));
		gpu = GpuProcs::collect(true);
		QVERIFY(gpu[42].busyPct > 0.0);
		QCOMPARE(GpuProcs::collect(false)[42].busyPct, gpu[42].busyPct);
		QVERIFY(writeDrmFixture(processPath, 1, 400));
		QCOMPARE(GpuProcs::collect(true)[42].busyPct, 0.0);
		QVERIFY(writeProcFixture(processPath + "/stat", statFixture(20)));
		QVERIFY(GpuProcs::collect(false).isEmpty());
		QVERIFY(GpuProcs::deviceApprox().isEmpty());
		QVERIFY(writeDrmFixture(processPath, 500000000000ULL, 10));
		gpu = GpuProcs::collect(true);
		QCOMPARE(gpu[42].startTicks, quint64(20)); QCOMPARE(gpu[42].busyPct, 0.0);
		QCOMPARE(gpu[42].memBytes, quint64(10));
		QVERIFY(writeDrmFixture(processPath, 1000000000000ULL, 10));
		QVERIFY(GpuProcs::collect(true)[42].busyPct > 0.0);
		QVERIFY(QFile::remove(processPath + "/stat"));
		QVERIFY(GpuProcs::collect(false).isEmpty());
		QVERIFY(GpuProcs::deviceApprox().isEmpty()); QVERIFY(GpuProcs::drmDrivers().isEmpty());
		QVERIFY(writeProcFixture(processPath + "/stat", statFixture(30)));
		QCOMPARE(GpuProcs::collect(true)[42].busyPct, 0.0);
		QVERIFY(writeProcFixture(processPath + "/stat", statFixture(30, 20, "zombie", 'Z')));
		QVERIFY(GpuProcs::collect(false).isEmpty());
	}
	void gpuMergeRequiresLiveMatchingIdentity() {
		const GpuProcs::ProcGpu sample{75.0, 400, true, 0, 9007199254740993ULL};
		QCOMPARE(GpuProcs::matchingBusy(sample, 9007199254740993ULL, 'S'), 75.0);
		QCOMPARE(GpuProcs::matchingBusy(sample, 9007199254740992ULL, 'S'), -1.0);
		QCOMPARE(GpuProcs::matchingBusy(sample, sample.startTicks, 'Z'), -1.0);
		QCOMPARE(GpuProcs::matchingBusy(sample, sample.startTicks, 'X'), -1.0);
		QCOMPARE(GpuProcs::matchingBusy({}, 0, 'S'), -1.0);
	}
	void pauseReuseAndResume() {
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(10, 500, "old")));
		QCOMPARE(Proc::collect().size(), size_t(1));
		TopConfig::setB("pause_proc_list", true);
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(20, 1, "new")));
		auto rows = Proc::collect(); QCOMPARE(rows.size(), size_t(1));
		QCOMPARE(rows[0].cpu_s, uint64_t(10)); QCOMPARE(rows[0].state, 'X');
		QCOMPARE(rows[0].name, std::string("old"));
		QCOMPARE(Proc::collect()[0].state, 'X');
		TopConfig::setB("pause_proc_list", false);
		rows = Proc::collect(); QCOMPARE(rows[0].cpu_s, uint64_t(20));
		QCOMPARE(rows[0].name, std::string("new")); QCOMPARE(rows[0].state, 'S');
	}
	void pausedRefreshExitAndCounterReset() {
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(0, 100)));
		QCOMPARE(Proc::collect().size(), size_t(1));
		TopConfig::setB("pause_proc_list", true);
		QVERIFY(writeProcFixture(m_root.path() + "/stat", "cpu 1100 0 0 0 0 0 0 0\n"));
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(0, 150)));
		auto rows = Proc::collect(); QCOMPARE(rows[0].cpu_p, 50.0);
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(0, 1)));
		rows = Proc::collect(); QCOMPARE(rows[0].cpu_p, 0.0);
		QVERIFY(QFile::remove(m_root.path() + "/42/stat"));
		rows = Proc::collect(); QCOMPARE(rows.size(), size_t(1)); QCOMPARE(rows[0].state, 'X');
		TopConfig::setB("pause_proc_list", false);
		QVERIFY(Proc::collect().empty());
	}
	void kernelReuseAndDetailReset() {
		TopConfig::setB("proc_filter_kernel", true);
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(10, 20, "kernel", 'S', 2)));
		QVERIFY(Proc::collect().empty());
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(20, 20, "user")));
		Proc::detailed_pid = 42;
		QCOMPARE(Proc::collect().size(), size_t(1));
		QCOMPARE(Proc::detailed.entry.cpu_s, uint64_t(20));
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(30, 1, "replacement")));
		Proc::collect();
		QCOMPARE(Proc::detailed.entry.cpu_s, uint64_t(30));
		QCOMPARE(Proc::detailed.cpu_percent.size(), size_t(1));
		QVERIFY(writeProcFixture(m_root.path() + "/42/io", "read_bytes: 100\nwrite_bytes: 200\n"));
		Proc::collect(); QVERIFY(!Proc::detailed.io_read.empty()); QVERIFY(!Proc::detailed.io_write.empty());
		QVERIFY(writeProcFixture(m_root.path() + "/42/io", "read_bytes: 100\n"));
		Proc::collect(); QVERIFY(Proc::detailed.io_read.empty()); QVERIFY(Proc::detailed.io_write.empty());
		QVERIFY(QFile::remove(m_root.path() + "/42/stat"));
		Proc::collect(); QCOMPARE(Proc::detailed.last_pid, size_t(0));
		Proc::detailed_pid = 999; Proc::collect(true);
		QCOMPARE(Proc::detailed.last_pid, size_t(0));
	}
	void ioAndCategoryReuse() {
		double read = -1, write = -1;
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(10)));
		QVERIFY(writeProcFixture(m_root.path() + "/42/io", "read_bytes: 100\nwrite_bytes: 200\n"));
		Proc::begin_tick(1); QVERIFY(!Proc::io_rates(42, 10, read, write));
		QVERIFY(writeProcFixture(m_root.path() + "/42/io", "read_bytes: 300\nwrite_bytes: 600\n"));
		Proc::begin_tick(3); QVERIFY(Proc::io_rates(42, 10, read, write));
		QCOMPARE(read, 100.0); QCOMPARE(write, 200.0);
		QVERIFY(writeProcFixture(m_root.path() + "/42/cgroup", "0::/user.slice/app.slice/old\n"));
		QVERIFY(Proc::classify_category(42, 1, 10) == Proc::Category::Apps);
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(20)));
		QVERIFY(writeProcFixture(m_root.path() + "/42/io", "read_bytes: 1\nwrite_bytes: 2\n"));
		Proc::begin_tick(4); QVERIFY(!Proc::io_rates(42, 20, read, write));
		QCOMPARE(read, 0.0); QCOMPARE(write, 0.0);
		QVERIFY(writeProcFixture(m_root.path() + "/42/cgroup", "0::/system.slice/new\n"));
		QVERIFY(Proc::classify_category(42, 1, 20) == Proc::Category::System);
		QVERIFY(writeProcFixture(m_root.path() + "/42/io", "read_bytes: 0\nwrite_bytes: 0\n"));
		Proc::begin_tick(5); QVERIFY(Proc::io_rates(42, 20, read, write));
		QCOMPARE(read, 0.0); QCOMPARE(write, 0.0);
		QVERIFY(writeProcFixture(m_root.path() + "/42/io", "read_bytes: 900\n"));
		Proc::begin_tick(6); QVERIFY(!Proc::io_rates(42, 20, read, write));
		QVERIFY(!Proc::io_rates(42, 10, read, write));
		QVERIFY(writeProcFixture(m_root.path() + "/42/io", "read_bytes: -1\nwrite_bytes: 2\n"));
		QVERIFY(!Proc::io_rates(42, 20, read, write));
		QVERIFY(writeProcFixture(m_root.path() + "/42/io", "read_bytes: 5\nwrite_bytes: 6\n"));
		QVERIFY(!Proc::io_rates(42, 20, read, write));
		Proc::begin_tick(5); QVERIFY(!Proc::io_rates(42, 20, read, write));
		QVERIFY(writeProcFixture(m_root.path() + "/42/io", "read_bytes: 7\nwrite_bytes: 8\n"));
		Proc::begin_tick(6); QVERIFY(Proc::io_rates(42, 20, read, write));
		QCOMPARE(read, 2.0); QCOMPARE(write, 2.0);
		QVERIFY(writeProcFixture(m_root.path() + "/42/stat", statFixture(20, 20, "zombie", 'Z')));
		QVERIFY(!Proc::io_rates(42, 20, read, write));
		QVERIFY(Proc::classify_category(42, 1, 20) == Proc::Category::Background);
	}
};

QTEST_APPLESS_MAIN(ProcessIdentityTests)
#include "process_identity.moc"
