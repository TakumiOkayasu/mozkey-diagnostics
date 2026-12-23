#include "Input.hpp"
#include "../../resident/Evidence.hpp"

#include <algorithm>
#include <regex>

namespace mozkey::analysis {
namespace {

struct Marker {
	Instant time;
	std::string pid;
	std::string tid;
	std::string layout;
	std::string provider;
	std::string result;
	resident::Evidence evidence;
	bool loss;
};

std::vector<std::string> Lines(std::string_view csv)
{
	std::vector<std::string> rows;
	for (const auto line : csv | std::views::split('\n')) {
		std::string_view row {line};
		if (row.ends_with('\r')) {
			row.remove_suffix(1);
		}
		if (row.empty() && line.end() == csv.end()) {
			break;
		}
		Require(row.size() >= 26 && std::ranges::count(row, ',') == 6);
		rows.emplace_back(row);
	}
	Require(!rows.empty() && rows.front() == "utc,pid,tid,source,event_id,event,details");
	rows.erase(rows.begin());
	return rows;
}

bool Loss(const Json& report)
{
	bool loss = !report.value("traceLossKnown", true) || report.value("historyTruncated", false);
	for (const auto* field : {"rejected", "eventsLost", "buffersLost"}) {
		if (report.contains(field)) {
			Require(report.at(field).is_number_unsigned());
			loss |= report.at(field) != 0;
		}
	}
	return loss;
}

std::vector<Marker> ReadMarkers(const std::filesystem::path& path)
{
	const auto entries = archive::Read(path);
	Require(entries.size() == 2);
	const auto report = Manifest(entries, "report.json");
	const auto rows = Lines(Member(entries, "timeline.csv"));
	const auto evidence = resident::CollectEvidence(rows);
	Require(report.at("markers").is_number_unsigned() && report.at("markers") == evidence.size());
	const auto& references = report.at("evidence");
	Require(references.is_array() && references.size() == evidence.size());
	const bool loss = Loss(report);
	std::vector<Marker> result;
	for (std::size_t index = 0; index < evidence.size(); ++index) {
		// Rebuild the interval exactly like the resident writer, including focus boundaries.
		const auto& item = evidence[index];
		const auto& input = references.at(index);
		Require(input.at("markerLine").is_number_unsigned() && input.at("markerLine") == item.markerLine);
		auto check = [&](const char* key, const resident::LineNumbers& expected) {
			const auto& refs = input.at(key);
			Require(refs.is_array() && refs == expected &&
				std::ranges::all_of(refs, [](const Json& ref) { return ref.is_number_unsigned(); }));
		};
		check("raw", item.raw);
		check("keyboard", item.keyboard);
		check("openChange", item.openChange);
		check("profile", item.profile);
		check("service", item.service);

		const auto& row = rows.at(item.markerLine - 2);
		static const std::regex pattern {
			R"(([^,]+),([1-9][0-9]{0,9}),([1-9][0-9]{0,9}),resident,,marker,hkl=(0x[0-9A-F]{8}) )"
			R"(focus=true provider=(registered|notObserved|unknown) hklVsOpposite=(?:same|changed|unknown) )"
			R"(result=(stuck|ime-x|works))"
		};
		std::smatch match;
		if (row.size() <= 256 && std::regex_match(row, match, pattern)) {
			result.push_back({Timestamp(match[1].str()), match[2], match[3], match[4],
				match[5], match[6], item, loss});
		}
	}
	return result;
}

} // namespace

std::string CompareResident(const std::filesystem::path& failure, const std::filesystem::path& recovery)
{
	const auto left = ReadMarkers(failure);
	const auto before = std::ranges::find_if(left | std::views::reverse,
		[](const Marker& marker) { return marker.result != "works"; });
	Require(before != left.rend());
	const auto right = ReadMarkers(recovery);
	const auto after = std::ranges::find_if(right, [&](const Marker& marker) {
		return marker.result == "works" && marker.pid == before->pid && marker.tid == before->tid &&
			marker.time > before->time;
	});
	Require(after != right.end());
	const auto& a = before->evidence;
	const auto& b = after->evidence;
	return std::format("障害 ({}) → 復旧 (works) / timeline.csv {} → {} 行目\n{}"
		"HKL  {} → {}\nprovider  {} → {}\nkeyboard  {} → {}\nopenChange  {} → {}\n"
		"profile  {} → {}\nraw  {} → {}\nservice  {} → {}\n",
		before->result, a.markerLine, b.markerLine,
		before->loss || after->loss ? "欠落あり。記録件数だけでは判断できません。\n" : "",
		before->layout, after->layout, before->provider, after->provider, a.keyboard.size(), b.keyboard.size(),
		a.openChange.size(), b.openChange.size(), a.profile.size(), b.profile.size(),
		a.raw.size(), b.raw.size(), a.service.size(), b.service.size());
}

} // namespace mozkey::analysis
