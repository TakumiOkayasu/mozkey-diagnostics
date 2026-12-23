#include "Files.hpp"

#include <algorithm>
#include <cassert>
#include <fstream>
#include <random>
#include <stdexcept>

using namespace mozkey::manual::detail;

namespace {
struct Fixture {
	const fs::path root = fs::temp_directory_path() / ("mozkey-manual-" + std::to_string(std::random_device {}()));
	Fixture() { assert(fs::create_directory(root)); }
	~Fixture() { fs::remove_all(root); }
};
} // namespace

int main(int argc, char **argv) {
	Fixture test;
	if (argc == 2 && std::string_view {argv[1]} == "--etw") {
		fs::path recorded;
		Record(test.root, {.action = Action::Record, .require_etw = true}, [&](const fs::path &folder) {
			recorded = folder;
			Inspect(test.root, Action::Stop);
			if (!StopRequested(folder)) {
				throw std::runtime_error("Missing stop request");
			}
		});
		assert(fs::exists(test.root / "private" / recorded.filename() / "events.etl"));
		assert(!fs::exists(recorded / "events.etl"));
		const auto entries = mozkey::archive::Read(recorded / "diagnostics.zip");
		assert(entries.size() == 2 && entries[0].name == "capture.json" && entries[1].name == "complete.txt");
		assert(entries[0].data.contains(R"("ProvidersEnabled":true)") && entries[0].data.contains(R"("Read":true)"));
		return 0;
	}
	const auto request = Request {.action = Action::Record};
	const auto entry = Mark(request, {}, {}, {}, 7);
	fs::path first;
	Record(test.root, request, [&](const fs::path &folder) {
		first = folder;
		assert(Active(test.root) == folder);
		Append(folder, entry);
		assert(!StopRequested(folder));
		Inspect(test.root, Action::Stop);
		assert(StopRequested(folder));
		assert(!fs::exists(folder / "complete.txt"));
	});
	const auto zip = first / "diagnostics.zip";
	const auto entries = mozkey::archive::Read(zip);
	assert(entries.size() == 3);
	assert(std::ranges::find(entries, entry.name, &mozkey::archive::Entry::name) != entries.end());
	assert(!fs::exists(first / entry.name));
	Inspect(test.root, Action::Stop);
	assert(mozkey::archive::Read(zip) == entries);

	fs::path second;
	try {
		Record(test.root, request, [&](const fs::path &folder) {
			second = folder;
			Append(folder, entry);
			throw std::runtime_error("interrupted");
		});
		assert(false);
	} catch (const std::exception &) {
		assert(!second.empty());
	}
	assert(!fs::exists(second / "complete.txt"));
	std::ofstream {second / "etw-start.txt"} << "start_status=183\r\n";
	Inspect(test.root, Action::Stop);
	assert(!fs::exists(second / "etw-stop.txt"));
	assert(fs::exists(second / "diagnostics.zip"));

	fs::path third;
	try {
		Record(test.root, request, [&](const fs::path &folder) {
			third = folder;
			std::ofstream {folder / "marks-bad.json"} << "not a marker";
		});
		assert(false);
	} catch (const std::exception &) {
		assert(!third.empty());
	}
	assert(fs::exists(third / "complete.txt"));
	assert(!fs::exists(third / "diagnostics.zip"));
	fs::remove(third / "marks-bad.json");
	std::ofstream {third / "etw-start.txt"} << "start_status=0\r\n";

	// An unrelated file cannot confirm a failed publication or authorize a new recording.
	const auto conflict = third / "diagnostics.zip";
	std::ofstream {conflict};
	try {
		Inspect(test.root, Action::Stop);
		assert(false);
	} catch (const std::runtime_error &) {
		assert(fs::file_size(conflict) == 0 && fs::exists(third / "capture.json"));
	}
	bool started {};
	try {
		Record(test.root, request, [&](const fs::path &) { started = true; });
		assert(false);
	} catch (const std::runtime_error &) {
		assert(!started);
	}
	std::string current;
	std::ifstream {test.root / "current.txt"} >> current;
	assert(current == third.filename().string());
	fs::remove(conflict);
	Inspect(test.root, Action::Stop);
	assert(!fs::exists(third / "etw-stop.txt"));
	assert(fs::exists(third / "diagnostics.zip"));

	// Simulate an interrupted save after a refused start. Unrelated files
	// cannot be decoded as our own or promoted to shareable output.
	fs::path failed;
	try {
		Record(test.root, request, [&](const fs::path &folder) {
			failed = folder;
			const auto manifest = Begin(Current(folder.filename().string()),
				{.action = Action::Record, .require_etw = true}, {});
			std::ofstream {folder / "capture.json"} << manifest.shareable;
			std::ofstream {folder / "etw-start.txt"} << "start_status=183 PRIVATE";
			const auto storage = test.root / "private" / folder.filename();
			assert(fs::create_directories(storage));
			std::ofstream {storage / "events.etl"} << "PRIVATE";
			throw std::runtime_error("not our session");
		});
		assert(false);
	} catch (const std::exception &) {
		assert(!failed.empty());
	}
	Inspect(test.root, Action::Stop);
	assert(!fs::exists(failed / "etw-stop.txt"));
	const auto retry = mozkey::archive::Read(failed / "diagnostics.zip");
	assert(retry.size() == 2 && retry[0].name == "capture.json" && retry[1].name == "complete.txt");
	assert(retry[0].data.contains(R"("StartStatus":183)") && retry[0].data.contains(R"("Read":false)"));
	assert(!retry[0].data.contains("PRIVATE") && !retry[0].data.contains("MozkeyProviderRecords"));
}
