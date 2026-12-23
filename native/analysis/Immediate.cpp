#include "Immediate.hpp"

#include <algorithm>
#include <array>
#include <span>
#include <utility>

namespace mozkey::analysis {
namespace {

bool Listed(const Json& value, std::initializer_list<std::string_view> allowed)
{
	return value.is_string() && std::ranges::contains(allowed, value.get_ref<const std::string&>());
}

struct Definition {
	Operation operation;
	const char* label;
	const char* symptom;
	const char* success;
	const char* failure;
};

constexpr std::array operations {
	Definition {Operation::Toggle, "Toggle", "Toggle", "Hiragana", "A"},
	Definition {Operation::ObserveX, "ObserveX", "ImeX", "Appeared", "Absent"},
	Definition {Operation::ClickLeft, "ClickLeft", "ImeButton", "Switched", "NoChange"},
	Definition {Operation::Hover, "Hover", "ImeButton", "Shown", "NotShown"},
	Definition {Operation::ClickRight, "ClickRight", "ImeButton", "Opened", "NotOpened"}
};

struct Trial {
	Operation operation;
	unsigned id;
	unsigned pair;
	bool locked;
	bool recorded;
	bool succeeded;
	bool failed;
	bool manual {};
	std::optional<Focus> focus;
	Json summary;
};

unsigned Identifier(const Json& value)
{
	Require(value.is_number_unsigned() && value >= 1 && value <= 9999);
	return value.get<unsigned>();
}

Trial Metadata(const Json& input)
{
	const auto def = std::ranges::find_if(operations, [&](const Definition& item) {
		return input.at("operation") == item.label;
	});
	Require(def != operations.end() && input.at("locked").is_boolean() && input.at("tip").is_string());
	const auto id = Identifier(input.at("id"));
	const auto pair = input.value("pairId", Json(nullptr));
	const auto& status = input.at("status");
	Require(Listed(status, {"Recorded", "Unavailable", "NotAttempted", "Cancelled"}));
	const auto& answer = input.at("answer");
	Require(Listed(answer, {def->success, def->failure, "Unknown", "NotAttempted"}) ||
		(def->operation == Operation::Toggle && Listed(answer, {"X", "Other"})));
	const auto method = input.value("method", Json(nullptr));
	Require(method.is_null() || (def->operation == Operation::Toggle && Listed(method, {"US", "JIS", "Unknown"})));
	const auto reason = input.value("missingReason", Json(nullptr));
	Require(reason.is_null() || Listed(reason, {"ForegroundUnstable", "GuiQueryFailed", "FocusMissing",
		"FocusProcessMismatch", "ProcessChanged", "FocusThreadChanged", "WindowChanged", "FocusWindowChanged",
		"TargetUnavailable", "LockNotObserved", "WrongSession", "Cancelled", "ObservationIncomplete",
		"ObservationInterrupted", "TipNotInstalled", "TipNoReply", "TipUnmatched"}));
	const bool locked = input.at("locked").get<bool>();
	Json summary {
		{"id", id}, {"pairId", pair}, {"symptom", def->symptom}, {"operation", def->label}, {"locked", locked},
		{"status", status}, {"answer", answer}, {"method", method}, {"missingReason", reason}, {"quality", status},
		{"manualReturn", false}, {"before", nullptr}, {"after", nullptr}, {"recovery", nullptr},
		{"evidence", Json::array()}
	};
	return {def->operation, id, pair.is_null() ? 0U : Identifier(pair), locked, status == "Recorded",
		answer == def->success, answer == def->failure, false, {}, std::move(summary)};
}

// A compact capture has no CSV for cross-checking. Accept only a sequence the
// recorder can report, preserving the distinction between acknowledgement,
// an observed toggle and reuse of an earlier recovery.
using Facts = std::span<const Json>;

bool Take(Facts& facts, std::string_view expected)
{
	if (facts.empty() || !Listed(facts.front(), {expected})) {
		return false;
	}
	facts = facts.subspan(1);
	return true;
}

void CheckToggle(Facts& facts, const Json& tip, const Json& keys, bool complete)
{
	if (Take(facts, "UnmatchedInquiry")) {
		Require(Listed(tip, {"NotRequested", "NoReply", "Unavailable"}) ||
			tip == (complete ? "Unmatched" : "TraceUnavailable"));
		return;
	}
	Require(Take(facts, "BothAnswered"));
	Require(complete ? Listed(tip, {"Paired", "Unmatched"}) : tip == "TraceUnavailable");
	if (Take(facts, "PairedContext")) {
		Require(tip == "Paired");
	}
	if (Take(facts, "IncompleteTrace")) {
		Require(tip != "Paired");
	} else {
		Require(complete);
		if (Take(facts, "ToggleWithinInterval")) {
			if (Take(facts, "RecoveredDuringTest")) {
				Require(tip == "Paired" && Listed(keys, {"AltToggle", "SingleToggle"}));
				Take(facts, "ReusedOnPress");
				return;
			}
		} else if (Take(facts, "AmbiguousOperation")) {
			Require(tip != "Paired");
		} else {
			Require(Take(facts, "MissingSummary") || Take(facts, "ConflictingSummaries") ||
				Take(facts, "NoCallbackObserved") || Take(facts, "OtherCallbacksObserved"));
		}
	}
	Take(facts, "UnknownBuild");
}

void CheckButton(Facts& facts, Operation operation, const Json& tip, bool complete)
{
	if (Take(facts, "BothAnswered")) {
		Require(tip == "Unmatched");
	} else {
		Require(Listed(tip, {"NotRequested", "NoReply"}));
	}
	if (Take(facts, "IncompleteTrace")) {
		return;
	}
	Require(complete);
	if (Take(facts, "AmbiguousOperation")) {
		return;
	}
	if (operation == Operation::ClickLeft && Take(facts, "LeftClickNotified")) {
		Take(facts, "OpenChangeNotified");
	} else if (operation == Operation::ClickRight && Take(facts, "RightClickNotified")) {
		Take(facts, "PopupRequested");
	}
}

void ReadFacts(Trial& trial, const Json& input, bool complete)
{
	const auto keys = input.value("keys", Json(nullptr));
	const auto& restore = input.at("return");
	const auto& facts = input.at("facts");
	const auto& tip = input.at("tip");
	Require(Listed(restore, {"Manual", "Automatic", "NoLock"}) && trial.locked == (restore != "NoLock"));
	Require(facts.is_array() && facts.size() <= 12 && input.at("win32Available") == false);
	Require(input.at("answer") != "NotAttempted" && trial.summary.at("missingReason").is_null());
	Facts remaining {facts.get_ref<const Json::array_t&>()};
	if (trial.operation == Operation::Toggle) {
		Require(Listed(keys, {"AltToggle", "SingleToggle", "NotObserved", "AltOnly", "Incomplete", "Ambiguous"}));
		CheckToggle(remaining, tip, keys, complete);
		trial.summary["keys"] = keys;
	} else {
		Require(keys.is_null());
		CheckButton(remaining, trial.operation, tip, complete);
	}
	Require(remaining.empty());
	trial.manual = restore == "Manual";
	trial.summary["return"] = restore;
	trial.summary["facts"] = facts;
}

struct Capture {
	std::vector<Trial> trials;
	Json report;
};

Capture Read(const std::filesystem::path& path)
{
	const auto entries = archive::Read(path);
	Require(std::ranges::none_of(entries, [](const auto& file) { return file.name == "report.json"; }));
	const auto capture = Manifest(entries, "capture.json");
	const auto& keyboard = capture.at("keyboard");
	const auto& layout = capture.at("layout");
	const auto& target = capture.at("target");
	const auto& inputs = capture.at("trials");
	Require(Listed(keyboard, {"Internal", "External", "Unknown"}) && Listed(layout, {"US", "JIS", "Unknown"}) &&
		Listed(target, {"Internal", "External"}) && capture.at("traceComplete").is_boolean());
	Require(inputs.is_array() && !inputs.empty() && inputs.size() <= 32);
	const bool complete = capture.at("traceComplete").get<bool>();
	std::set<unsigned> ids;
	Capture result;
	result.report = {{"keyboard", keyboard}, {"layout", layout}, {"target", target},
		{"traceComplete", complete}, {"trials", Json::array()}};
	for (const auto& input : inputs) {
		auto trial = Metadata(input);
		Require(ids.insert(trial.id).second);
		Require(trial.recorded || !input.contains("facts"));
		if (trial.recorded) {
			auto& report = trial.summary;
			report["quality"] = complete ? "Unconfirmed" : "IncompleteTrace";
			if (input.contains("facts")) {
				// The compact format deliberately has no CSV or build identity.
				Require(entries.size() == 1);
				ReadFacts(trial, input, complete);
			} else {
				const auto& csv = Member(entries, "trial-" + std::to_string(trial.id) + "/timeline.csv");
				const auto& events = input.at("events");
				const bool paired = complete && input.at("tip") == "Paired" && events.contains("mozkey") &&
					events.at("mozkey").is_number_unsigned() && events.at("mozkey") >= 4;
				auto timeline = Inspect(csv, trial.operation, trial.locked, paired);
				trial.manual = timeline.manual;
				trial.focus = timeline.focus;
				report["evidence"] = std::move(timeline.evidence);
				if (trial.focus) {
					report["quality"] = "Paired";
					report["before"] = static_cast<int>(trial.focus->before);
					report["after"] = static_cast<int>(trial.focus->after);
					report["recovery"] = static_cast<int>(trial.focus->patched);
				}
			}
			report["manualReturn"] = trial.manual;
		}
		result.report["trials"].push_back(trial.summary);
		result.trials.push_back(std::move(trial));
	}
	return result;
}

const Trial* Pair(const Capture& capture, Operation operation, bool patched)
{
	const Trial* baseline {};
	const Trial* locked {};
	for (const auto& item : capture.trials) {
		if (item.operation != operation || !item.recorded) {
			continue;
		}
		if (locked || !item.focus || item.focus->patched != patched || item.manual || !item.pair) {
			return nullptr;
		}
		if (operation == Operation::Toggle && !Listed(item.summary.at("method"), {"US", "JIS"})) {
			return nullptr;
		}
		if (!baseline) {
			if (item.locked || !item.succeeded) {
				return nullptr;
			}
			baseline = &item;
		} else {
			if (!item.locked || (!item.succeeded && !item.failed) || item.id <= baseline->id ||
				item.pair != baseline->pair || item.summary.at("method") != baseline->summary.at("method")) {
				return nullptr;
			}
			locked = &item;
		}
	}
	return locked;
}

const char* Compare(const Capture& stock, const Capture& patched, Operation operation)
{
	for (const auto* key : {"keyboard", "layout", "target"}) {
		if (stock.report.at(key) == "Unknown" || stock.report.at(key) != patched.report.at(key)) {
			return "Inconclusive";
		}
	}
	const auto* a = Pair(stock, operation, false);
	const auto* b = Pair(patched, operation, true);
	if (!a || !b || a->summary.at("method") != b->summary.at("method")) {
		return "Inconclusive";
	}
	if (a->succeeded == b->succeeded) {
		return "SameAnswer";
	}
	const auto& left = *a->focus;
	const auto& right = *b->focus;
	const bool observed = a->failed && !left.before && !left.after && left.unmanaged &&
		!right.before && right.after && right.observed;
	return observed ? "RecoveryObserved" : "AnswerChanged";
}

} // namespace

Json Analyze(const std::filesystem::path& source, const std::filesystem::path& recovery)
{
	auto stock = Read(source);
	if (recovery.empty()) {
		return std::move(stock.report);
	}
	auto patched = Read(recovery);
	auto comparisons = Json::array();
	for (const auto& def : operations) {
		if (def.operation != Operation::Toggle && def.operation != Operation::ClickLeft) {
			continue;
		}
		if (std::ranges::contains(stock.trials, def.operation, &Trial::operation) ||
			std::ranges::contains(patched.trials, def.operation, &Trial::operation)) {
			comparisons.push_back({{"operation", def.label}, {"outcome", Compare(stock, patched, def.operation)}});
		}
	}
	return {{"comparisons", comparisons}, {"stock", stock.report}, {"patched", patched.report}};
}

} // namespace mozkey::analysis
