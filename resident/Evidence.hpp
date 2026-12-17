#pragma once

#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace resident {
using LineNumbers = std::vector<unsigned>;

struct Evidence {
	unsigned markerLine {};
	LineNumbers raw, profile, service, keyboard, openChange;
};

// Both producers use a fixed seven-column schema without escaped fields.
// Refer to the final CSV so timestamps that share a millisecond stay distinct.
inline std::vector<Evidence>
CollectEvidence(const std::vector<std::string> &lines) {
	std::vector<Evidence> results;
	Evidence current;
	std::string_view process, thread;
	unsigned lineNumber = 1; // CSV header
	for (std::string_view row : lines) {
		++lineNumber;
		const auto nextField = [&row] {
			const auto separator = row.find(',');
			const auto field = row.substr(0, separator);
			row = separator == row.npos ? std::string_view {}
										: row.substr(separator + 1);
			return field;
		};
		nextField(); // UTC
		const auto pid = nextField();
		const auto tid = nextField();
		const auto source = nextField();
		nextField(); // Event ID
		const auto event = nextField();
		if (source == "resident") {
			const bool valid = pid != "0" && tid != "0" && event != "lock" &&
							   event != "unlock" &&
							   !row.contains("focus=false");
			if (!valid || pid != process || tid != thread) {
				current = {};
			}
			process = valid ? pid : std::string_view {};
			thread = valid ? tid : std::string_view {};
			if (event == "marker") {
				current.markerLine = lineNumber;
				results.push_back(std::exchange(current, Evidence {}));
			} else if (valid && event == "toggle.down") {
				current.raw.push_back(lineNumber);
			}
			continue;
		}
		if (pid != process || tid != thread || pid == "0" || tid == "0") {
			continue;
		}
		if (source == "mozkey") {
			if (event.starts_with("tip.keyboard.") &&
				event != "tip.keyboard.observation") {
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

inline std::string LinesJson(const LineNumbers &numbers) {
	std::string json = "[";
	for (const auto number : numbers) {
		if (json.size() > 1) {
			json += ',';
		}
		json += std::to_string(number);
	}
	return json + ']';
}

inline std::string EvidenceJson(const std::vector<Evidence> &results) {
	std::string json = "[";
	for (const auto &item : results) {
		if (json.size() > 1) {
			json += ',';
		}
		json += std::format(
			R"({{"markerLine":{},"raw":{},"profile":{},"service":{},"keyboard":{},"openChange":{}}})",
			item.markerLine, LinesJson(item.raw), LinesJson(item.profile),
			LinesJson(item.service), LinesJson(item.keyboard),
			LinesJson(item.openChange));
	}
	return json + ']';
}
} // namespace resident
