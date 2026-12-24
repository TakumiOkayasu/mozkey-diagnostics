#include "Analysis.hpp"
#include "Archive.hpp"

#include <array>
#include <chrono>
#include <format>
#include <iostream>
#include <sstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using namespace mozkey;
using Json = nlohmann::json;

namespace {

void Check(bool valid, const char* reason)
{
	if (!valid) {
		throw std::runtime_error(reason);
	}
}

struct Example {
	bool patched {};
	bool manual {};
	bool loss {};
	bool mismatch {};
	bool click {};
	bool early {};
	bool omit {};
	bool different {};
	bool brokenPair {};
	bool foreign {};
	bool sameInstant {};
};

archive::Entries Old(Example setup)
{
	archive::Entries entries;
	auto trials = Json::array();
	for (const bool locked : {false, true}) {
		const bool works = !locked || setup.patched;
		const int id = locked ? 2 : 1;
		trials.push_back({
			{"id", id}, {"pairId", locked && setup.brokenPair ? 2 : 1}, {"locked", locked},
			{"operation", setup.click ? "ClickLeft" : "Toggle"}, {"status", "Recorded"},
			{"answer", setup.click ? (works ? "Switched" : "NoChange") : (works ? "Hiragana" : "A")},
			{"method", setup.click ? Json(nullptr) : Json("US")}, {"tip", "Paired"}, {"events", {{"mozkey", 6}}}
		});
		std::string csv = R"("utc","pid","tid","source","event","details")" "\r\n";
		auto row = [&](int time, const char* source, const char* event, const std::string& details, int tid = 2) {
			csv += std::format("\"2026-01-01T00:00:0{}.{:03}Z\",\"1\",\"{}\",\"{}\",\"{}\",\"{}\"\r\n",
				id, time, tid, source, event, details);
		};
		const auto build = "version=10400 recovery=" + std::to_string(setup.patched);
		const std::string snapshot = "hr=0 document=1 top_hr=0 context=1 managed=";
		row(0, "win32", "baseline", "stable=True focus=True");
		if (locked) {
			row(10, "win32", "session.lock", "");
			row(20, "win32", "session.unlock", "");
			if (setup.manual) {
				row(30, "win32", "target.retry", "");
			}
		}
		row(100, "win32", "before", "");
		row(110, "mozkey", "tip.diagnostic.build", build);
		row(120, "mozkey", "tip.focus.snapshot", snapshot + std::to_string(!locked));
		row(200, "win32", "tip.reply", "Acknowledged");
		if (setup.early) {
			row(250, "mozkey", "tip.context.recovery", "document=1 managed=1");
		}
		row(300, "win32", "toggle.down", "device=PRIVATE_CANARY,secret");
		row(310, "mozkey", setup.click ? "tip.mode.context" : "tip.keyboard.down",
			"hr=0 context=1 managed=" + std::to_string(!locked));
		if (locked && setup.patched && !setup.omit && !setup.early) {
			row(setup.sameInstant ? 310 : 315, "mozkey", "tip.context.recovery",
				"document=1 managed=1", setup.foreign ? 3 : 2);
		}
		row(320, "mozkey", "tip.keyboard.down_result", "hr=0 eaten=" + std::to_string(works));
		row(400, "win32", "toggle.up", "");
		row(700, "win32", "after", "");
		row(710, "mozkey", "tip.diagnostic.build", setup.mismatch ? "version=10400 recovery=0" : build);
		row(720, "mozkey", "tip.focus.snapshot", snapshot + std::to_string(works));
		row(800, "win32", "tip.reply", "Acknowledged");
		entries.push_back({"trial-" + std::to_string(id) + "/timeline.csv", csv});
	}
	Json capture {
		{"schema", 1}, {"keyboard", "External"}, {"layout", setup.different ? "JIS" : "US"},
		{"target", "External"}, {"traceComplete", !setup.loss}, {"trials", trials}
	};
	entries.push_back({"capture.json", capture.dump()});
	return entries;
}

Json Analyze(const fs::path& path, const fs::path& compare = {}, bool reject = false)
{
	const auto left = path.wstring();
	const auto right = compare.wstring();
	const std::array<std::wstring_view, 4> args {L"-AnalyzeZip", left, L"-RecoveryZip", right};
	std::ostringstream summary;
	auto* output = std::cout.rdbuf(summary.rdbuf());
	const int result = analysis::Run(std::span {args}.first(compare.empty() ? 2 : 4));
	std::cout.rdbuf(output);
	if (reject) {
		Check(result != 0 && summary.str().empty(), "Accepted invalid analysis input");
		return nullptr;
	}
	Check(result == 0, "Could not analyze an immediate ZIP");
	Check(!summary.str().contains("PRIVATE_CANARY") && !summary.str().contains("2026-01-01"),
		"Raw data in summary");
	return Json::parse(summary.str());
}

void Native(const fs::path& folder)
{
	Json trial {
		{"id", 1}, {"pairId", nullptr}, {"operation", "Toggle"}, {"status", "Recorded"}, {"locked", true},
		{"answer", "A"}, {"method", "Unknown"}, {"tip", "Paired"}, {"win32Available", false},
		{"keys", "SingleToggle"}, {"return", "Manual"}, {"facts", Json::array({"BothAnswered", "PairedContext", "ToggleWithinInterval"})}
	};
	auto save = [&](const std::string& name, bool complete = true) {
		const Json capture {
			{"schema", 1}, {"keyboard", "Unknown"}, {"layout", "Unknown"}, {"target", "External"},
			{"traceComplete", complete}, {"trials", Json::array({trial})}
		};
		archive::Save(folder / name, archive::Entries {{"capture.json", capture.dump()}});
		return folder / name;
	};
	const auto result = Analyze(save("new.zip")).at("trials").at(0);
	Check(result.at("manualReturn") == true && result.at("facts") == trial.at("facts") &&
		result.at("recovery").is_null() && result.at("evidence").empty(),
		"Lost native facts or synthesized evidence");
	const auto paired = trial;
	trial["facts"] = {"BothAnswered", "ToggleWithinInterval", "RecoveredDuringTest", "ReusedOnPress"};
	const auto recovered = trial;
	auto read = [&](bool valid, bool complete = true) {
		static unsigned next {};
		const auto path = save("compact-" + std::to_string(++next) + ".zip", complete);
		auto output = Analyze(path, {}, !valid);
		if (valid) {
			Check(output.at("trials").at(0).at("facts") == trial.at("facts"), "Changed the observed sequence");
		}
	};
	read(true);
	read(false, false);
	for (auto tip : {"NoReply", "NotRequested", "Unavailable", "TraceUnavailable", "Unmatched"}) {
		trial["tip"] = tip;
		read(false);
	}
	trial = recovered;
	for (auto keys : {"Incomplete", "Ambiguous", "NotObserved", "AltOnly"}) {
		trial["keys"] = keys;
		read(false);
	}
	trial = recovered;
	for (auto contradiction : {"UnknownBuild", "IncompleteTrace", "AmbiguousOperation", "MissingSummary",
			"NoCallbackObserved", "ConflictingSummaries", "OtherCallbacksObserved", "UnmatchedInquiry",
			"BothAnswered", "ToggleWithinInterval", "RecoveredDuringTest", "ReusedOnPress"}) {
		trial["facts"] = recovered.at("facts");
		trial["facts"].push_back(contradiction);
		read(false);
	}
	trial["facts"] = {"BothAnswered", "ToggleWithinInterval", "ReusedOnPress"};
	read(false);
	trial["facts"] = {"BothAnswered", "ToggleWithinInterval", "ReusedOnPress", "RecoveredDuringTest"};
	read(false);
	trial["facts"] = {"ToggleWithinInterval", "RecoveredDuringTest"};
	read(false);
	trial["facts"] = {"BothAnswered", "RecoveredDuringTest"};
	read(false);
	trial["keys"] = "AltToggle";
	trial["facts"] = {"BothAnswered", "ToggleWithinInterval", "RecoveredDuringTest"};
	read(true);
	trial = paired;
	trial["facts"] = {"BothAnswered", "MissingSummary", "UnknownBuild"};
	read(true);
	trial["tip"] = "TraceUnavailable";
	trial["facts"] = {"BothAnswered", "IncompleteTrace"};
	read(true, false);
	trial["tip"] = "NotRequested";
	trial["facts"] = {"UnmatchedInquiry"};
	read(true);
	read(true, false);
	trial = paired;
	trial["operation"] = "ClickLeft";
	trial["answer"] = "Switched";
	trial["method"] = nullptr;
	trial.erase("keys");
	trial["tip"] = "Unmatched";
	trial["facts"] = {"BothAnswered", "LeftClickNotified", "OpenChangeNotified"};
	read(true);
	read(false, false);
	trial["facts"] = {"BothAnswered", "OpenChangeNotified"};
	read(false);
	trial["operation"] = "ClickRight";
	trial["answer"] = "Opened";
	trial["facts"] = {"BothAnswered", "PopupRequested"};
	read(false);
	trial["facts"] = {"BothAnswered", "RightClickNotified", "PopupRequested"};
	read(true);
	trial = paired;
	trial["facts"] = {"PRIVATE_CANARY"};
	Analyze(save("unsafe.zip"), {}, true);
	trial.erase("facts");
	Analyze(save("missing.zip"), {}, true);
}

} // namespace

int main()
{
	const auto folder = fs::temp_directory_path() /
		("immediate-analysis-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	Check(fs::create_directory(folder), "Temporary folder in use");
	unsigned next {};
	auto save = [&](Example example) {
		const auto path = folder / (std::to_string(++next) + ".zip");
		archive::Save(path, Old(example));
		return path;
	};
	const auto stock = save({});
	const auto locked = Analyze(stock).at("trials").at(1);
	Check(locked.at("before") == 0 && locked.at("after") == 0 && locked.at("recovery") == 0,
		"Lost stock build or focus snapshots");
	Check(locked.at("evidence").at(1) == Json {{"row", 10}, {"stage", "UnmanagedKey"}},
		"Lost exact CSV reference");
	auto outcome = [&](Example updated) {
		const auto base = updated.click ? save({.click = true}) : stock;
		return Analyze(base, save(updated)).at("comparisons").at(0).at("outcome").get<std::string>();
	};
	Check(outcome({.patched = true}) == "RecoveryObserved", "Missed observed recovery");
	Check(outcome({.patched = true, .click = true}) == "RecoveryObserved", "Missed left-click recovery");
	for (auto setup : {Example {}, Example {.patched = true, .manual = true}, Example {.patched = true, .loss = true},
			Example {.patched = true, .mismatch = true}, Example {.patched = true, .different = true},
			Example {.patched = true, .brokenPair = true}}) {
		Check(outcome(setup) == "Inconclusive", "Compared mismatched trials");
	}
	for (auto setup : {Example {.patched = true, .early = true}, Example {.patched = true, .omit = true},
			Example {.patched = true, .foreign = true}, Example {.patched = true, .sameInstant = true}}) {
		Check(outcome(setup) == "AnswerChanged", "Inferred recovery from row order or another target");
	}
	Native(folder);
	fs::remove_all(folder);
}
