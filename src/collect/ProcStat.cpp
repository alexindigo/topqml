#include "ProcStat.h"
#include "cpu_mem.h"

#include <array>
#include <charconv>
#include <cerrno>
#include <fstream>
#include <limits>
#include <sstream>

namespace Proc {
namespace {

template<typename T>
bool parseInteger(std::string_view text, T& value) {
	if (text.empty()) return false;
	const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
	return error == std::errc{} && end == text.data() + text.size();
}

bool signedStatField(int field) {
	return (field >= 4 && field <= 8) || (field >= 16 && field <= 21) || field == 24;
}

} // namespace

std::optional<pid_t> parsePid(std::string_view text) {
	uint64_t value = 0;
	if (!parseInteger(text, value) || value == 0 || value > uint64_t(std::numeric_limits<pid_t>::max()))
		return std::nullopt;
	return static_cast<pid_t>(value);
}

std::optional<Identity> parseIdentity(std::string_view token) {
	const auto separator = token.find(':');
	if (separator == std::string_view::npos) return std::nullopt;
	const auto pid = parsePid(token.substr(0, separator));
	uint64_t ticks = 0;
	if (!pid || !parseInteger(token.substr(separator + 1), ticks)) return std::nullopt;
	return Identity{*pid, ticks};
}

std::string identityToken(Identity identity) {
	if (identity.pid <= 0) return {};
	return std::to_string(identity.pid) + ":" + std::to_string(identity.startTicks);
}

std::optional<ProcStat> parseStat(std::string_view text) {
	const auto open = text.find(" (");
	const auto close = text.rfind(')');
	if (open == std::string_view::npos || close == std::string_view::npos || close < open + 2
		|| close + 1 >= text.size() || text[close + 1] != ' ')
		return std::nullopt;
	const auto pid = parsePid(text.substr(0, open));
	if (!pid) return std::nullopt;

	std::istringstream fields{std::string(text.substr(close + 2))};
	std::string token;
	if (!(fields >> token) || token.size() != 1 || std::string_view("RSDZTtXxKWPI").find(token[0]) == std::string_view::npos)
		return std::nullopt;
	ProcStat result;
	result.identity.pid = *pid;
	result.comm = text.substr(open + 2, close - open - 2);
	result.state = token[0];
	std::array<uint64_t, 25> unsignedFields{};
	std::array<int64_t, 25> signedFields{};
	for (int field = 4; field <= 24; ++field) {
		if (!(fields >> token)) return std::nullopt;
		if (signedStatField(field)) {
			if (!parseInteger(token, signedFields[field])) return std::nullopt;
		} else if (!parseInteger(token, unsignedFields[field])) return std::nullopt;
	}
	if (signedFields[4] < 0 || signedFields[4] > std::numeric_limits<pid_t>::max()
		|| signedFields[20] < 0
		|| unsignedFields[14] > std::numeric_limits<uint64_t>::max() - unsignedFields[15])
		return std::nullopt;
	result.ppid = static_cast<uint64_t>(signedFields[4]);
	result.userTicks = unsignedFields[14];
	result.systemTicks = unsignedFields[15];
	result.nice = signedFields[19];
	result.threads = static_cast<uint64_t>(signedFields[20]);
	result.identity.startTicks = unsignedFields[22];
	result.rssPages = signedFields[24];
	return result;
}

std::optional<ProcStat> readStat(size_t pid) {
	return readStatAt(Shared::procPath, pid);
}

std::optional<ProcStat> readStatAt(const std::filesystem::path& root, size_t pid, int* error) {
	if (error) *error = 0;
	if (pid == 0 || pid > static_cast<size_t>(std::numeric_limits<pid_t>::max())) {
		if (error) *error = EINVAL;
		return std::nullopt;
	}
	errno = 0;
	std::ifstream file(root / std::to_string(pid) / "stat");
	const int openError = errno;
	if (!file) {
		if (error) *error = openError ? openError : EIO;
		return std::nullopt;
	}
	// The task can disappear after open. Read through the stream so that
	// filebuf errors set badbit instead of escaping the collector callback.
	std::string text;
	std::array<char, 1024> chunk;
	do {
		errno = 0;
		file.read(chunk.data(), chunk.size());
		const int readError = errno;
		if (file.bad() || (file.fail() && !file.eof())) {
			if (error) *error = readError ? readError : EIO;
			return std::nullopt;
		}
		text.append(chunk.data(), file.gcount());
	} while (!file.eof());
	auto result = parseStat(text);
	if (!result || result->identity.pid != static_cast<pid_t>(pid)) {
		if (error) *error = EINVAL;
		return std::nullopt;
	}
	return result;
}

bool isLiveState(char state) {
	return state != 'X' && state != 'x' && state != 'Z' && state != '0';
}

uint64_t counterDelta(uint64_t current, uint64_t previous) {
	return current >= previous ? current - previous : 0;
}

} // namespace Proc
