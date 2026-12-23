#include "Interval.hpp"
#include <cassert>

using namespace mozkey;
using namespace mozkey::diagnosis;

namespace {
using trace::Timestamp;
using observation::Reply;

observation::Observation Sample() {
	return {31, 52, {Timestamp {10}, Timestamp {20}, Reply::Acknowledged},
		{Timestamp {50}, Timestamp {60}, Reply::Acknowledged}, observation::Return::NoLock,
		observation::KeyEvidence::AltToggle, {}, {}};
}

constexpr auto kSnapshot = u"tip.focus.snapshot hr=0 document=1 top_hr=0 context=1 managed=0";
constexpr auto kBuild = u"tip.diagnostic.build version=10400 recovery=1";
constexpr auto kToggle = u"tip.keyboard.observation tested=1 down=0 preserved=0 toggle=1";

void Send(Interval &interval, const char16_t *text, int time, unsigned thread = 52) {
	const auto length = std::char_traits<char16_t>::length(text) + 1;
	interval.Visit({trace::Provider::kMozkey, 0, 31, thread, Timestamp {time},
		std::as_bytes(std::span {text, length})});
}

void Inquiries(Interval &interval) {
	for (int time : {11, 51}) {
		Send(interval, kBuild, time);
		Send(interval, kSnapshot, time + 1);
	}
}

auto Facts(const Interval &interval, bool complete = true) {
	std::vector<Fact> facts;
	interval.Finish(Answer::Stuck, complete).ReportTo([&](Fact fact) { facts.push_back(fact); });
	return facts;
}
}

int main() {
	using enum Fact;
	Interval valid {Sample()};
	Inquiries(valid);
	Send(valid, kToggle, 55, 32);
	Send(valid, kToggle, 61);
	assert((Facts(valid) == std::vector {ReportedStuck, BothAnswered, PairedContext, MissingSummary}));
	Send(valid, kToggle, 55);
	assert((Facts(valid) == std::vector {ReportedStuck, BothAnswered, PairedContext, ToggleWithinInterval}));
	assert((Facts(valid, false) == std::vector {ReportedStuck, BothAnswered, IncompleteTrace}));
	Send(valid, kToggle, 56);
	assert((Facts(valid) == std::vector {ReportedStuck, BothAnswered, PairedContext, ConflictingSummaries}));

	Interval quiet {Sample()};
	Inquiries(quiet);
	Send(quiet, u"tip.keyboard.observation tested=0 down=0 preserved=0 toggle=0", 55);
	assert(Facts(quiet).back() == NoCallbackObserved);
	Interval bad {Sample()};
	Inquiries(bad);
	Send(bad, u"tip.keyboard.observation tested=0 down=0 preserved=0 toggle=1", 55);
	assert(Facts(bad).back() == IncompleteTrace);
	Interval crossed {Sample()};
	Inquiries(crossed);
	Send(crossed, kSnapshot, 30);
	Send(crossed, kToggle, 55);
	assert(Facts(crossed).back() == AmbiguousOperation);
	auto absent = Sample();
	absent.before.reply = Reply::NoReply;
	Interval unpaired {absent};
	Inquiries(unpaired);
	Send(unpaired, kToggle, 55);
	assert((Facts(unpaired) == std::vector {ReportedStuck, UnmatchedInquiry}));
}
