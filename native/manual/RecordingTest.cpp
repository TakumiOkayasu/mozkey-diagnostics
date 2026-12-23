#include "Recording.hpp"

#include <cassert>
#include <stdexcept>

using namespace mozkey::manual::detail;

template<class Check>
void Reject(Check check) {
	try {
		check();
	} catch (const std::exception &) {
		return;
	}
	assert(false);
}

int main() {
	const auto folder = "capture-20260731-210908-123456789abcdef0123456789abcdef0";
	const auto recording = Current(folder);
	assert(recording.Session() == "Mozkey472-123456789abcdef0123456789abcdef0");
	const auto done = Current(std::string {"done:"} + folder + "\r\n");
	assert(done.done && done.folder == folder);
	Reject([&] { (void)Current(std::string {"../"} + folder); });
	Reject([&] { (void)Current(std::string {folder} + "/other"); });
	Reject([&] { (void)ReadManifest(recording, R"({"Session":"other"})"); });

	assert(CompletionTime("2026-07-31T21:09:08.1234567+00:00") == "2026-07-31T21:09:08.1234567+00:00");
	Reject([] { (void)CompletionTime("PRIVATE"); });
	const auto session = recording.Session();
	const auto needs = [&](std::string_view start, std::string_view stop = "") {
		return TraceRecovery(start, stop, session, session, true);
	};
	assert(needs("start_status=183\r\n") == Recovery::NoStop);
	assert(needs("start_status=5") == Recovery::NoStop);
	assert(needs("start_status=0 start_status=183") == Recovery::Unconfirmed);
	assert(needs("start_status=0x0") == Recovery::Unconfirmed);
	assert(needs("start_status=0\r\nmozkey_enable=0") == Recovery::Stop);
	assert(needs("", "") == Recovery::Stop);
	assert(TraceRecovery("", "", "other", session, true) == Recovery::Unconfirmed);
	assert(TraceRecovery("", "", session, session, false) == Recovery::NoStop);
	assert(needs("start_status=0 stop_status=0") == Recovery::NoStop);
	assert(needs("start_status=0", "control_status=0 events_lost=0") == Recovery::NoStop);
	assert(needs("start_status=0", "control_status=4201") == Recovery::NoStop);
	assert(needs("start_status=0", "control_status=234") == Recovery::NoStop);
	assert(needs("start_status=0", "control_status=5") == Recovery::Stop);
	assert(needs("start_status=0", "control_status=0 control_status=5") == Recovery::Stop);

	Request request {.action = Action::Watch, .encrypt = true};
	const auto manifest = Begin(recording, request, {});
	assert(ReadManifest(recording, manifest.shareable).encrypt);
	// Until current.txt has a done: prefix, a pre-existing ZIP is not a receipt.
	assert(manifest.Pending(false));
	assert(ReadManifest(recording, manifest.shareable).Pending(true));
	const auto legacy = ReadManifest(recording, "{\"Session\":\"" + session + "\",\"Bundle\":true}");
	assert(legacy.Pending(false) && !legacy.Pending(true));
	assert(!Manifest {}.Pending(true));
	auto withPrivateData = manifest.shareable;
	withPrivateData.insert(1, R"("TargetProcess":"PRIVATE","WindowsSessionId":99,)");
	const auto published = ReadManifest(recording, withPrivateData);
	assert(published.encrypt && !published.shareable.contains("PRIVATE"));
	assert(!published.shareable.contains("WindowsSessionId"));
	withPrivateData.insert(1, R"("Encrypt":false,)");
	Reject([&] { (void)ReadManifest(recording, withPrivateData); });

	auto mark = Mark(request, {}, {}, mozkey::observation::Snapshot {7, 8, 0x411, true, false, false}, 10);
	mark.data.insert(1, R"("ForegroundApplication":"PRIVATE","PowerEvents":[1],"Unknown":"PRIVATE",)");
	const auto shared = ShareMarker(mark.name, mark.data);
	assert(shared.data.contains("\"ForegroundProcessId\":7"));
	assert(!shared.data.contains("PRIVATE") && !shared.data.contains("PowerEvents"));
	Reject([&] { (void)ShareMarker("../" + mark.name, mark.data); });
	Reject([&] { (void)ShareMarker(mark.name, R"({"Step":"other"})"); });
}
