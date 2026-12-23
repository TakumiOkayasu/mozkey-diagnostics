#include "Workflow.hpp"
#include "../manual/Recording.hpp"

#include <cassert>

using namespace mozkey::guided;
using namespace mozkey::guided::detail;
using namespace std::literals;

int main() {
	const auto guided = Parse(std::array {L"-Action"sv, L"Guided"sv, L"-SnapshotsOnly"sv});
	assert(guided && !guided->focusSafe && guided->recording.minutes == 20min && guided->recording.delay == 5s);
	const auto immediate = Parse(std::array {L"-Action"sv, L"Guided"sv, L"-DelaySeconds"sv, L"0"sv,
		L"-SnapshotsOnly"sv, L"-Minutes"sv, L"7"sv, L"-Encrypt"sv});
	assert(immediate && immediate->recording.delay == 0s && immediate->recording.minutes == 7min && immediate->recording.encrypt);
	assert(!Parse(std::array {L"-Action"sv, L"Guided"sv, L"-FocusSafe"sv, L"-SnapshotsOnly"sv}));
	assert(!Parse(std::array {L"-Action"sv, L"Guided"sv, L"-SnapshotsOnly"sv, L"-DelaySeconds"sv, L"31"sv}));
	assert(!Parse(std::array {L"-Action"sv, L"Guided"sv, L"-SnapshotsOnly"sv, L"-DelaySeconds"sv, L"3"sv,
		L"-DelaySeconds"sv, L"4"sv}));
	assert(!Parse(std::array {L"-Action"sv, L"Record"sv, L"-SnapshotsOnly"sv}));
	assert(!Parse(std::array {L"-Action"sv, L"Record"sv, L"-Minutes"sv, L"-FocusSafe"sv, L"7"sv, L"-SnapshotsOnly"sv}));
	assert(!Parse(std::array {L"-Action"sv, L"Guided"sv, L"-Minutes"sv, L"-DelaySeconds"sv, L"3"sv, L"7"sv, L"-SnapshotsOnly"sv}));
	const auto noMode = Parse(std::array {L"-Action"sv, L"Guided"sv});
	assert(!noMode && noMode.error() == Exit::Unsupported);
	const auto tip = Parse(std::array {L"-Action"sv, L"Record"sv, L"-FocusSafe"sv, L"-RequireEtw"sv, L"-TipSnapshot"sv});
	assert(!tip && tip.error() == Exit::Unsupported);
	const auto etw = Parse(std::array {L"-Action"sv, L"Record"sv, L"-FocusSafe"sv, L"-RequireEtw"sv});
	assert(etw && etw->focusSafe && etw->recording.require_etw);
	const auto focus = Parse(std::array {L"-Action"sv, L"Record"sv, L"-FocusSafe"sv, L"-SnapshotsOnly"sv});
	assert(focus && focus->focusSafe && focus->recording.minutes == 20min);
	assert(!Parse(std::array {L"-Action"sv, L"Record"sv, L"-FocusSafe"sv, L"-FocusSafe"sv, L"-SnapshotsOnly"sv}));
	assert(!Parse(std::array {L"-Action"sv, L"Guided"sv, L"-RequireEtw"sv}));

	const auto shared = [](const Answer &answer) {
		const auto evidence = Evidence(answer, {}, {}, mozkey::observation::Snapshot {7, 9, 0x411, true, false, false}, 42);
		return mozkey::manual::detail::ShareMarker(evidence.name, evidence.data);
	};
	const auto alt = shared({Scene::Stuck, Question::Alt, OperatorResult::Fails});
	assert(alt.name.contains("-stuck-alt-") && alt.data.contains("\"SnapshotStatus\":\"NotRequested\""));
	assert(!alt.data.contains("ForegroundProcessId"));
	const auto after = shared({Scene::Notepad, Question::After});
	assert(after.name.contains("-notepad-after-") && after.data.contains("\"ForegroundProcessId\":7"));
	const auto confirmed = shared({Scene::Unlock, Question::Symptom});
	assert(confirmed.name.contains("-unlock-symptom-") && confirmed.data.contains("SymptomConfirmed"));
	const auto recovered = shared({Scene::Unlock, Question::NoSymptom});
	assert(recovered.name.contains("-unlock-no-symptom-") && recovered.data.contains("SymptomNotObserved"));
}
