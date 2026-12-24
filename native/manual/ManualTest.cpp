#include "ManualCore.hpp"

#include <array>
#include <cassert>
#include <set>
#include <stdexcept>

using namespace mozkey::manual::detail;
using namespace std::literals;

struct Keys {
	std::set<int> active;
	int refused {};
	bool Register(int number) {
		return number != refused && active.insert(number).second;
	}
	bool Unregister(int number) {
		return active.erase(number) == 1;
	}
};

int main() {
	const auto snapshot = Parse(std::array {L"-Action"sv, L"Snapshot"sv, L"-Step"sv, L"before-1"sv,
		L"-Result"sv, L"Works"sv, L"-DelaySeconds"sv, L"0"sv});
	assert(snapshot && snapshot->step == "before-1" && snapshot->delay == 0s);
	assert(snapshot->result == OperatorResult::Works);
	assert(!Parse(std::array {L"-Action"sv, L"Snapshot"sv, L"-Step"sv, L"../bad"sv}));
	assert(!Parse(std::array {L"-Action"sv, L"Snapshot"sv, L"-Result"sv, L"fake"sv}));
	assert(Parse(std::array {L"-Action"sv, L"Snapshot"sv, L"-Encrypt"sv}));
	assert(!Parse(std::array {L"-Action"sv, L"Mark"sv, L"-Encrypt"sv}));
	const auto record = Parse(std::array {L"-Action"sv, L"Record"sv, L"-SnapshotsOnly"sv});
	assert(record && record->minutes == 20min);
	assert(!Parse(std::array {L"-Action"sv, L"Record"sv}));
	assert(Parse(std::array {L"-Action"sv, L"Status"sv}));
	assert(!Parse(std::array {L"-Action"sv, L"Status"sv, L"-SnapshotsOnly"sv}));
	assert(Parse(std::array {L"-Action"sv, L"Stop"sv}));
	assert(!Parse(std::array {L"-Action"sv, L"Stop"sv, L"-Encrypt"sv}));
	assert(!Parse(std::array {L"-Action"sv, L"Watch"sv}));
	assert(!Parse(std::array {L"-Action"sv, L"Watch"sv, L"-SnapshotsOnly"sv, L"-Minutes"sv, L"0"sv}));
	assert(!Parse(std::array {L"-Action"sv, L"Watch"sv, L"-SnapshotsOnly"sv, L"-Minutes"sv, L"2x"sv}));
	assert(!Parse(std::array {L"-Action"sv, L"Watch"sv, L"-SnapshotsOnly"sv, L"-Minutes"sv, L"241"sv}));
	assert(!Parse(std::array {L"-Action"sv, L"Watch"sv, L"-SnapshotsOnly"sv, L"-SnapshotsOnly"sv}));
	assert(!Parse(std::array {L"-Action"sv, L"Watch"sv, L"-SnapshotsOnly"sv, L"-Step"sv, L"x"sv}));
	const auto watch = Parse(std::array {L"-Action"sv, L"Watch"sv, L"-SnapshotsOnly"sv, L"-Minutes"sv, L"2"sv});
	assert(watch && watch->minutes == 2min && !watch->require_etw);
	for (auto action : {L"Watch"sv, L"WatchImeX"sv, L"Record"sv}) {
		const auto required = Parse(std::array {L"-Action"sv, action, L"-RequireEtw"sv, L"-Encrypt"sv});
		assert(required && required->encrypt && required->require_etw);
		assert(!Parse(std::array {L"-Action"sv, action, L"-RequireEtw"sv, L"-SnapshotsOnly"sv}));
		assert(!Parse(std::array {L"-Action"sv, action, L"-SnapshotsOnly"sv, L"-RequireEtw"sv}));
		assert(!Parse(std::array {L"-Action"sv, action, L"-RequireEtw"sv, L"-RequireEtw"sv}));
	}
	for (auto action : {L"Mark"sv, L"Snapshot"sv, L"Stop"sv, L"Status"sv}) {
		assert(!Parse(std::array {L"-Action"sv, action, L"-RequireEtw"sv}));
	}
	assert(!Parse(std::array {L"-Action"sv, L"Mark"sv, L"-Result"sv, L"SymptomConfirmed"sv}));
	Keys keys;
	keys.active.insert(11);
	{
		Hotkeys hold {keys};
		assert(!hold.Register(watch->action));
	}
	assert(keys.active == std::set {11});
	keys.active.clear();
	try {
		Hotkeys hold {keys};
		assert(hold.Register(watch->action));
		assert((keys.active == std::set {9, 11}));
		throw std::runtime_error("aborted");
	} catch (const std::runtime_error &) {
		assert(keys.active.empty());
	}
	{
		Hotkeys next {keys};
		assert(!next.Register(Action::Record));
		assert(next.Register(Action::WatchImeX));
		assert(!next.Register(Action::WatchImeX));
		assert((keys.active == std::set {8, 9, 11}));
		assert(next.Release());
		assert(keys.active.empty());
	}

	const Clock::time_point instant {std::chrono::seconds {0}};
	const auto absent = Mark(*snapshot, instant, instant, std::nullopt, 1);
	assert(absent.name == "snapshot-19700101-000000000-before-1-00000001.json");
	assert(absent.data.contains("\"OperatorResult\":\"Works\""));
	assert(absent.data.contains("\"SnapshotStatus\":\"Unavailable\""));
	assert(!absent.data.contains("ForegroundProcessId"));
	Request answer {.action = Action::FocusSafe, .result = OperatorResult::SymptomConfirmed};
	const auto only = Mark(answer, instant, instant, {}, 9, true);
	assert(only.data.contains("\"SnapshotStatus\":\"NotRequested\""));
	assert(only.data.contains("\"OperatorResult\":\"SymptomConfirmed\""));
	assert(Name(OperatorResult::SymptomNotObserved) == "SymptomNotObserved");
	const auto captured = Mark(*watch, instant, instant, mozkey::observation::Snapshot {7, 9, 0x411, true, false, false}, 42);
	assert(captured.data.contains("\"SnapshotStatus\":\"Captured\""));
	assert(captured.data.contains("\"ForegroundProcessId\":7"));
	assert(captured.data.contains("\"KeyboardLayout\":\"0x00000411\""));
	assert(captured.data.contains("\"SnapshotJst\":\"1970-01-01T09:00:00.000+09:00\""));
}
