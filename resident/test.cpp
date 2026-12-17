#include "History.hpp"
#include <cassert>
#include <iostream>

using namespace resident;

int main()
{
	// A failure followed by recovery must survive in order, even on the
	// inclusive boundary. A new marker extends the post-trigger interval.
	History history;
	history.Add(0, "old");
	history.Add(1, "edge");
	history.Mark(60001, 9);
	assert(!history.Due(70000));
	history.Mark(69999, 10);
	assert(!history.Due(70001));
	assert(history.Due(79999));
	assert(history.rows.size() == 3 && history.rows.front().second == "edge");
	assert(history.rows[1].second == "stuck" && history.rows[2].second == "works");
	history.Reset();
	assert(!history.Due(999999) && history.rows.empty());
	history.Mark(100000, 8);
	assert(history.rows.front().second == "ime-x");
	assert(history.Due(110000));

	// An opposite result on another thread must never be presented as a
	// layout transition. Match across saves only within this run.
	Comparison comparison;
	assert(comparison.Observe(9, 100, 2, 0x04090409) == "unknown");
	assert(comparison.Observe(10, 100, 3, 0x04110411) == "unknown");
	assert(comparison.Observe(10, 100, 2, 0x04110411) == "changed");
	assert(comparison.Observe(9, 100, 2, 0x04110411) == "same");
	assert(comparison.Observe(10, 100, 2, 0) == "unknown");
	assert(comparison.Observe(8, 100, 2, 0x04090409) == "unknown");

	// Unrelated keys, bare backquote, break-only packets and auto-repeat
	// must never count as a toggle. Release may follow Alt release.
	Toggle toggle;
	assert(!toggle.Accept(0x41, 0x1e, 0, true, 1));
	assert(!toggle.Accept(0xc0, 0x29, 0, false, 1));
	assert(!toggle.Accept(0x19, 0x29, 1, true, 1));
	assert(toggle.Accept(0x19, 0x29, 0, true, 1));
	assert(!toggle.Accept(0x19, 0x29, 0, true, 1));
	assert(!toggle.Accept(0x19, 0x29, 1, false, 2));
	assert(toggle.Accept(0x19, 0x29, 1, false, 1));
	assert(toggle.Accept(0xc0, 0x29, 0, true, 2));
	assert(toggle.Accept(0xc0, 0x29, 1, false, 2));
	std::cout << "PASS: context window, repeated markers, reset and restricted toggles\n";
}
