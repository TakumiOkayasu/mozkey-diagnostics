#include "Summary.hpp"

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
	assert((Explain(trial) == std::vector {ReportedStuck, BothAnswered, ToggleWithinInterval,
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
	assert((Decode(no_recovery) == std::vector {ReportedStuck, BothAnswered, ToggleWithinInterval}));
}
