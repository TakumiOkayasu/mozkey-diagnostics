#pragma once

#include "../observation/Observation.hpp"

namespace mozkey::buttons {

enum class Operation { ObserveX, ClickLeft, Hover, ClickRight };

[[nodiscard]] std::expected<observation::Observation, observation::Failure> Observe(
	Operation operation, const observation::Target& target, const observation::Options& options,
	const observation::Prompts& prompts, const observation::Cancelled& cancelled);

} // namespace mozkey::buttons
