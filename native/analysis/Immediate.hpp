#pragma once

#include "Input.hpp"

#include <optional>

namespace mozkey::analysis {

enum class Operation { Toggle, ObserveX, ClickLeft, Hover, ClickRight };

struct Focus {
	bool patched;
	bool before;
	bool after;
	bool unmanaged;
	bool observed;
};

struct Timeline {
	bool manual {};
	std::optional<Focus> focus;
	Json evidence = Json::array();
};

[[nodiscard]] Timeline Inspect(const std::string& csv, Operation operation, bool locked, bool paired);
[[nodiscard]] Json Analyze(const std::filesystem::path& source, const std::filesystem::path& recovery);

} // namespace mozkey::analysis
