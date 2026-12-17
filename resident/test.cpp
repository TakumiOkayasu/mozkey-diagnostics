#include "History.hpp"
#include <cassert>
#include <iostream>

using namespace resident;

int main() {
	// A failure followed by recovery must survive in order, even on the
	// inclusive boundary. A new marker extends the post-trigger interval.
	History history;
	history.Add(0, "old");
	history.Add(1, "edge");
	history.Mark(60001, Marker::Stuck);
	assert(!history.Due(70000));
	history.Mark(69999, Marker::Works);
	assert(!history.Due(70001));
	assert(history.Due(79999));
	assert(history.rows.size() == 3 && history.rows.front().second == "edge");
	assert(history.rows[1].second == "stuck" &&
		   history.rows[2].second == "works");
	history.Reset();
	assert(!history.Due(999999) && history.rows.empty());
	history.Mark(100000, Marker::ImeX);
	assert(history.rows.front().second == "ime-x");
	assert(history.Due(110000));

	// The first overflow evicts only the oldest row and signals data loss.
	history.Reset();
	for (std::uint64_t tick = 0; tick < 8192; ++tick) {
		history.Add(tick, "state");
	}
	assert(!history.truncated);
	history.Mark(8192, Marker::Stuck, "marker,");
	assert(history.truncated && history.rows.size() == 8192);
	assert(history.rows.front().first == 1);
	assert(history.rows.back().second == "marker,stuck");
	history.Reset();
	assert(!history.truncated);

	// Repeated triggers must not defer a save past the one-minute cap.
	for (std::uint64_t tick = 0; tick < 60000; tick += 9000) {
		history.Mark(tick, Marker::Works);
	}
	assert(!history.Due(59999));
	assert(history.Due(60000));

	// An opposite result on another thread must never be presented as a
	// layout transition. Match across saves only within this run.
	Comparison comparison;
	assert(comparison.Observe(Marker::Stuck, 100, 2, 0x04090409) == "unknown");
	assert(comparison.Observe(Marker::Works, 100, 3, 0x04110411) == "unknown");
	assert(comparison.Observe(Marker::Works, 100, 2, 0x04110411) == "changed");
	assert(comparison.Observe(Marker::Stuck, 100, 2, 0x04110411) == "same");
	assert(comparison.Observe(Marker::Works, 100, 2, 0) == "unknown");
	assert(comparison.Observe(Marker::ImeX, 100, 2, 0x04090409) == "unknown");

	// The path may carry serial numbers. Only exact model tokens may escape.
	assert(Model(L"HID#VID_0853&PID_0303#secret") == "VID_0853&PID_0303");
	assert(Model(L"VID_000a&PID_ab12&MI_00") == "VID_000a&PID_ab12");
	assert(Model(L"VID_1234&PID_12345") == "unknown");
	assert(Model(L"VID_1234&PID_1Ａ23") == "unknown");
	assert(Model(L"VID_1234&PID_") == "unknown");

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
	std::cout << "PASS: context window, repeated markers, reset and restricted "
				 "toggles\n";
}
