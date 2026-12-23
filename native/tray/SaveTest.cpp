#include "Save.hpp"
#include "../archive/Archive.hpp"

#include <cassert>
#include <chrono>
#include <fstream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace mozkey;

int main()
{
	const auto folder = fs::temp_directory_path() /
		("mozkey-tray-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	assert(fs::create_directory(folder));
	const auto zip = folder / "diagnostics.zip";
	std::ofstream {folder / "events.etl"} << "private";
	std::ofstream {folder / "report.json"} << "stale";
	const std::string state = "2026-01-01T00:00:01.000Z,11,22,resident,,state,focus=true";
	const std::string raw = "2026-01-01T00:00:02.000Z,11,22,resident,,toggle.down,focus=true vk=0x19";
	const std::string key = "2026-01-01T00:00:02.000Z,11,22,mozkey,0,tip.keyboard.down,key=25";
	const std::string ui = "2026-01-01T00:00:03.000Z,11,22,windows-tsf-ui,1,update,";
	const std::string marker = "2026-01-01T00:00:04.000Z,11,22,resident,,marker,hkl=0x04090409 "
		"focus=true provider=registered hklVsOpposite=unknown result=stuck";
	const std::vector<std::string> rows {
		state, raw, marker, "2026-01-01T00:00:02.000Z,11,33,mozkey,0,tip.keyboard.up,private", key, ui
	};
	const resident::TrayReport report {
		.read = {.events_lost = 4, .buffers_lost = 2, .end_time = {}},
		.stop = {.status = 1, .events_lost = 1, .log_buffers_lost = 6},
		.rejected = 7, .truncated = true, .declared = {"External", "US"}
	};
	archive::Save(zip, tray::Prepare(rows, report));
	const auto saved = archive::Read(zip);
	assert(saved.size() == 2);
	assert(saved[0].name == "report.json");
	assert(saved[0].data ==
		R"({"schema":1,"markers":1,"tsfRows":1,"tipRows":1,"rejected":7,)"
		R"("eventsLost":4,"buffersLost":6,"traceLossKnown":false,"historyTruncated":true,)"
		R"("keyboard":"External","layout":"US","events":{"mozkey":1,"windowsTsf":0,"windowsTsfUi":1},)"
		R"("tipObserved":true,"evidence":[{"markerLine":6,"raw":[3],"profile":[],"service":[],)"
		R"("keyboard":[4],"openChange":[]}]})");
	assert(saved[1].name == "timeline.csv");
	assert(saved[1].data == "utc,pid,tid,source,event_id,event,details\r\n" +
		state + "\r\n" + raw + "\r\n" + key + "\r\n" + ui + "\r\n" + marker + "\r\n");

	// Losing focus prevents assigning the previous key to a subsequent marker.
	const auto second = folder / "next.zip";
	archive::Save(second, tray::Prepare({state, raw,
		"2026-01-01T00:00:03.000Z,11,33,resident,,toggle.up,focus=true private", marker}, {}));
	const auto next = archive::Read(second);
	assert(!next[1].data.contains("private") && !next[1].data.contains("11,33"));
	assert(next[0].data.contains(R"("markerLine":5,"raw":[])"));

	bool rejected {};
	try {
		archive::Save(zip, tray::Prepare({marker}, {}));
	} catch (const std::runtime_error&) {
		rejected = true;
	}
	assert(rejected && archive::Read(zip) == saved);
	assert(fs::file_size(folder / "report.json") == 5 && !fs::exists(folder / "timeline.csv"));
	// Simulate a completed ETW batch whose output cannot be published. A new
	// capture may start while the old batch is still being compressed.
	tray::PendingExport pending;
	const auto blocked = folder / "busy.zip";
	std::ofstream {blocked} << "busy";
	unsigned prepared {};
	pending.Start(blocked, [&] {
		++prepared;
		return tray::Prepare(rows, report);
	});
	auto expectFailure = [&] {
		try {
			(void)pending.Finish();
		} catch (const std::runtime_error&) {
			return;
		}
		throw std::runtime_error("Expected publication to fail");
	};
	expectFailure();
	expectFailure();
	bool refused {};
	try {
		pending.Start(second, [] { return archive::Entries {}; });
	} catch (const std::logic_error&) {
		refused = true;
	}
	assert(refused);
	assert(prepared == 1 && fs::file_size(blocked) == 4);
	fs::remove(blocked);
	if (!pending.Finish()) {
		throw std::runtime_error("Retry lost the stopped capture");
	}
	assert(prepared == 1 && archive::Read(blocked) == saved);
	assert(!pending.Finish() && !pending.Ready());
	// A preparation failure needs the retained source, not an empty ZIP.
	const auto later = folder / "later.zip";
	pending.Start(later, [&, history = rows] {
		if (++prepared == 2) {
			throw std::runtime_error("Synthetic ETL read failure");
		}
		return tray::Prepare(history, report);
	});
	expectFailure();
	assert(!fs::exists(later));
	assert(pending.Finish() && prepared == 3 && archive::Read(later) == saved);
	fs::remove_all(folder);
}
