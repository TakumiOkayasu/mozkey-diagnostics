#include "Evidence.hpp"
#include "History.hpp"
#include "PowerShell.hpp"
#include "Toggle.hpp"
#include <cassert>
#include <iostream>

using namespace resident;

// A different app can emit diagnostic events while the target only sees
// Raw Input. Evidence must never cross a marker, thread switch or lock.
void TestEvidence() {
	// A marker after focus was lost must not expose the preceding app.
	std::vector<std::string> unfocused {
		"t,11,20,resident,,state,focus=true ",
		"t,11,20,mozkey,0,tip.keyboard.down,key=25",
		"t,11,20,resident,,toggle.down,private",
		"t,11,20,resident,,marker,hkl=0x04090409 focus=false provider=registered result=ime-x",
	};
	const auto counts = LimitToMarkedTargets(unfocused);
	assert(counts.tip == 0 && unfocused.size() == 2);
	assert(unfocused[0] == "t,0,0,resident,,state,focus=false");
	assert(unfocused[1] == "t,0,0,resident,,marker,focus=false result=ime-x");
	assert(CollectEvidence(unfocused).at(0).markerLine == 3);

	std::vector<std::string> shared {
		"t,11,20,resident,,state,hkl=0x04110411 focus=true ",
		"t,11,20,resident,,toggle.down,private",
		"t,10,20,resident,,state,focus=true",
		"t,10,21,mozkey,0,tip.keyboard.down,key=25",
		"t,10,20,mozkey,0,tip.keyboard.down,key=25",
		"t,10,20,resident,,marker,focus=true result=stuck",
		"t,10,20,resident,,toggle.down,focus=false private",
		"t,10,20,mozkey,0,tip.keyboard.down,key=25",
	};
	LimitToMarkedTargets(shared);
	assert(shared.size() == 4);
	assert(shared[0] == "t,0,0,resident,,state,focus=false");
	assert(CollectEvidence(shared)[0].keyboard == LineNumbers {4});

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

constexpr unsigned kDown = 0;
constexpr unsigned kUp = 1;
constexpr auto kAltDown = [] { return true; };
constexpr auto kAltUp = [] { return false; };
constexpr ToggleKey kBackquote {0xc0, 0x29, 1};
constexpr ToggleKey kKanji {0x19, 0x29, 1};
constexpr ToggleKey kRemappedKanji {0x19, 0x1a, 1};

// Exercise every allowed pair independently of the production allowlist.
void TestToggleCandidates() {
	static constexpr ToggleKey candidates[] {
		kBackquote, kKanji, kRemappedKanji, {0xf3, 0x29, 1}, {0xf4, 0x29, 1}
	};
	for (const auto key : candidates) {
		ToggleFilter filter {};
		assert(filter.Observe(key, kDown, kAltUp).empty());
		assert(filter.Observe(key, kDown, kAltDown).empty());
		assert(filter.Observe(key, kUp, kAltDown).empty());
		assert(filter.Observe(key, kDown, kAltDown) == "toggle.down");
		assert(filter.Observe(key, kDown, kAltDown).empty());
		assert(filter.Observe(key, kUp, kAltUp) == "toggle.up");
		assert(filter.Observe(key, kUp, kAltUp).empty());
	}
}

// Unrelated keys and extended packets must not even query the Alt state.
void TestRejectedInput() {
	static constexpr ToggleKey rejected[] {
		{0x41, 0x1e, 1}, {0x41, 0x29, 1}, {0x41, 0x1a, 1}, {0x19, 0x28, 1},
		{0xc0, 0x1a, 1}, {0xf3, 0x1a, 1}, {0xf4, 0x1a, 1}
	};
	ToggleFilter filter {};
	unsigned queries {};
	const auto altDown = [&] {
		++queries;
		return true;
	};
	for (const auto key : rejected) {
		assert(filter.Observe(key, kDown, altDown).empty());
	}
	for (const auto flags : {2u, 4u}) {
		assert(filter.Observe(kKanji, flags, altDown).empty());
	}
	assert(queries == 0);
	assert(filter.Observe(kKanji, kDown, altDown) == "toggle.down");
	assert(filter.Observe(kKanji, kDown, altDown).empty());
	assert(filter.Observe(kKanji, 3, altDown).empty());
	assert(filter.Observe(kKanji, kUp, altDown) == "toggle.up");
	assert(queries == 1);
}

// A break must match the device, VK and scan of the original press.
void TestMatchingRelease() {
	ToggleFilter filter {};
	static constexpr ToggleKey otherKeyboard {0x19, 0x29, 2};
	assert(filter.Observe(kKanji, kDown, kAltDown) == "toggle.down");
	assert(filter.Observe(kRemappedKanji, kUp, kAltUp).empty());
	assert(filter.Observe(kBackquote, kUp, kAltUp).empty());
	assert(filter.Observe(otherKeyboard, kUp, kAltUp).empty());
	assert(filter.Observe(otherKeyboard, kDown, kAltDown) == "toggle.down");
	assert(filter.Observe(kKanji, kDown, kAltDown).empty());
	assert(filter.Observe(otherKeyboard, kUp, kAltUp) == "toggle.up");
	assert(filter.Observe(kKanji, kUp, kAltUp) == "toggle.up");
}

// Unplugging a held key loses its break. A reused handle starts clean.
void TestDeviceRemoval() {
	ToggleFilter filter {};
	static constexpr ToggleKey otherKeyboard {0xc0, 0x29, 2};
	assert(filter.Observe(kKanji, kDown, kAltDown) == "toggle.down");
	assert(filter.Observe(otherKeyboard, kDown, kAltDown) == "toggle.down");
	filter.RemoveDevice(kKanji.device);
	assert(filter.Observe(kKanji, kUp, kAltUp).empty());
	assert(filter.Observe(otherKeyboard, kUp, kAltUp) == "toggle.up");
	assert(filter.Observe(kKanji, kDown, kAltDown) == "toggle.down");
}

// A WinGet MSIX install has no PowerShell/7 directory. Never accept the
// user-writable execution alias or an unrelated package for an elevated run.
void TestPowerShellLocation() {
	const std::filesystem::path programs = L"Program Files";
	const auto apps = programs / L"WindowsApps";
	constexpr auto name = L"Microsoft.PowerShell_7.7.1.0_x64__8wekyb3d8bbwe";
	const auto installed = apps / name;
	const auto resolve = [&](const PackageLocation& package) {
		return FindPowerShell(programs, [&](std::wstring_view family) {
			assert(family == L"Microsoft.PowerShell_8wekyb3d8bbwe");
			return package;
		});
	};
	assert(resolve({name, installed}) == installed / L"pwsh.exe");
	assert(resolve({}).empty());
	assert(resolve({name, L"."}).empty());
	const auto alias = std::filesystem::path(L"LocalAppData") / L"Microsoft" / L"WindowsApps" / name;
	assert(resolve({name, alias}).empty());
	assert(resolve({name, apps / L"Other"}).empty());
	for (const auto other : {
			 L"Microsoft.PowerShell_7.7.1.0_x86__8wekyb3d8bbwe",
			 L"Microsoft.PowerShellPreview_7.7.1.0_x64__8wekyb3d8bbwe",
			 L"Microsoft.PowerShell_7.7.1.0_x64__other",
		 }) {
		assert(resolve({other, apps / other}).empty());
	}
}

int main() {
	TestPowerShellLocation();
	TestToggleCandidates();
	TestDeviceRemoval();
	TestMatchingRelease();
	TestRejectedInput();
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

	std::cout << "PASS: context window, repeated markers, reset and restricted "
				 "toggles\n";
}
