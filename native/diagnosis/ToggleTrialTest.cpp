#include "ToggleTrial.hpp"

#include <cassert>
#include <vector>

using namespace mozkey::diagnosis;

struct Report {
	std::vector<Fact> facts;

	void operator()(Fact fact) { facts.push_back(fact); }
};

int main()
{
	using enum Fact;
	ToggleTrial missing;
	missing.AcknowledgeBoth();
	Report first;
	missing.Finish(Answer::Stuck).ReportTo(first);
	assert((first.facts == std::vector {ReportedStuck, BothAnswered, MissingSummary}));

	ToggleTrial quiet;
	quiet.AcknowledgeBoth();
	quiet.NoCallbacksInInterval();
	Report none;
	quiet.Finish(Answer::Unanswered).ReportTo(none);
	assert((none.facts == std::vector {NoAnswer, BothAnswered, NoCallbackObserved}));

	ToggleTrial incomplete;
	incomplete.AcknowledgeBoth();
	incomplete.ToggleInInterval();
	incomplete.Interrupt();
	Report interrupted;
	incomplete.Finish(Answer::Switched).ReportTo(interrupted);
	assert((interrupted.facts == std::vector {ReportedSwitched, BothAnswered, IncompleteTrace}));

	ToggleTrial duplicate;
	duplicate.AcknowledgeBoth();
	duplicate.ToggleInInterval();
	duplicate.NoCallbacksInInterval();
	duplicate.ToggleInInterval();
	Report conflict;
	duplicate.Finish(Answer::Stuck).ReportTo(conflict);
	assert((conflict.facts == std::vector {ReportedStuck, BothAnswered, ConflictingSummaries}));

	ToggleTrial unpaired;
	unpaired.ToggleInInterval();
	Report unmatched;
	unpaired.Finish(Answer::Other).ReportTo(unmatched);
	assert((unmatched.facts == std::vector {OtherAnswer, UnmatchedInquiry}));

	ToggleTrial legacy;
	legacy.AcknowledgeBoth();
	legacy.ToggleInInterval();
	Report observed;
	legacy.Finish(Answer::ImeX).ReportTo(observed);
	assert((observed.facts == std::vector {ReportedX, BothAnswered, ToggleWithinInterval}));

	ToggleTrial same;
	same.AcknowledgeBoth();
	same.ConfirmRecoveryBuild();
	same.ToggleInInterval();
	same.RecoveredDuringTest();
	same.ReusedOnPress();
	Report sequence;
	const auto result = same.Finish(Answer::Stuck);
	result.ReportTo(sequence);
	assert((sequence.facts == std::vector {ReportedStuck, BothAnswered, ToggleWithinInterval,
		RecoveredDuringTest, ReusedOnPress}));
	Report retry;
	same.LoseAssociation();
	result.ReportTo(retry);
	assert(retry.facts == sequence.facts);
	Report mixed;
	same.Finish(Answer::Stuck).ReportTo(mixed);
	assert((mixed.facts == std::vector {ReportedStuck, BothAnswered, AmbiguousOperation}));

	ToggleTrial reversed;
	reversed.AcknowledgeBoth();
	reversed.ToggleInInterval();
	reversed.ReusedOnPress();
	reversed.RecoveredDuringTest();
	Report out_of_order;
	reversed.Finish(Answer::Switched).ReportTo(out_of_order);
	assert((out_of_order.facts == std::vector {ReportedSwitched, BothAnswered, AmbiguousOperation}));

	ToggleTrial unknown;
	unknown.AcknowledgeBoth();
	unknown.UnknownVersion();
	unknown.ToggleInInterval();
	Report unrecognized;
	unknown.Finish(Answer::Stuck).ReportTo(unrecognized);
	assert((unrecognized.facts == std::vector {ReportedStuck, BothAnswered, ToggleWithinInterval, UnknownBuild}));

	ToggleTrial unsigned_trial;
	unsigned_trial.AcknowledgeBoth();
	unsigned_trial.ToggleInInterval();
	unsigned_trial.RecoveredDuringTest();
	Report uncertain;
	unsigned_trial.Finish(Answer::Stuck).ReportTo(uncertain);
	assert(uncertain.facts == unrecognized.facts);

	ToggleTrial tested;
	tested.AcknowledgeBoth();
	tested.OtherCallbacksInInterval();
	Report non_toggle;
	tested.Finish(Answer::Stuck).ReportTo(non_toggle);
	assert((non_toggle.facts == std::vector {ReportedStuck, BothAnswered, OtherCallbacksObserved}));
}
