#pragma once

#include <cstdint>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include "../backend/ProcessIdentity.h"

namespace Proc {

struct ProcStat {
	Identity identity;
	std::string comm;
	char state = '0';
	uint64_t ppid = 0, userTicks = 0, systemTicks = 0, threads = 0;
	int64_t nice = 0, rssPages = 0;
};

std::optional<pid_t> parsePid(std::string_view text);
std::optional<ProcStat> parseStat(std::string_view text);
std::optional<ProcStat> readStat(size_t pid);
std::optional<ProcStat> readStatAt(const std::filesystem::path& root, size_t pid, int* error = nullptr);
bool isLiveState(char state);
uint64_t counterDelta(uint64_t current, uint64_t previous);

} // namespace Proc
