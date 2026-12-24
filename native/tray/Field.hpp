#pragma once

#include "../observation/Observation.hpp"
#include "../../resident/History.hpp"
#include "../../resident/Toggle.hpp"

#include <vector>

namespace mozkey::tray {

// Before merging ETL rows, remove unmarked runs even when their PID and
// TID match a marked input. Keep the anonymous boundaries and user reports.
inline std::vector<std::string> MarkedFields(const resident::History &history) {
	using enum resident::History::Kind;
	std::vector<std::string> lines;
	std::size_t start {};
	bool marked {};
	for (const auto &row : history.rows) {
		if (row.kind == Boundary) {
			if (!marked) {
				lines.resize(start);
			}
			lines.push_back(row.csv);
			start = lines.size();
			marked = false;
		} else {
			marked |= row.kind == Marker;
			lines.push_back(row.csv);
		}
	}
	if (!marked) {
		lines.resize(start);
	}
	return lines;
}

class Field {
public:
	void Select(const std::optional<observation::Target> &target, std::uint64_t tick,
		resident::ToggleFilter &toggle, resident::Comparison &comparison, auto boundary) {
		if (target && target == target_) {
			return;
		}
		toggle.SuppressHeld();
		comparison = {};
		if (target_) {
			boundary();
		}
		target_ = target;
		since_ = tick;
	}

	[[nodiscard]] bool Accept(std::uint64_t now, std::uint32_t messageTime) const {
		// GetMessageTime wraps at 32 bits. Reject queued input from before
		// the last successful selection, including the transition tick itself.
		const auto age = static_cast<std::uint32_t>(now) - messageTime;
		return target_ && now >= since_ && now - since_ > age;
	}

private:
	std::optional<observation::Target> target_;
	std::uint64_t since_ {};
};

} // namespace mozkey::tray
