#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>

namespace Proc {

// Shared by the collector and public model/engine APIs. Zero start ticks are valid.
struct Identity {
	pid_t pid = 0;
	uint64_t startTicks = 0;

	bool operator==(const Identity&) const = default;
};

std::optional<Identity> parseIdentity(std::string_view token);
std::string identityToken(Identity identity);

} // namespace Proc
