#pragma once

#include <algorithm>
#include <format>
#include <set>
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

struct SharedCounts {
	unsigned tip {};
	unsigned tsf {};
};

// Work on the sorted rows before assigning evidence line numbers. Keep an
// anonymous boundary so returning to the same app cannot join two observations.
inline SharedCounts LimitToMarkedTargets(std::vector<std::string> &lines) {
	using Target = std::pair<std::string, std::string>;
	std::set<Target> marked;
	for (std::string_view row : lines) {
		NextField(row);
		const auto pid = NextField(row);
		const auto tid = NextField(row);
		if (NextField(row) == "resident" && NextField(row).empty() && NextField(row) == "marker" &&
			row.contains("focus=true") && !pid.empty() && !tid.empty() && pid != "0" && tid != "0") {
			marked.emplace(pid, tid);
		}
	}
	SharedCounts counts {};
	Target active;
	std::string_view boundaryTime;
	for (auto &line : lines) {
		std::string_view row = line;
		const auto utc = NextField(row);
		const Target target {NextField(row), NextField(row)};
		const auto source = NextField(row);
		NextField(row);
		const auto event = NextField(row);
		if (source == "resident") {
			const bool boundary = event == "lock" || event == "unlock";
			const bool share = !boundary && row.contains("focus=true") && marked.contains(target);
			if (share) {
				boundaryTime = event == "marker" ? std::string_view {} : utc;
				active = target;
			} else {
				active = {};
				if (event == "marker") {
					// Keep the reported symptom without attributing it to a window.
					const auto offset = row.rfind("result=");
					const auto result = offset == row.npos ? "result=unknown" : row.substr(offset);
					line = std::format("{},0,0,resident,,marker,focus=false {}", utc, result);
				} else if (event.starts_with("toggle.")) {
					// Drop the unmarked key and its timestamp. If an interval
					// was open, close it at the last shareable timestamp.
					line = boundaryTime.empty() ? std::string {} :
						std::format("{},0,0,resident,,state,focus=false", boundaryTime);
				} else {
					line = std::format("{},0,0,resident,,{},focus=false", utc, boundary ? event : "state");
				}
				boundaryTime = {};
			}
		} else if (active.first.empty() || target != active) {
			line.clear();
		} else {
			boundaryTime = utc;
			if (source == "mozkey") {
				++counts.tip;
			} else {
				++counts.tsf;
			}
		}
	}
	std::erase(lines, std::string {});
	return counts;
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
