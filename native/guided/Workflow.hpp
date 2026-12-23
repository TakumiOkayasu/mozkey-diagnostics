#pragma once

#include "GuidedCore.hpp"

namespace mozkey::guided::detail {

using manual::detail::Clock;

struct Plan {
	manual::detail::Request recording;
	bool focusSafe {};
};

[[nodiscard]] std::expected<Plan, Exit> Parse(std::span<const std::wstring_view> args);
[[nodiscard]] archive::Entry Evidence(const Answer &answer, Clock::time_point marked, Clock::time_point read,
	const std::optional<observation::Snapshot> &snapshot, std::uint32_t suffix);

} // namespace mozkey::guided::detail
