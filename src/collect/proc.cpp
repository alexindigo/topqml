/*
 * vostop — process collector (implementation), naturalized from btop.
 * See proc.h for the vendoring note and line references.
 */
#include "proc.h"
#include "ProcStat.h"

#include "cpu_mem.h"
#include "tools_qt.h"
#include "../backend/TopConfig.h"

#include <QLoggingCategory>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <limits>
#include <optional>
#include <regex>
#include <sstream>
#include <system_error>
#include <unistd.h>

#include <pwd.h>

namespace fs = std::filesystem;
namespace rng = std::ranges;
using namespace std;
using namespace std::string_literals;
using namespace tools;
using std::string, std::vector;
using Cpu::system_uptime;

namespace Proc {

	vector<proc_info> current_procs;
	std::unordered_map<string, string> uid_user;
	string current_sort;
	string current_filter;
	bool current_rev{};
	bool is_tree_mode;

	fs::file_time_type passwd_time;

	uint64_t cputimes;
	uint64_t old_cputimes{};
	std::atomic<int> numpids{0};
	int filter_found{};

	std::atomic<size_t> detailed_pid{0};

	detail_container detailed;
	constexpr size_t KTHREADD = 2;
	static std::unordered_set<size_t> dead_procs;
	static bool readIoCounters(std::istream& input, uint64_t& read, uint64_t& write);

	const std::unordered_map<char, string> proc_states = {
		{'R', "Running"},
		{'S', "Sleeping"},
		{'D', "Waiting"},
		{'Z', "Zombie"},
		{'T', "Stopped"},
		{'t', "Tracing"},
		{'X', "Dead"},
		{'x', "Dead"},
		{'K', "Wakekill"},
		{'W', "Unknown"},
		{'P', "Parked"},
		{'I', "Idle"}
	};

	//* Get detailed info for selected process (btop _collect_details 3108–3203;
	//* show_detailed == detailed_pid != 0; redraw flags dropped — no TUI)
	static void _collect_details(const size_t pid, const uint64_t uptime, vector<proc_info>& procs) {
		fs::path pid_path = Shared::procPath / std::to_string(pid);

		auto p_info = rng::find(procs, pid, &proc_info::pid);
		const auto before = readStat(pid);
		if (p_info == procs.end() || !isLiveState(p_info->state) || !before
			|| before->identity.startTicks != p_info->cpu_s || !isLiveState(before->state)) {
			detailed = {};
			return;
		}
		if (pid != detailed.last_pid || p_info->cpu_s != detailed.entry.cpu_s) {
			detailed = {};
			detailed.last_pid = pid;
			detailed.skip_smaps = not TopConfig::getB("proc_info_smaps");
		}

		//? Copy proc_info for process from proc vector
		detailed.entry = *p_info;

		//? Update cpu percent deque for process cpu graph
		if (not TopConfig::getB("proc_per_core")) detailed.entry.cpu_p *= Shared::coreCount;
		detailed.cpu_percent.push_back(clamp((long long)round(detailed.entry.cpu_p), 0ll, 100ll));
		while (cmp_greater(detailed.cpu_percent.size(), VostopHistoryDepth)) detailed.cpu_percent.pop_front();

		//? Process runtime
		if (detailed.entry.state != 'X') detailed.elapsed = sec_to_dhms(counterDelta(uptime, detailed.entry.cpu_s / Shared::clkTck));
		else detailed.elapsed = sec_to_dhms(detailed.entry.death_time);
		if (detailed.elapsed.size() > 8) detailed.elapsed.resize(detailed.elapsed.size() - 3);

		//? Get parent process name
		if (detailed.parent.empty()) {
			auto p_entry = rng::find(procs, detailed.entry.ppid, &proc_info::pid);
			if (p_entry != procs.end()) detailed.parent = p_entry->name;
		}

		//? Expand process status from single char to explanative string
		detailed.status = (proc_states.contains(detailed.entry.state)) ? proc_states.at(detailed.entry.state) : "Unknown";

		ifstream d_read;
		string short_str;
		detailed.io_read.clear();
		detailed.io_write.clear();

		//? Try to get RSS mem from proc/[pid]/smaps
		detailed.memory.clear();
		if (not detailed.skip_smaps and fs::exists(pid_path / "smaps")) {
			d_read.open(pid_path / "smaps");
			uint64_t rss = 0;
			try {
				while (d_read.good()) {
					d_read.ignore(SSmax, 'R');
					if (d_read.peek() == 's') {
						d_read.ignore(SSmax, ':');
						getline(d_read, short_str, 'k');
						rss += stoull(short_str);
					}
				}
				if (rss == detailed.entry.mem >> 10)
					detailed.skip_smaps = true;
				else {
					detailed.mem_bytes.push_back(rss << 10);
					detailed.memory = floating_humanizer(rss << 10);
				}
			}
			catch (const std::invalid_argument&) {}
			catch (const std::out_of_range&) {}
			d_read.close();
		}
		if (detailed.memory.empty()) {
			detailed.mem_bytes.push_back(detailed.entry.mem);
			detailed.memory = floating_humanizer(detailed.entry.mem);
		}
		if (detailed.first_mem == -1 or detailed.first_mem < (long long)(detailed.mem_bytes.back() / 2) or detailed.first_mem > (long long)(detailed.mem_bytes.back() * 4)) {
			detailed.first_mem = min((uint64_t)detailed.mem_bytes.back() * 2, Mem::get_totalMem());
		}

		while (cmp_greater(detailed.mem_bytes.size(), VostopHistoryDepth)) detailed.mem_bytes.pop_front();

		//? Get bytes read and written from proc/[pid]/io
		if (fs::exists(pid_path / "io")) {
			d_read.open(pid_path / "io");
			uint64_t read = 0, write = 0;
			if (readIoCounters(d_read, read, write)) {
				detailed.io_read = floating_humanizer(read);
				detailed.io_write = floating_humanizer(write);
			}
			d_read.close();
		}
		const auto after = readStat(pid);
		if (!after || after->identity != before->identity || !isLiveState(after->state)) detailed = {};
	}

	// Read identity-scoped metadata into a candidate, never into a published row.
	static bool readMetadata(const fs::path& path, const ProcStat& stat, proc_info& entry) {
		entry.name = stat.comm;
		std::ifstream cmdline(path / "cmdline");
		if (!cmdline) return false;
		string argument;
		while (getline(cmdline, argument, '\0')) {
			entry.cmd += argument + ' ';
			if (entry.cmd.size() > 1000) {
				entry.cmd.resize(1000);
				break;
			}
		}
		if (cmdline.bad()) return false;
		if (!entry.cmd.empty()) entry.cmd.pop_back();
		std::ifstream status(path / "status");
		if (!status) return false;
		string line, uid;
		while (getline(status, line)) {
			if (!line.starts_with("Uid:")) continue;
			std::istringstream values(line.substr(4));
			if (!(values >> uid)) return false;
			break;
		}
		if (status.bad() || uid.empty()) return false;
		if (uid_user.contains(uid)) entry.user = uid_user.at(uid);
		else {
			try {
				const auto* user = getpwuid(stoul(uid));
				entry.user = user && user->pw_name ? user->pw_name : uid;
			} catch (...) { entry.user = uid; }
		}
		return true;
	}

	static uint64_t residentBytes(int64_t pages, uint64_t totalMemory) {
		if (pages <= 0 || Shared::pageSize <= 0) return 0;
		const auto pageSize = static_cast<uint64_t>(Shared::pageSize);
		return static_cast<uint64_t>(pages) > totalMemory / pageSize
			? totalMemory : static_cast<uint64_t>(pages) * pageSize;
	}

	auto matches_filter_row(size_t pid, const string& name, const string& cmd,
							const string& user, const string& filter) -> bool {
		if (filter.starts_with("!")) {
			if (filter.size() == 1) {
				return true;
			}

			// An incomplete regex throws, see issue https://github.com/aristocratos/btop/issues/1133
			try {
				std::regex regex { filter.substr(1), std::regex::extended };
				return std::regex_search(std::to_string(pid), regex) || std::regex_search(name, regex) ||
							 std::regex_match(cmd, regex) || std::regex_search(user, regex);
			} catch (std::regex_error& /* unused */) {
				return false;
			}
		}

		return std::to_string(pid).find(filter) != std::string::npos || s_contains_ic(name, filter) ||
					 s_contains_ic(cmd, filter) || s_contains_ic(user, filter);
	}

	auto matches_filter(const proc_info& proc, const string& filter) -> bool { //? btop_shared.cpp 176–194
		return matches_filter_row(proc.pid, proc.name, proc.cmd, proc.user, filter);
	}

	//* Collects and sorts process information from /proc (btop 3206–3625; tree block
	//* 3537–3620 NOT stolen; Runner::stopping removed; Config → TopConfig)
	auto collect(bool no_update) -> vector<proc_info>& {
		const auto sorting = sstr(TopConfig::getS("proc_sorting"));
		auto reverse = TopConfig::getB("proc_reversed");
		const auto& filter = sstr(TopConfig::getS("proc_filter"));
		auto per_core = TopConfig::getB("proc_per_core");
		auto should_filter_kernel = TopConfig::getB("proc_filter_kernel");
		auto show_detailed = detailed_pid.load() != 0;
		const size_t v_detailed_pid = detailed_pid.load();
		// A saved Pause freezes the first complete scan, even if that scan is empty.
		static bool hasProcessSnapshot = false;
		const bool pause_proc_list = hasProcessSnapshot && TopConfig::getB("pause_proc_list");
		bool should_filter = current_filter != filter;
		if (should_filter) current_filter = filter;
		bool sorted_change = (sorting != current_sort or reverse != current_rev or should_filter);
		if (sorted_change) {
			current_sort = sorting;
			current_rev = reverse;
		}
		ifstream pread;

		static vector<size_t> found;

		const double uptime = system_uptime();
		begin_tick(uptime);

		const int cmult = (per_core) ? Shared::coreCount : 1;
		bool got_detailed = false;

		//* Use pids from last update if only changing filter, sorting or tree options
		if (no_update and not current_procs.empty()) {
			if (show_detailed) _collect_details(v_detailed_pid, round(uptime), current_procs);
			else detailed = {};
		}
		//* ---------------------------------------------Collection start----------------------------------------------
		else {
			should_filter = true;
			found.clear();

			auto totalMem = Mem::get_totalMem();

			//? Update uid_user map if /etc/passwd changed since last run
			if (not Shared::passwd_path.empty() and fs::last_write_time(Shared::passwd_path) != passwd_time) {
				string r_uid, r_user;
				passwd_time = fs::last_write_time(Shared::passwd_path);
				uid_user.clear();
				pread.open(Shared::passwd_path);
				if (pread.good()) {
					while (pread.good()) {
						getline(pread, r_user, ':');
						pread.ignore(SSmax, ':');
						getline(pread, r_uid, ':');
						if (uid_user.contains(r_uid)) break;
						uid_user[r_uid] = r_user;
						pread.ignore(SSmax, '\n');
					}
				}
				else {
					Shared::passwd_path.clear();
				}
				pread.close();
			}

			//? Get cpu total times from /proc/stat up to the guest field
			cputimes = 0;
			pread.open(Shared::procPath / "stat");
			if (pread.good()) {
				pread.ignore(SSmax, ' ');
				for (int i = 0; i < 8; ++i) {
					uint64_t times = 0;
					if (!(pread >> times) || times > std::numeric_limits<uint64_t>::max() - cputimes)
						throw std::runtime_error("Incomplete /proc/stat CPU counters");
					cputimes += times;
				}
			}
			else throw std::runtime_error("Failure to read /proc/stat");
			pread.close();

			//? Iterate over all pids in /proc
			for (const auto& d: fs::directory_iterator(Shared::procPath)) {
				if (pread.is_open()) pread.close();

				const auto parsedPid = parsePid(d.path().filename().string());
				if (!parsedPid) continue;
				const size_t pid = static_cast<size_t>(*parsedPid);
				const auto stat = readStat(pid);
				if (!stat) continue;
				if (should_filter_kernel && (pid == KTHREADD || stat->ppid == KTHREADD)) continue;

				auto find_old = rng::find(current_procs, pid, &proc_info::pid);
				const bool no_cache = find_old == current_procs.end()
					|| find_old->cpu_s != stat->identity.startTicks || dead_procs.contains(pid);
				// Frozen membership belongs to identities, never their reusable PID slots.
				if (pause_proc_list && no_cache) continue;
				proc_info new_proc = no_cache ? proc_info{pid} : *find_old;
				if (no_cache && !readMetadata(d.path(), *stat, new_proc)) continue;
				new_proc.cpu_s = stat->identity.startTicks;
				new_proc.state = stat->state;
				new_proc.ppid = stat->ppid;
				new_proc.p_nice = stat->nice;
				new_proc.threads = stat->threads;
				new_proc.mem = residentBytes(stat->rssPages, totalMem);
				const uint64_t cpu_t = stat->userTicks + stat->systemTicks;

				//? Get RSS memory from /proc/[pid]/statm if value from /proc/[pid]/stat looks wrong
				if (new_proc.mem >= totalMem) {
					pread.open(d.path() / "statm");
					if (not pread.good()) continue;
					pread.ignore(SSmax, ' ');
					int64_t pages = 0;
					if (!(pread >> pages)) continue;
					new_proc.mem = residentBytes(pages, totalMem);
					pread.close();
				}
				const auto after = readStat(pid);
				if (!after || after->identity != stat->identity) continue;
				new_proc.state = after->state;

				//? Process cpu usage since last update
				const uint64_t delta = no_cache ? 0 : counterDelta(cpu_t, new_proc.cpu_t);
				new_proc.cpu_p = clamp(round(cmult * 1000.0 * delta / max(uint64_t(1), counterDelta(cputimes, old_cputimes))) / 10.0, 0.0, 100.0 * Shared::coreCount);

				//? Process cumulative cpu usage since process start
				new_proc.cpu_c = (double)cpu_t / max(1.0, (uptime * Shared::clkTck) - new_proc.cpu_s);

				//? Update cached value with latest cpu times
				new_proc.cpu_t = cpu_t;
				found.push_back(pid);
				if (find_old == current_procs.end()) current_procs.push_back(std::move(new_proc));
				else *find_old = std::move(new_proc);

				if (show_detailed and not got_detailed and pid == v_detailed_pid) {
					got_detailed = true;
				}
			}

			//? Clear dead processes from current_procs and remove kernel processes if enabled and not paused
			if (not pause_proc_list) {
				auto eraser = rng::remove_if(current_procs, [&](const auto& element){ return not v_contains(found, element.pid); });
				current_procs.erase(eraser.begin(), eraser.end());
				if (!dead_procs.empty()) dead_procs.clear();
			}
			//? Set correct state of dead processes if paused
			else {
				const bool keep_dead_proc_usage = TopConfig::getB("keep_dead_proc_usage");
				for (auto& r : current_procs) {
					if (rng::find(found, r.pid) == found.end()) {
						if (r.state != 'X') r.death_time = counterDelta(static_cast<uint64_t>(round(uptime)), r.cpu_s / Shared::clkTck);
						r.state = 'X';
						dead_procs.emplace(r.pid);
						//? Reset cpu usage for dead processes if paused and option is set
						if (!keep_dead_proc_usage) {
							r.cpu_p = 0.0;
							r.mem = 0;
						}
					}
				}
			}

			prune_pids(found);

			//? Update the details info box for process if active
			if (show_detailed and got_detailed) {
				_collect_details(v_detailed_pid, round(uptime), current_procs);
			}
			else detailed = {};

			old_cputimes = cputimes;
			hasProcessSnapshot = true;
		}
		//* ---------------------------------------------Collection done-----------------------------------------------

		//* Match filter if defined
		if (should_filter) {
			filter_found = 0;
			for (auto& p : current_procs) {
				if (not filter.empty()) {
					if (!matches_filter(p, filter)) {
						p.filtered = true;
						filter_found++;
					} else {
						p.filtered = false;
					}
				} else {
					p.filtered = false;
				}
			}
		}

		//* Sort processes — Qt-side sort via ProcessModel/QSortFilterProxyModel owns the
		//* vostop UX; the stolen vector keeps scan order (tree mode cut, ppid is a column).

		numpids = (int)current_procs.size() - filter_found;

		return current_procs;
	}

	//? ---------------- Parity additions (original vostop code, GPLv3-or-later) ----------------

	namespace {

		struct IoCache {
			uint64_t read = 0, write = 0;   //? last absolute byte counters
			uint64_t startTicks = 0;
			double uptime = 0.0;            //? tick timestamp
			bool valid = false;
		};
		std::unordered_map<size_t, IoCache> io_cache;

		struct CgroupCache {
			uint64_t starttime = 0;         //? pid-reuse detector
			Category category = Category::Background;
			bool valid = false;
		};
		std::unordered_map<size_t, CgroupCache> cgroup_cache;

		double tick_uptime = 0.0;
	}

	void begin_tick(double uptime) {
		tick_uptime = uptime;
	}

	Category classify_category(size_t pid, uint64_t ppid, uint64_t starttime) {
		const auto before = readStat(pid);
		if (!before || before->identity.startTicks != starttime || !isLiveState(before->state)) {
			cgroup_cache.erase(pid);
			return Category::Background;
		}
		auto cache = cgroup_cache.find(pid);
		if (cache != cgroup_cache.end() and cache->second.valid and cache->second.starttime == starttime)
			return cache->second.category;

		Category cat = Category::Background;
		//? Kernel threads: parent is kthreadd (2); pid 1 is systemd/init
		if (pid == 1 or (ppid == 2 and pid != 1))
			cat = Category::System;
		else {
			std::ifstream cg(Shared::procPath / std::to_string(pid) / "cgroup");
			if (cg.good()) {
				//? Machines can emit v1 lines (e.g. "1:net_cls:/") before the v2
				//? unified line — scan for "0::<path>" instead of trusting line 1.
				string line, path;
				while (getline(cg, line)) {
					if (line.starts_with("0::")) {
						path = line.substr(3);
						break;
					}
				}
				if (path.find("app.slice") != string::npos)
					cat = Category::Apps;       //? app.slice/app-*.scope → Apps
				else if (path.find("system.slice") != string::npos)
					cat = Category::System;
				else if (path.find("user.slice") != string::npos)
					cat = Category::Background;
				else
					cat = Category::Background; //? unknown/unclassified → user domain
			}
		}

		const auto after = readStat(pid);
		if (!after || after->identity != before->identity || !isLiveState(after->state)) {
			cgroup_cache.erase(pid);
			return Category::Background;
		}
		CgroupCache entry;
		entry.starttime = starttime;
		entry.category = cat;
		entry.valid = true;
		cgroup_cache[pid] = entry;
		return cat;
	}

	static bool readIoCounters(std::istream& input, uint64_t& read, uint64_t& write) {
		bool haveRead = false, haveWrite = false;
		string line;
		while (getline(input, line)) {
			std::istringstream fields(line);
			string key, text, extra;
			if (!(fields >> key) || (key != "read_bytes:" && key != "write_bytes:")) continue;
			if (!(fields >> text) || (fields >> extra)) return false;
			uint64_t value = 0;
			const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
			if (error != std::errc{} || end != text.data() + text.size()) return false;
			if (key == "read_bytes:") { read = value; haveRead = true; }
			else { write = value; haveWrite = true; }
		}
		return !input.bad() && haveRead && haveWrite;
	}

	bool io_rates(size_t pid, uint64_t startTicks, double& readRate, double& writeRate) {
		readRate = writeRate = 0.0;
		const auto before = readStat(pid);
		if (!before || before->identity.startTicks != startTicks || !isLiveState(before->state)) {
			io_cache.erase(pid);
			return false;
		}
		std::ifstream io(Shared::procPath / std::to_string(pid) / "io");
		uint64_t read_bytes = 0, write_bytes = 0;
		if (!io || !readIoCounters(io, read_bytes, write_bytes)) {
			io_cache.erase(pid);
			return false;
		}
		const auto after = readStat(pid);
		if (!after || after->identity != before->identity || !isLiveState(after->state)) {
			io_cache.erase(pid);
			return false;
		}

		auto cache = io_cache.find(pid);
		if (cache == io_cache.end() or not cache->second.valid or cache->second.startTicks != startTicks) {
			io_cache[pid] = {read_bytes, write_bytes, startTicks, tick_uptime, true};
			return false; //? first observation — no rate yet
		}

		const double dt = tick_uptime - cache->second.uptime;
		if (dt <= 0.0) {
			cache->second = {read_bytes, write_bytes, startTicks, tick_uptime, true};
			return false;
		}
		readRate = static_cast<double>(counterDelta(read_bytes, cache->second.read)) / dt;
		writeRate = static_cast<double>(counterDelta(write_bytes, cache->second.write)) / dt;
		cache->second.read = read_bytes;
		cache->second.write = write_bytes;
		cache->second.uptime = tick_uptime;
		return true;
	}

	void prune_pids(const vector<size_t>& found) {
		//? Drop parity caches for dead pids
		for (auto it = io_cache.begin(); it != io_cache.end();) {
			if (std::find(found.begin(), found.end(), it->first) == found.end())
				it = io_cache.erase(it);
			else
				++it;
		}
		for (auto it = cgroup_cache.begin(); it != cgroup_cache.end();) {
			if (std::find(found.begin(), found.end(), it->first) == found.end())
				it = cgroup_cache.erase(it);
			else
				++it;
		}
	}

	OpenFilesResult open_files(Identity identity, size_t cap) {
		OpenFilesResult out;
		const auto before = identity.pid > 0 ? readStat(identity.pid) : std::nullopt;
		if (!before || before->identity != identity || !isLiveState(before->state)) {
			out.error = "Process identity is no longer live or accessible";
			return out;
		}
		const fs::path fd_dir = Shared::procPath / std::to_string(identity.pid) / "fd";
		std::error_code ec;
		fs::directory_iterator entry(fd_dir, ec), end;
		while (!ec && entry != end && out.files.size() < cap) {
			char buf[4096];
			const ssize_t len = readlink(entry->path().c_str(), buf, sizeof(buf) - 1);
			const int error = errno;
			if (len > 0) {
				buf[len] = '\0';
				out.files.emplace_back(buf);
			} else if (len < 0 && error != ENOENT) {
				ec = std::error_code(error, std::generic_category());
				break;
			}
			entry.increment(ec);
		}
		const auto after = readStat(identity.pid);
		if (ec) out.error = ec.message();
		else if (!after || after->identity != identity || !isLiveState(after->state))
			out.error = "Process identity changed or exited during file collection";
		if (!out.error.empty()) {
			out.files.clear();
			return out;
		}
		out.valid = true;
		return out;
	}

} // namespace Proc
