#include "Recording.hpp"

#include <cassert>
#include <stdexcept>
#include <nlohmann/json.hpp>

using namespace mozkey;
using namespace mozkey::manual::detail;

namespace {
struct Session {
	struct Started {
		unsigned start_status {};
		unsigned handle {9};
		unsigned provider {};
		unsigned ExitStatus() const { return start_status ? start_status : provider; }
	};
	Started result {};
	bool writeFails {};
	bool stopFails {};
	bool logged {};
	unsigned stops {};
	Started Start() { return result; }
	void Persist(const Started &) {
		if (writeFails) {
			throw std::runtime_error("journal unavailable");
		}
		logged = true;
	}
	void Stop(unsigned handle) {
		assert(handle == 9);
		++stops;
		if (stopFails) {
			throw std::runtime_error("not stopped");
		}
	}
};

void Exercise(Session session, bool expectedMonitor, unsigned expectedStops, bool interrupted = false) {
	bool waited {};
	bool success {};
	try {
		WithTrace(session, [&] {
			assert(session.logged && !session.stops);
			waited = true;
			if (interrupted) {
				throw std::runtime_error("interrupted");
			}
		});
		success = true;
	} catch (const std::runtime_error &) {}
	assert(waited == expectedMonitor && session.stops == expectedStops);
	assert(success == (waited && !interrupted && !session.stopFails));
}
} // namespace

int main() {
	Exercise({}, true, 1);
	Exercise({}, true, 1, true);
	Exercise({.writeFails = true}, false, 1);
	Exercise({.stopFails = true}, true, 1);
	Exercise({.result = {.start_status = 183}}, false, 0);
	Exercise({.result = {.start_status = 5, .handle = 0}}, false, 0);
	Exercise({.result = {.handle = 0, .provider = 5}}, false, 0); // already rolled back
	Exercise({.result = {.provider = 5}}, false, 1);
	Exercise({.result = {.handle = 0}}, false, 0);

	const auto recording = Current("capture-20260731-210908-123456789abcdef0123456789abcdef0");
	const Request request {.action = Action::Watch, .require_etw = true};
	const auto manifest = Begin(recording, request, {});
	const auto reloaded = ReadManifest(recording, manifest.shareable);
	assert(reloaded.require_etw && reloaded.shareable.contains(R"("SnapshotsOnlyRequested":false)"));
	assert(!ReadManifest(recording, Begin(recording, {}, {}).shareable).require_etw);
	const auto marker = Mark(request, {}, {}, observation::Snapshot {11, 22, 0, false, false, false}, 7);
	TraceMetadata evidence;
	evidence.Include(ShareMarker(marker.name, marker.data));
	evidence.Include(ShareMarker(marker.name, marker.data));
	evidence.Include(Mark(request, {}, {}, {}, 9));
	const std::string privateData = "DO_NOT_SHARE";
	const auto payload = std::as_bytes(std::span {privateData});
	auto visit = [&](trace::Provider provider, std::uint16_t id, unsigned tid) {
		evidence.Visit({provider, id, 11, tid, {}, payload});
	};
	visit(trace::Provider::kMozkey, 0, 22);
	visit(trace::Provider::kMozkey, 0, 23);
	visit(trace::Provider::kWindowsTsf, 19, 22);
	visit(trace::Provider::kWindowsTsf, 999, 22);
	visit(trace::Provider::kWindowsTsfUi, 213, 22);
	visit(trace::Provider::kWindowsTsfUi, 19, 22);
	const auto start = "start_status=0 mozkey_enable=0 windows_tsf_enable=0 windows_tsf_ui_enable=0";
	const auto stop = "control_status=0 events_lost=1 log_buffers_lost=4 DO_NOT_SHARE";
	const auto data = evidence.Report(reloaded.shareable, start, stop, trace::Summary {3, 2, {}});
	assert(!data.contains(privateData) && !data.contains("ForegroundProcessId"));
	const auto report = nlohmann::json::parse(data).at("Etw");
	assert(report.at("Read") == true && report.at("LossKnown") == true);
	assert(report.at("EventsLost") == 3 && report.at("BuffersLost") == 4);
	assert(report.at("MarkedThreadPairs") == 1 && report.at("MozkeyProviderRecords") == 1);
	assert(report.at("WindowsTsfRecords") == 1 && report.at("WindowsTsfUiRecords") == 1);
	const auto incomplete = evidence.Report(reloaded.shareable, start, "control_status=4201", {});
	assert(incomplete.contains(R"("Read":false)") && !incomplete.contains("MozkeyProviderRecords"));
	const auto uncertain = evidence.Report(reloaded.shareable, start, "control_status=0 control_status=5",
		trace::Summary {});
	assert(uncertain.contains(R"("LossKnown":false)"));
	for (auto failed : {"start_status=183", "start_status=0 mozkey_enable=5", "start_status=0"}) {
		const auto blocked = evidence.Report(reloaded.shareable, failed, stop, trace::Summary {});
		assert(!blocked.contains("MozkeyProviderRecords"));
	}
	const auto notStopped = evidence.Report(reloaded.shareable, start, "control_status=5", trace::Summary {});
	assert(!notStopped.contains("MozkeyProviderRecords"));
}
