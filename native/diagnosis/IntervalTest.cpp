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

	auto v3 = Sample();
	v3.recovery_ticket = 991;
	Interval probe {v3};
	Inquiries(probe);
	Send(probe, kToggle, 55);
	assert(Facts(probe).back() == MissingSummary);
	constexpr std::array<std::uint8_t, 8> payload {1, 223, 3, 0, 0, 1, 1, 1};
	const trace::Event record {trace::Provider::kMozkey, 0, 31, 52, Timestamp {57}, {}, false, payload};
	auto early = record;
	early.timestamp = Timestamp {49};
	probe.Visit(early);
	assert(Facts(probe).back() == MissingSummary);
	auto wrong = v3;
	++wrong.recovery_ticket;
	Interval other {wrong};
	other.Visit(record);
	assert(Facts(other).back() == MissingSummary);
	probe.Visit(record);
	assert((Facts(probe) == std::vector {ReportedStuck, BothAnswered, PairedContext, ToggleWithinInterval,
		RecoveredDuringTest, ReusedOnPress}));
	auto damaged = record;
	damaged.recovery_summary = {};
	damaged.malformed_recovery_summary = true;
	auto invalid = probe;
	invalid.Visit(damaged);
	assert((Facts(invalid) == std::vector {ReportedStuck, BothAnswered, AmbiguousOperation}));
	damaged.thread_id = 53;
	probe.Visit(damaged);
	assert(Facts(probe).back() == ReusedOnPress);
	probe.Visit(record);
	assert(Facts(probe).back() == ConflictingSummaries);
	v3.keys = observation::KeyEvidence::AltOnly;
	Interval modifier {v3};
	modifier.Visit(record);
	assert(Facts(modifier).back() == AmbiguousOperation);
	Interval mixed {Sample()};
	Inquiries(mixed);
	mixed.Visit(record);
	assert(Facts(mixed).back() == MissingSummary);
}
