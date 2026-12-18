#include "Evidence.hpp"
#include "History.hpp"
#include <cassert>
#include <iostream>

using namespace resident;

// A different app can emit diagnostic events while the target only sees
// Raw Input. Evidence must never cross a marker, thread switch or lock.
void TestEvidence() {
	const auto results = CollectEvidence(
		{
			"t,10,20,resident,,state,hkl=0x04090409 focus=true ",
			"t,10,21,mozkey,0,tip.keyboard.down,key=25",
			"t,11,20,mozkey,0,tip.mode.open_change,open=1",
			"t,10,20,resident,,toggle.down,vk=0xC0",
			"t,10,20,resident,,marker,result=stuck",
			"t,10,20,windows-tsf-msctf,73,input_profile.activate,",
			"t,10,20,windows-tsf-msctf,20,tip.activate.stop,service=MozcCompatible",
			"t,10,20,mozkey,0,tip.keyboard.test_down,key=25",
			"t,10,20,resident,,toggle.down,vk=0x19",
			"t,10,20,mozkey,0,tip.keyboard.down_result,key=25 eaten=1",
			"t,10,20,mozkey,0,tip.mode.open_change,open=1",
			"t,10,20,resident,,marker,result=works",
			"t,10,20,mozkey,0,tip.keyboard.down,key=25",
			"t,0,0,resident,,lock,",
			"t,10,20,resident,,state,focus=true",
			"t,10,20,resident,,toggle.down,vk=0x19",
			"t,10,21,resident,,state,focus=true",
			"t,10,20,resident,,marker,result=stuck",
		}
	);
	assert(results.size() == 3);
	const auto &failed = results[0];
	assert(failed.markerLine == 6 && failed.raw == std::vector<unsigned> {5});
	assert(failed.keyboard.empty() && failed.openChange.empty());
	const auto &recovered = results[1];
	assert(recovered.raw == std::vector<unsigned> {10});
	assert(recovered.profile == std::vector<unsigned> {7});
	assert(recovered.service == std::vector<unsigned> {8});
	assert((recovered.keyboard == std::vector<unsigned> {9, 11}));
	assert(recovered.openChange == std::vector<unsigned> {12});
	assert(results[2].raw.empty() && results[2].keyboard.empty());
}

// A lock may return to the same thread. The new observation interval
// starts empty even if a diagnostic callback is pending on the old one.
void TestDiscontinuity() {
	for (const auto boundary : {"t,0,0,resident,,lock,", "t,1,2,resident,,state,focus=false"}) {
		const auto records = CollectEvidence(
			{
				"t,1,2,resident,,toggle.down,vk=0x19",
				boundary,
				"t,1,2,mozkey,0,tip.keyboard.down,key=25",
				"t,1,2,resident,,marker,result=works",
			}
		);
		assert(records.size() == 1 && records.front().raw.empty());
		assert(records.front().keyboard.empty());
	}
}

// Keep empty arrays, element order and numeric line references across markers.
void TestEvidenceJson() {
	assert(EvidenceJson({}) == "[]");
	const auto records = CollectEvidence(
		{
			"t,1,2,resident,,toggle.down,vk=0x19",
			"t,1,2,resident,,toggle.down,vk=0xC0",
			"t,1,2,resident,,marker,result=works",
			"t,1,2,resident,,marker,result=stuck",
		}
	);
	constexpr auto expected =
		R"([{"markerLine":4,"raw":[2,3],"profile":[],"service":[],"keyboard":[],"openChange":[]},)"
		R"({"markerLine":5,"raw":[],"profile":[],"service":[],"keyboard":[],"openChange":[]}])";
	assert(EvidenceJson(records) == expected);
}

// The remapped Kanji example from #26 and the TIP's width keys are candidates
// only with Alt. A matching scan alone must never admit another shortcut.
void TestToggleCandidates() {
	constexpr std::pair<unsigned, unsigned> candidates[] {
		{0x19, 0x1a}, {0xf3, 0x29}, {0xf4, 0x29}
	};
	for (const auto &[vk, scan] : candidates) {
		Toggle toggle {};
		assert(!toggle.Accept(vk, scan, 0, false, 1));
		assert(!toggle.Accept(vk, scan, 1, false, 1));
		assert(!toggle.Accept(0x41, scan, 0, true, 1));
		assert(toggle.Accept(vk, scan, 0, true, 1));
		assert(toggle.Accept(vk, scan, 1, false, 1));
	}
}

// Pressing Alt after a bare backquote must not turn its repeat into a toggle.
void TestAltAfterKeyDown() {
	Toggle toggle {};
	assert(!toggle.Accept(0xc0, 0x29, 0, false, 1));
	assert(!toggle.Accept(0xc0, 0x29, 0, true, 1));
	assert(!toggle.Accept(0xc0, 0x29, 1, true, 1));
	assert(toggle.Accept(0xc0, 0x29, 0, true, 1));
}

// A second keyboard must not overwrite the first keyboard's pending release.
void TestOverlappingKeyboards() {
	Toggle toggle {};
	assert(toggle.Accept(0xc0, 0x29, 0, true, 1));
	assert(toggle.Accept(0xc0, 0x29, 0, true, 2));
	assert(!toggle.Accept(0xc0, 0x29, 0, true, 1));
	assert(toggle.Accept(0xc0, 0x29, 1, false, 2));
	assert(toggle.Accept(0xc0, 0x29, 1, false, 1));
}

// Unplugging a held key loses its break. A reused handle starts clean.
void TestDeviceRemoval() {
	Toggle toggle {};
	assert(toggle.Accept(0x19, 0x29, 0, true, 1));
	assert(toggle.Accept(0xc0, 0x29, 0, true, 2));
	toggle.RemoveDevice(1);
	assert(!toggle.Accept(0x19, 0x29, 1, false, 1));
	assert(toggle.Accept(0xc0, 0x29, 1, false, 2));
	assert(toggle.Accept(0x19, 0x29, 0, true, 1));
}

int main() {
	TestToggleCandidates();
	TestDeviceRemoval();
	TestOverlappingKeyboards();
	TestAltAfterKeyDown();
	TestEvidenceJson();
	TestDiscontinuity();
	TestEvidence();
	// A failure followed by recovery must survive in order, even on the
	// inclusive boundary. A new marker extends the post-trigger interval.
	History history {};
	history.Add(0, "old");
	history.Add(1, "edge");
	history.Mark(60001, Marker::Stuck);
	assert(!history.Due(70000));
	history.Mark(69999, Marker::Works);
	assert(!history.Due(70001));
	assert(history.Due(79999));
	assert(history.rows.size() == 3 && history.rows.front().second == "edge");
	assert(history.rows[1].second == "stuck" && history.rows[2].second == "works");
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
	Comparison comparison {};
	assert(comparison.Observe(Marker::Stuck, 100, 2, 0x04090409) == "unknown");
	assert(comparison.Observe(Marker::Works, 100, 3, 0x04110411) == "unknown");
	assert(comparison.Observe(Marker::Works, 100, 2, 0x04110411) == "changed");
	assert(comparison.Observe(Marker::Stuck, 100, 2, 0x04110411) == "same");
	assert(comparison.Observe(Marker::Works, 100, 2, 0) == "unknown");
	assert(comparison.Observe(Marker::ImeX, 100, 2, 0x04090409) == "unknown");

	// The path may carry serial numbers. Only exact model tokens may escape.
	assert(Model(L"HID#VID_0853&PID_0303#secret") == "VID_0853&PID_0303");
	assert(Model(L"VID_000a&PID_ab12&MI_00") == "VID_000a&PID_ab12");
	assert(Model(L"VID_G123&PID_0303") == "unknown");
	assert(Model(L"VID_1234&PID_12345") == "unknown");
	assert(Model(L"VID_1234&PID_1Ａ23") == "unknown");
	assert(Model(L"VID_1234&PID_") == "unknown");

	// Unrelated keys, bare backquote, break-only packets and auto-repeat
	// must never count as a toggle. Release may follow Alt release.
	Toggle toggle {};
	assert(!toggle.Accept(0x19, 0x29, 2, true, 1));
	assert(!toggle.Accept(0xc0, 0x29, 4, true, 1));
	assert(!toggle.Accept(0xc0, 0x1a, 0, true, 1));
	assert(!toggle.Accept(0xf3, 0x1a, 0, true, 1));
	assert(!toggle.Accept(0xf4, 0x1a, 0, true, 1));
	assert(!toggle.Accept(0x19, 0x28, 0, true, 1));
	assert(!toggle.Accept(0x41, 0x29, 0, true, 1));
	assert(!toggle.Accept(0x41, 0x1e, 0, true, 1));
	assert(!toggle.Accept(0xc0, 0x29, 0, false, 1));
	assert(!toggle.Accept(0x19, 0x29, 1, true, 1));
	assert(toggle.Accept(0x19, 0x29, 0, true, 1));
	assert(!toggle.Accept(0x19, 0x29, 0, true, 1));
	assert(!toggle.Accept(0x19, 0x29, 3, false, 1));
	assert(!toggle.Accept(0x19, 0x1a, 1, false, 1));
	assert(!toggle.Accept(0x19, 0x29, 1, false, 2));
	assert(toggle.Accept(0x19, 0x29, 1, false, 1));
	assert(toggle.Accept(0xc0, 0x29, 0, true, 2));
	assert(toggle.Accept(0xc0, 0x29, 1, false, 2));
	std::cout << "PASS: context window, repeated markers, reset and restricted "
				 "toggles\n";
}
