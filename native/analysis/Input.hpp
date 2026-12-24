#pragma once

#include "Archive.hpp"

#include <chrono>
#include <set>
#include <stdexcept>
#include <string_view>

#include <nlohmann/json.hpp>

namespace mozkey::analysis {

using Json = nlohmann::json;
using Instant = std::chrono::sys_time<std::chrono::duration<long long, std::ratio<1, 10'000'000>>>;

inline void Require(bool valid)
{
	if (!valid) {
		throw std::runtime_error("Invalid diagnostic report");
	}
}

[[nodiscard]] const std::string& Member(const archive::Entries& entries, std::string_view name);
[[nodiscard]] Json Manifest(const archive::Entries& entries, std::string_view name);
[[nodiscard]] Instant Timestamp(std::string_view text);
[[nodiscard]] std::string CompareResident(const std::filesystem::path& failure,
	const std::filesystem::path& recovery);

} // namespace mozkey::analysis
