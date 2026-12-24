#include "Completion.hpp"

#include <nlohmann/json.hpp>

namespace mozkey::app {
namespace {

using namespace observation;
using diagnosis::Fact;
using nlohmann::json;

const char *Keys(KeyEvidence keys) {
	switch (keys) {
	case KeyEvidence::AltToggle: return "AltToggle";
	case KeyEvidence::SingleToggle: return "SingleToggle";
	case KeyEvidence::NotObserved: return "NotObserved";
	case KeyEvidence::AltOnly: return "AltOnly";
	case KeyEvidence::Incomplete: return "Incomplete";
	case KeyEvidence::Ambiguous: return "Ambiguous";
	}
	std::unreachable();
}

const char *Restored(Return restoration) {
	switch (restoration) {
	case Return::Manual: return "Manual";
	case Return::Automatic: return "Automatic";
	case Return::NoLock: return "NoLock";
	}
	std::unreachable();
}

const char *Replies(const Observation &observed, bool complete) {
	const auto first = observed.before.reply;
	const auto last = observed.after.reply;
	if (first == Reply::NotRequested && last == Reply::NotRequested) {
		return "NotRequested";
	}
	if (first == Reply::Unavailable && last == Reply::Unavailable) {
		return "Unavailable";
	}
	if (observed.before.Acknowledged() || observed.after.Acknowledged()) {
		return complete ? "Unmatched" : "TraceUnavailable";
	}
	return "NoReply";
}

void Append(json &trial, Fact fact) {
	using enum Fact;
	auto &facts = trial.at("facts");
	switch (fact) {
	case ReportedStuck: trial["answer"] = "A"; break;
	case ReportedSwitched: trial["answer"] = "Hiragana"; break;
	case ReportedX: trial["answer"] = "X"; break;
	case OtherAnswer: trial["answer"] = "Other"; break;
	case NoAnswer: trial["answer"] = "Unknown"; break;
	case PairedContext: trial["tip"] = "Paired"; break;
	case BothAnswered: facts.push_back("BothAnswered"); break;
	case UnmatchedInquiry: facts.push_back("UnmatchedInquiry"); break;
	case MissingSummary: facts.push_back("MissingSummary"); break;
	case IncompleteTrace: facts.push_back("IncompleteTrace"); break;
	case UnknownBuild: facts.push_back("UnknownBuild"); break;
	case ConflictingSummaries: facts.push_back("ConflictingSummaries"); break;
	case AmbiguousOperation: facts.push_back("AmbiguousOperation"); break;
	case NoCallbackObserved: facts.push_back("NoCallbackObserved"); break;
	case OtherCallbacksObserved: facts.push_back("OtherCallbacksObserved"); break;
	case ToggleWithinInterval: facts.push_back("ToggleWithinInterval"); break;
	case RecoveredDuringTest: facts.push_back("RecoveredDuringTest"); break;
	case ReusedOnPress: facts.push_back("ReusedOnPress"); break;
	}
}
} // namespace

archive::Entries Render(const Observation &observed, const diagnosis::Explanation &result, bool complete,
	diagnosis::Hardware hardware) {
	// Retain schema 1. No raw CSV, app names, window identities or trace IDs.
	json trial {
		{"id", 1}, {"pairId", nullptr}, {"symptom", "Toggle"}, {"operation", "Toggle"},
		{"locked", observed.restoration != Return::NoLock}, {"status", "Recorded"}, {"method", "Unknown"},
		{"missingReason", nullptr}, {"win32Available", false}, {"events", nullptr},
		{"eventsUnavailableReason", "Win32Unavailable"}, {"tip", Replies(observed, complete)},
		{"keys", Keys(observed.keys)}, {"return", Restored(observed.restoration)}, {"facts", json::array()}
	};
	result.ReportTo([&](Fact fact) { Append(trial, fact); });
	const json report {
		{"schema", 1}, {"keyboard", Label(hardware.keyboard)}, {"layout", Label(hardware.layout)}, {"target", "External"},
		{"traceComplete", complete}, {"trials", json::array({trial})}
	};
	return {{"capture.json", report.dump(2)}};
}
} // namespace mozkey::app
