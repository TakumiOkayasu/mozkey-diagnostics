#pragma once

#include <utility>
#include <vector>

namespace mozkey::diagnosis {

enum class Answer { Stuck, Switched, ImeX, Other, Unanswered };

// Only the final renderer needs the vocabulary of the report.
enum class Fact {
	ReportedStuck, ReportedSwitched, ReportedX, OtherAnswer, NoAnswer,
	BothAnswered, PairedContext, UnmatchedInquiry, MissingSummary, IncompleteTrace, UnknownBuild,
	ConflictingSummaries, AmbiguousOperation, NoCallbackObserved, OtherCallbacksObserved, ToggleWithinInterval,
	RecoveredDuringTest, ReusedOnPress
};

class Explanation {
	friend class ToggleTrial;
	std::vector<Fact> facts_;
	explicit Explanation(std::vector<Fact> facts) : facts_(std::move(facts)) {}

public:
	void ReportTo(auto &&render) const {
		for (const auto fact : facts_) {
			render(fact);
		}
	}
};

class ToggleTrial {
	enum class Interval { Missing, Quiet, Other, Toggle, Conflict };
	enum class Recovery { None, Recovered, Reused, Ambiguous };

	Interval interval_ = Interval::Missing;
	Recovery recovery_ = Recovery::None;
	bool answered_ {};
	bool paired_ {};
	bool interrupted_ {};
	bool unknown_ {};
	bool matched_probe_ {};

	void Summarize(Interval value) {
		interval_ = interval_ == Interval::Missing ? value : Interval::Conflict;
	}

	static Fact Report(Answer answer) {
		switch (answer) {
		case Answer::Stuck: return Fact::ReportedStuck;
		case Answer::Switched: return Fact::ReportedSwitched;
		case Answer::ImeX: return Fact::ReportedX;
		case Answer::Other: return Fact::OtherAnswer;
		case Answer::Unanswered: return Fact::NoAnswer;
		}
		std::unreachable();
	}

	Fact Assessment() const {
		using enum Fact;
		if (interrupted_) {
			return IncompleteTrace;
		}
		if (interval_ != Interval::Conflict && (recovery_ == Recovery::Ambiguous ||
			(recovery_ != Recovery::None && interval_ != Interval::Toggle))) {
			return AmbiguousOperation;
		}
		switch (interval_) {
		case Interval::Missing: return MissingSummary;
		case Interval::Other: return OtherCallbacksObserved;
		case Interval::Quiet: return NoCallbackObserved;
		case Interval::Toggle: return ToggleWithinInterval;
		case Interval::Conflict: return ConflictingSummaries;
		}
		std::unreachable();
	}

public:
	void AcknowledgeBoth() { answered_ = true; }
	void ConfirmContextPair() { paired_ = true; }
	void ToggleInInterval() { Summarize(Interval::Toggle); }
	void OtherCallbacksInInterval() { Summarize(Interval::Other); }
	void NoCallbacksInInterval() { Summarize(Interval::Quiet); }
	void Interrupt() { interrupted_ = true; }
	void AcceptProbeSummary() {
		matched_probe_ = true;
		ToggleInInterval();
	}
	void UnknownVersion() { unknown_ = true; }
	void LoseAssociation() { recovery_ = Recovery::Ambiguous; }
	void RecoveredDuringTest() {
		recovery_ = recovery_ == Recovery::None ? Recovery::Recovered : Recovery::Ambiguous;
	}
	void ReusedOnPress() {
		recovery_ = recovery_ == Recovery::Recovered ? Recovery::Reused : Recovery::Ambiguous;
	}

	[[nodiscard]] Explanation Finish(Answer answer) const {
		std::vector facts {Report(answer), answered_ ? Fact::BothAnswered : Fact::UnmatchedInquiry};
		if (answered_) {
			const auto finding = Assessment();
			const bool paired_snapshots = paired_ && finding != Fact::AmbiguousOperation && finding != Fact::IncompleteTrace;
			if (paired_snapshots || (matched_probe_ && finding == Fact::ToggleWithinInterval)) {
				facts.push_back(Fact::PairedContext);
			}
			facts.push_back(finding);
			const bool has_recovery = finding == Fact::ToggleWithinInterval && recovery_ != Recovery::None;
			if (unknown_ || (has_recovery && !matched_probe_)) {
				facts.push_back(Fact::UnknownBuild);
			} else if (has_recovery) {
				facts.push_back(Fact::RecoveredDuringTest);
				if (recovery_ == Recovery::Reused) {
					facts.push_back(Fact::ReusedOnPress);
				}
			}
		}
		return Explanation {std::move(facts)};
	}
};

} // namespace mozkey::diagnosis
