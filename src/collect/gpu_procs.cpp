/*
 * vostop — per-process GPU collector (implementation). Original vostop code,
 * GPLv3-or-later. The nvtop approach: DRM fdinfo walk (drm-client-id dedupe,
 * Δdrm-engine-* / Δwall → busy% max across engines, drm-resident-* → memory),
 * vendor-neutral across i915/xe/amdgpu/msm; NVML per-pid fallback for NVIDIA.
 */
#include "gpu_procs.h"
#include "ProcStat.h"

#include "cpu_mem.h"
#include "gpu_sensors.h"
#include "tools_qt.h"

#include <QFile>
#include <QDir>
#include <QSet>
#include <QLoggingCategory>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cctype>
#include <filesystem>
#include <fstream>

#include <unistd.h>

Q_DECLARE_LOGGING_CATEGORY(vostopCollect)

namespace fs = std::filesystem;
using namespace tools;
using std::string;

namespace GpuProcs {

namespace {

	struct ClientState {
		quint64 client = 0;                       //? drm-client-id
		QHash<QString, quint64> engines;          //? engine name → cumulative ns
		quint64 mem = 0;                          //? sum of drm-resident-*
	};

	struct PidState {
		quint64 startTicks = 0;
		bool hasDrm = false;                      //? cached: pid holds DRM fds (full re-scan only for new pids)
		QString driver;
		QString pdev;
		QHash<quint64, ClientState> clients;
		QHash<QString, quint64> lastEngines;      //? per-engine last cumulative ns
		double lastBusy = 0.0;
		quint64 lastMem = 0;
		double wall = 0.0;                        //? last sample wall clock (monotonic s)
		std::vector<std::string> drmFds;          //? fd numbers holding DRM nodes, refreshed every walk
	};

	//? Cheap pre-check (perf pass): which fds of this pid hold DRM nodes?
	//? readlink only — no file opens. Refreshed every walk so closed/reopened
	//? fds can't go stale (fd numbers change when fds close and reopen).
	static bool drm_fd_numbers(const fs::path& fdDir, std::vector<std::string>& numbers) {
		numbers.clear();
		std::error_code ec;
		if (not fs::is_directory(fdDir, ec)) return false;
		for (const auto& fd : fs::directory_iterator(fdDir, ec)) {
			char buf[256];
			const ssize_t len = readlink(fd.path().c_str(), buf, sizeof(buf) - 1);
			if (len <= 0) continue;
			buf[len] = '\0';
			const std::string_view target(buf);
			if (target.find("renderD") != std::string_view::npos
				or target.find("/drm") != std::string_view::npos) {
				numbers.push_back(fd.path().filename().string());
			}
		}
		return not numbers.empty();
	}

	std::unordered_map<quint64, PidState> pid_cache;
	QHash<QString, DeviceApprox> device_approx;
	QStringList drivers_seen;

	double monoSec() {
		return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
	}

	using Identities = QHash<quint64, quint64>; // live PID -> start ticks

	Identities liveIdentities() {
		Identities identities;
		std::error_code ec;
		for (const auto& entry : fs::directory_iterator(Shared::procPath, ec)) {
			const auto pid = Proc::parsePid(entry.path().filename().string());
			if (!pid) continue;
			const auto stat = Proc::readStat(*pid);
			if (stat && Proc::isLiveState(stat->state))
				identities.insert(*pid, stat->identity.startTicks);
		}
		return identities;
	}

	void pruneCache(const Identities& identities) {
		for (auto it = pid_cache.begin(); it != pid_cache.end();) {
			const auto current = identities.constFind(it->first);
			if (current == identities.cend() || current.value() != it->second.startTicks)
				it = pid_cache.erase(it);
			else
				++it;
		}
	}

	void rebuildDeviceApprox() {
		device_approx.clear();
		drivers_seen.clear();
		for (const auto& [pid, st] : pid_cache) {
			if (!st.hasDrm) continue;
			if (!st.driver.isEmpty() && !drivers_seen.contains(st.driver))
				drivers_seen.append(st.driver);
			if (st.pdev.isEmpty()) continue;
			auto& dev = device_approx[st.pdev];
			dev.pdev = st.pdev;
			dev.busyPct = std::min(100.0, dev.busyPct + st.lastBusy);
			dev.memBytes += st.lastMem;
		}
	}
}

double matchingBusy(const ProcGpu& sample, quint64 startTicks, char state) {
	return sample.valid && sample.startTicks == startTicks && Proc::isLiveState(state)
		? sample.busyPct : -1.0;
}

QHash<quint64, ProcGpu> collect(bool newTick) {
	QHash<quint64, ProcGpu> out;
	const auto before = liveIdentities();
	pruneCache(before);
	if (not newTick) {
		// Cached rates are reusable only while the same live incarnation exists.
		for (const auto& [pid, st] : pid_cache) {
			if (not st.hasDrm or (st.lastBusy <= 0.0 && st.lastMem == 0)) continue;
			out.insert(pid, ProcGpu{st.lastBusy, st.lastMem, true, 0, st.startTicks});
		}
		rebuildDeviceApprox();
		return out;
	}

	const double now = monoSec();

	//? Walk /proc — full client re-scan only for pids not yet known to hold DRM fds
	for (auto identity = before.cbegin(); identity != before.cend(); ++identity) {
		const quint64 pid = identity.key();
		const string pid_str = std::to_string(pid);

		auto pit = pid_cache.find(pid);
		if (pit == pid_cache.end())
			pit = pid_cache.emplace(pid, PidState{}).first;
		pit->second.startTicks = identity.value();

		//? Refresh the DRM fd set every walk (perf pass: readlink stays cheap,
		//? stale fd numbers from closed fds must not linger).
		const fs::path fdDir = Shared::procPath / pid_str / "fd";
		if (not drm_fd_numbers(fdDir, pit->second.drmFds)) {
			pid_cache.erase(pit);
			continue;
		}
		pit->second.hasDrm = true;

		PidState& st = pit->second;

		//? Read only the fdinfo files of the DRM fds (perf pass: ~10 opens
		//? per pid instead of ~50–80). std::ifstream — QFile misbehaves on
		//? 0-size /proc files.
		const fs::path fdi = Shared::procPath / pid_str / "fdinfo";
		QHash<QString, quint64> clientEngines;
		QHash<quint64, quint64> clientMem;
		QString driver, pdev;
		QSet<quint64> clients;
		for (const auto& fdNum : st.drmFds) {
			std::ifstream file(fdi / fdNum);
			if (not file.good()) continue;
			quint64 client = 0;
			for (string line; std::getline(file, line);) {
				const std::string_view sv(line);
				if (sv.starts_with("drm-driver:")) {
					driver = QString::fromStdString(std::string(sv.substr(11))).trimmed();
				} else if (sv.starts_with("drm-pdev:")) {
					pdev = QString::fromStdString(std::string(sv.substr(9))).trimmed();
				} else if (sv.starts_with("drm-client-id:")) {
					client = std::strtoull(sv.substr(14).data(), nullptr, 10);
					clients.insert(client);
				} else if (sv.starts_with("drm-engine-") and client != 0) {
					const QString engine = QString::fromStdString(std::string(sv.substr(11, sv.find(':') - 11))).trimmed();
					const quint64 ns = std::strtoull(sv.substr(sv.find(':') + 1).data(), nullptr, 10);
					//? fdinfo prints cumulative ns per engine per fd; same client on many fds
					//? repeats the counter — keep the max (they are equal or stale copies).
					const QString key = QString::number(client) + "/" + engine;
					auto it = clientEngines.find(key);
					if (it == clientEngines.end() or ns > it.value())
						clientEngines.insert(key, ns);
				} else if (sv.starts_with("drm-resident-") and client != 0) {
					clientMem[client] += std::strtoull(sv.substr(sv.find(':') + 1).data(), nullptr, 10);
				}
			}
		}

		if (clients.isEmpty()) {
			//? DRM fds closed since the pre-check
			pid_cache.erase(pit);
			continue;
		}

		const auto after = Proc::readStat(pid);
		if (!after || !Proc::isLiveState(after->state) || after->identity.startTicks != st.startTicks) {
			pid_cache.erase(pit);
			continue;
		}

		//? Aggregate per-pid engines from per-client counters
		QHash<QString, quint64> newEngines;
		quint64 mem = 0;
		for (auto it = clientEngines.constBegin(); it != clientEngines.constEnd(); ++it) {
			const QString engine = it.key().section(u'/', 1);
			newEngines[engine] = qMax(newEngines.value(engine, 0), it.value());
		}
		for (auto it = clientMem.constBegin(); it != clientMem.constEnd(); ++it)
			mem += it.value();

		double busy = 0.0;
		const double dt = st.wall > 0.0 ? now - st.wall : 0.0;
		if (dt > 0.0 and not st.lastEngines.isEmpty()) {
			//? busy% = Δ(engine ns)/Δwall, max across engines (Win TM default)
			for (auto it = newEngines.constBegin(); it != newEngines.constEnd(); ++it) {
				const auto prev = st.lastEngines.constFind(it.key());
				if (prev == st.lastEngines.cend()) continue;
				const double pct = std::min(100.0, std::max(0.0,
					static_cast<double>(Proc::counterDelta(it.value(), prev.value())) / (dt * 1e7))); //? ns/s -> % of one engine
				busy = std::max(busy, pct);
			}
		}
		st.lastEngines = newEngines;
		st.wall = now;
		st.lastBusy = busy;
		st.lastMem = mem;
		st.driver = driver;
		st.pdev = pdev;

		if (busy > 0.0 or mem > 0)
			out.insert(pid, ProcGpu{busy, mem, true, 0, st.startTicks});
	}

	rebuildDeviceApprox();
	return out;
}

QHash<QString, DeviceApprox> deviceApprox() {
	return device_approx;
}

QStringList drmDrivers() {
	return drivers_seen;
}

QHash<quint64, ProcGpu> nvmlPerPid() {
	//? NVML per-pid fallback (original vostop code): use nvmlDeviceGetProcessUtilization
	//? / GetComputeRunningProcesses via the already-loaded QLibrary. Resolved lazily.
	QHash<quint64, ProcGpu> out;
	if (not Gpu::Nvml::device_count) return out;

	typedef int nvmlReturn_t;
	struct nvmlProcessUtilizationSample_t { unsigned int pid; unsigned long long timeStamp; unsigned long long smUtil; unsigned long long memUtil; unsigned long long encUtil; unsigned long long decUtil; };
	struct nvmlProcessInfo_t { unsigned int pid; unsigned long long usedGpuMemory; };

	static auto nvmlGetProcUtil = reinterpret_cast<nvmlReturn_t(*)(void*, nvmlProcessUtilizationSample_t*, unsigned int, unsigned int*)>(
		Gpu::Nvml::nvml_lib.resolve("nvmlDeviceGetProcessUtilization"));
	static auto nvmlGetComputeProcs = reinterpret_cast<nvmlReturn_t(*)(void*, nvmlProcessInfo_t*, unsigned int*)>(
		Gpu::Nvml::nvml_lib.resolve("nvmlDeviceGetComputeRunningProcesses_v3"));
	if (not nvmlGetProcUtil) return out;

	for (unsigned int i = 0; i < Gpu::Nvml::device_count; ++i) {
		nvmlProcessUtilizationSample_t samples[128];
		unsigned int count = 128;
		if (nvmlGetProcUtil(Gpu::Nvml::devices[i], samples, count, &count) == 0) {
			for (unsigned int s = 0; s < count; ++s) {
				ProcGpu g;
				g.busyPct = static_cast<double>(samples[s].smUtil);
				g.valid = true;
				out.insert(samples[s].pid, g);
			}
		}
		if (nvmlGetComputeProcs) {
			nvmlProcessInfo_t infos[128];
			unsigned int n = 128;
			if (nvmlGetComputeProcs(Gpu::Nvml::devices[i], infos, &n) == 0) {
				for (unsigned int s = 0; s < n; ++s) {
					auto& g = out[infos[s].pid];
					g.memBytes = infos[s].usedGpuMemory;
					g.valid = true;
				}
			}
		}
	}
	const auto identities = liveIdentities();
	for (auto it = out.begin(); it != out.end(); ++it)
		it->startTicks = identities.value(it.key());
	return out;
}

} // namespace GpuProcs
