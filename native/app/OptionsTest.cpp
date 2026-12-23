#include "Options.hpp"
#include <cassert>
#include <initializer_list>

int main() {
	auto parse = [](std::initializer_list<std::wstring_view> list) { return mozkey::app::Parse(list); };
	const auto gui = parse({});
	assert(gui && gui->interactive && gui->observation.tip == mozkey::observation::TipRequest::Optional);
	const auto cli = parse({L"-Action", L"Diagnose", L"-Symptom", L"A", L"-NoLock", L"-RequireEtw",
		L"-TargetProcess", L"notepad", L"-Encrypt", L"-TipSnapshot"});
	assert(cli && !cli->interactive && !cli->observation.locked && cli->encrypt);
	assert(cli->observation.tip == mozkey::observation::TipRequest::Required);
	assert(cli->selection.process_name == L"notepad");
	assert(!parse({L"-Action", L"Diagnose", L"-Symptom", L"A", L"-SnapshotsOnly"}));
	assert(!parse({L"-Action", L"Diagnose", L"-Symptom", L"A", L"-Encrypt", L"password"}));
	assert(!parse({L"-Action", L"Diagnose", L"-Symptom", L"A", L"-NoLock", L"-NoLock"}));
	assert(!parse({L"-Action", L"Diagnose", L"-Symptom", L"A", L"-TargetProcess"}));
	assert(!parse({L"-ProtectZip", L"a.zip", L"-NoLock"}));
	assert(!parse({L"-Action", L"Record"}));
	const auto ime = parse({L"-Action", L"Diagnose", L"-Symptom", L"X"});
	assert(ime && ime->button == mozkey::buttons::Operation::ObserveX);

	const auto declared = parse({L"-Action", L"Diagnose", L"-Symptom", L"A",
		L"-Keyboard", L"External", L"-HardwareLayout", L"US"});
	using Hardware = mozkey::diagnosis::Hardware;
	assert(declared && declared->hardware.keyboard == Hardware::Keyboard::External &&
		declared->hardware.layout == Hardware::Layout::US);
	assert(gui->hardware.keyboard == Hardware::Keyboard::Unknown && cli->hardware.layout == Hardware::Layout::Unknown);
	assert(parse({L"-Action", L"Diagnose", L"-Symptom", L"X", L"-HardwareLayout", L"JIS", L"-Keyboard", L"Internal"}));
	assert(!parse({L"-Action", L"Diagnose", L"-Symptom", L"A", L"-Keyboard", L"private"}));
	assert(!parse({L"-Action", L"Diagnose", L"-Symptom", L"A", L"-HardwareLayout", L"External"}));
	assert(!parse({L"-Action", L"Diagnose", L"-Symptom", L"A", L"-Keyboard", L"External", L"-Keyboard", L"Internal"}));

	const auto probe = parse({L"-Action", L"Diagnose", L"-Symptom", L"A", L"-RecoveryProbe"});
	assert(probe && probe->observation.tip == mozkey::observation::TipRequest::Recovery);
	assert(!parse({L"-Action", L"Diagnose", L"-Symptom", L"X", L"-RecoveryProbe"}));
	assert(!parse({L"-Action", L"Diagnose", L"-Symptom", L"A", L"-TipSnapshot", L"-RecoveryProbe"}));
}
