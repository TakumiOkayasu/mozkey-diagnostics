#pragma once

#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace resident {
using LineNumbers = std::vector<unsigned>;

struct Evidence {
	unsigned markerLine {};
	LineNumbers raw {};
	LineNumbers profile {};
	LineNumbers service {};
	LineNumbers keyboard {};
	LineNumbers openChange {};
};

// Both producers use a fixed seven-column schema without escaped fields.
// Refer to the final CSV so timestamps that share a millisecond stay distinct.
inline std::string_view NextField(std::string_view &row) {
	const auto separator = row.find(',');
	if (separator == row.npos) {
		return std::exchange(row, std::string_view {});
	}
	const auto field = row.substr(0, separator);
	row.remove_prefix(separator + 1);
	return field;
}

inline std::vector<Evidence> CollectEvidence(const std::vector<std::string> &lines) {
	std::vector<Evidence> results {};
	Evidence current {};
	std::string_view process {};
	std::string_view thread {};
	unsigned lineNumber = 1; // CSV header
	for (std::string_view row : lines) {
		++lineNumber;
		NextField(row); // UTC
		const auto pid = NextField(row);
		const auto tid = NextField(row);
		const auto source = NextField(row);
		NextField(row); // Event ID
		const auto event = NextField(row);
		if (source == "resident") {
			const bool hasTarget = pid != "0" && tid != "0";
			const bool sessionChanged = event == "lock" || event == "unlock";
			const bool focused = !row.contains("focus=false");
			const bool trackTarget = hasTarget && !sessionChanged && focused;
			if (!trackTarget || pid != process || tid != thread) {
				current = {};
			}
			process = trackTarget ? pid : std::string_view {};
			thread = trackTarget ? tid : std::string_view {};
			if (event == "marker") {
				current.markerLine = lineNumber;
				results.push_back(std::exchange(current, Evidence {}));
			} else if (trackTarget && event == "toggle.down") {
				current.raw.push_back(lineNumber);
			}
			continue;
		}
		if (pid != process || tid != thread || pid == "0" || tid == "0") {
			continue;
		}
		if (source == "mozkey") {
			if (event.starts_with("tip.keyboard.") && event != "tip.keyboard.observation") {
				current.keyboard.push_back(lineNumber);
			} else if (event == "tip.mode.open_change") {
				current.openChange.push_back(lineNumber);
			}
		} else if (source == "windows-tsf-msctf") {
			if (event.starts_with("input_profile.")) {
				current.profile.push_back(lineNumber);
			} else if (row == "service=MozcCompatible") {
				current.service.push_back(lineNumber);
			}
		}
	}
	return results;
}

inline std::string JsonArray(const auto &items, auto render) {
	auto elements = items | std::views::transform(render);
	auto joined = elements | std::views::join_with(',');
	return std::format("[{}]", std::ranges::to<std::string>(joined));
}

inline std::string LinesJson(const LineNumbers &numbers) {
	return JsonArray(numbers, [](unsigned number) { return std::to_string(number); });
}

inline std::string EvidenceJson(const std::vector<Evidence> &results) {
	return JsonArray(results, [](const Evidence &item) {
		constexpr auto pattern =
			R"({{"markerLine":{},"raw":{},"profile":{},"service":{},"keyboard":{},)"
			R"("openChange":{}}})";
		return std::format(
			pattern,
			item.markerLine,
			LinesJson(item.raw),
			LinesJson(item.profile),
			LinesJson(item.service),
			LinesJson(item.keyboard),
			LinesJson(item.openChange)
		);
	});
}
} // namespace resident
