#include "Field.hpp"
#include "../observation/ObservationCore.hpp"
#include "../../resident/Evidence.hpp"

#include <cassert>

using namespace mozkey;
using namespace resident;

int main() {
	const auto original = observation::detail::Focus {11, 12, 13, 14}.Select();
	const auto other = observation::detail::Focus {11, 15, 13, 14}.Select();
	const ToggleKey key {0xc0, 0x29, 6};
	const auto alt = [] { return true; };
	for (const bool changed : {true, false}) {
		tray::Field field;
		ToggleFilter toggle;
		Comparison comparison;
		std::vector<std::string> lines;
		const auto close = [&] { lines.emplace_back("t,0,0,resident,,state,focus=false"); };
		field.Select(original, 10, toggle, comparison, close);
		field.Select(original, 20, toggle, comparison, close);
		assert(field.Accept(20, 15));
		assert(toggle.Observe(key, 0, alt) == "toggle.down");
		lines.emplace_back("t,13,14,resident,,toggle.down,focus=true");
		lines.emplace_back("t,13,14,mozkey,0,tip.keyboard.down,key=25");
		comparison.Observe(Marker::Stuck, 13, 14, 1);
		// The new edit can belong to the same process, thread and window.
		const auto next = changed ? std::optional {other} : std::nullopt;
		field.Select(next, 30, toggle, comparison, close);
		assert(lines.size() == 3);
		assert(!field.Accept(30, 25));
		assert(toggle.Observe(key, 0, alt).empty());
		field.Select(original, 40, toggle, comparison, close);
		assert(toggle.Observe(key, 1, alt).empty());
		assert(comparison.Observe(Marker::Works, 13, 14, 1) == "unknown");
		assert(!field.Accept(40, 39) && !field.Accept(40, 40));
		assert(field.Accept(50, 41));
		lines.emplace_back("t,13,14,resident,,marker,focus=true result=works");
		LimitToMarkedTargets(lines);
		const auto facts = CollectEvidence(lines);
		assert(facts.size() == 1 && facts.front().raw.empty() && facts.front().keyboard.empty());
		assert(toggle.Observe(key, 0, alt) == "toggle.down");
		assert(toggle.Observe(key, 1, alt) == "toggle.up");
	}
	// PID/TID alone cannot authorize an earlier or later unmarked edit.
	History record;
	record.Add(1, "t,13,14,resident,,toggle.down,focus=true model=before");
	record.Add(2, "t,0,0,resident,,state,focus=false", History::Kind::Boundary);
	record.Add(3, "t,13,14,resident,,toggle.down,focus=true model=marked");
	record.Mark(4, Marker::Stuck, "t,13,14,resident,,marker,focus=true result=");
	record.Add(5, "t,13,14,resident,,toggle.up,focus=true");
	record.Add(6, "t,0,0,resident,,lock,focus=false", History::Kind::Boundary);
	record.Add(7, "t,13,14,resident,,toggle.down,focus=true model=after");
	record.Mark(8, Marker::Works, "t,0,0,resident,,marker,focus=false result=", History::Kind::Boundary);
	record.Add(9, "t,13,14,resident,,toggle.down,focus=true model=another");
	record.Add(10, "t,13,14,resident,,marker,focus=true result=works");
	auto history = tray::MarkedFields(record);
	assert(history.size() == 6 && history[1].contains("model=marked"));
	LimitToMarkedTargets(history);
	const auto markers = CollectEvidence(history);
	assert(markers.size() == 2 && markers[0].raw == LineNumbers {3} && markers[1].raw.empty());

	tray::Field locked;
	ToggleFilter toggle;
	Comparison comparison;
	int boundaries {};
	const auto close = [&] { ++boundaries; };
	locked.Select(original, 0xffff'fff0, toggle, comparison, close);
	assert(locked.Accept(0x1'0000'0001, 0xffff'fffe));
	locked.Select({}, 0x1'0000'0002, toggle, comparison, close);
	locked.Select({}, 0x1'0000'0003, toggle, comparison, close);
	assert(boundaries == 1 && !locked.Accept(0x1'0000'0004, 4));
}
