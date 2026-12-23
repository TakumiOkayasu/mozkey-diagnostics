#pragma once

#include "ManualCore.hpp"

namespace mozkey::manual::detail {

struct Recording {
	std::string folder;
	bool done {};
	[[nodiscard]] std::string Session() const;
};

[[nodiscard]] std::string CompletionTime(std::string_view text);
[[nodiscard]] Recording Current(std::string_view text);
enum class Recovery { NoStop, Stop, Unconfirmed };
[[nodiscard]] Recovery TraceRecovery(std::string_view start, std::string_view stop,
	std::string_view attempted, std::string_view session, bool hasTrace);

struct Manifest {
	bool bundle {};
	bool encrypt {};
	bool manual {};
	std::string shareable;
};

[[nodiscard]] Manifest ReadManifest(const Recording &, const std::string &text);
[[nodiscard]] Manifest Begin(const Recording &, const Request &, Clock::time_point start);
[[nodiscard]] archive::Entry ShareMarker(std::string name, const std::string &text);

} // namespace mozkey::manual::detail
