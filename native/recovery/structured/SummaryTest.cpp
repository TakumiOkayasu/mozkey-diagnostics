#include "Summary.hpp"
#include "Payload.hpp"
#include "../../../interop/EtwTraceReader.hpp"

#include <array>
#include <cassert>
#include <vector>

using namespace mozkey::recovery;
using namespace mozkey::diagnosis;

namespace {
std::vector<Fact> Explain(const ToggleTrial& trial) {
	std::vector<Fact> facts;
	trial.Finish(Answer::Stuck).ReportTo([&](Fact fact) { facts.push_back(fact); });
	return facts;
}

constexpr std::array<std::uint8_t, 8> kValid {1, 0x34, 0x12, 0, 0, 1, 1, 1};

std::vector<Fact> Decode(std::span<const std::uint8_t> bytes) {
	ToggleTrial trial;
	trial.AcknowledgeBoth();
	Summary receiver {trial, 10, 20, 0x1234};
	receiver.Read(10, 20, bytes);
	return Explain(trial);
}
} // namespace

int main() {
	using enum Fact;
	mozkey::trace::Event old {mozkey::trace::Provider::kMozkey, 0};
	old.mozkey_payload = std::as_bytes(std::span {kValid});
	assert(old.recovery_summary.empty());
	const auto visible = [](std::span<const std::uint8_t> bytes) {
		const auto fields = mozkey::recovery::detail::Decode(bytes);
		return fields && fields->Valid();
	};
	assert(visible(kValid));
	auto unknownVersion = kValid;
	unknownVersion[0] = 2;
	assert(!visible(unknownVersion));
	auto zeroTicket = kValid;
	zeroTicket[1] = zeroTicket[2] = 0;
	assert(!visible(zeroTicket));
	auto wideTicket = kValid;
	wideTicket[3] = 0x56;
	wideTicket[4] = 0x80;
	const auto fields = mozkey::recovery::detail::Decode(wideTicket);
	assert(fields && fields->trial == 0x80561234u);
	assert(!visible({}));
	assert(!visible(std::span {kValid}.first(7)));
	assert(!visible(std::array<std::uint8_t, 9> {}));
	auto impossible = kValid;
	impossible[6] = 0;
	assert(!visible(impossible));
	impossible[7] = 0;
	assert(visible(impossible));
	for (auto index : {5, 6, 7}) {
		auto invalid = kValid;
		invalid[index] = 2;
		assert(!visible(invalid));
	}

	const auto unknown = std::vector {ReportedStuck, BothAnswered, MissingSummary};
	const auto ambiguous = std::vector {ReportedStuck, BothAnswered, AmbiguousOperation};

	ToggleTrial trial;
	trial.AcknowledgeBoth();
	Summary receiver {trial, 10, 20, 0x1234};
	assert(Explain(trial) == unknown);
	receiver.Read(11, 20, kValid);
	receiver.Read(10, 21, kValid);
	auto other = kValid;
	++other[1];
	receiver.Read(10, 20, other);
	assert(Explain(trial) == unknown);

	auto borrowed = kValid;
	receiver.Read(10, 20, borrowed);
	borrowed.fill(0);
	assert((Explain(trial) == std::vector {ReportedStuck, BothAnswered, PairedContext, ToggleWithinInterval,
		RecoveredDuringTest, ReusedOnPress}));
	receiver.Read(10, 20, kValid);
	assert((Explain(trial) == std::vector {ReportedStuck, BothAnswered, ConflictingSummaries}));
	trial.Interrupt();
	assert((Explain(trial) == std::vector {ReportedStuck, BothAnswered, IncompleteTrace}));

	for (auto index : {0, 5, 6, 7}) {
		auto payload = kValid;
		payload[index] = 2;
		assert(Decode(payload) == ambiguous);
	}
	assert(Decode(std::span {kValid}.first(7)) == ambiguous);
	assert(Decode(std::array<std::uint8_t, 9> {}) == ambiguous);
	auto no_recovery = kValid;
	no_recovery[6] = 0;
	assert(Decode(no_recovery) == ambiguous);
	no_recovery[7] = 0;
	assert((Decode(no_recovery) == std::vector {ReportedStuck, BothAnswered, PairedContext, ToggleWithinInterval}));
}
