#include "Archive.hpp"

#include <chrono>
#include <cstdio>
#include <iterator>
#include <string_view>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace mozkey::archive;

namespace {

void Check(bool success, const char* reason)
{
	if (!success) {
		throw std::runtime_error(reason);
	}
}

void Reject(auto operation, const char* reason)
{
	try {
		operation();
	} catch (const std::runtime_error&) {
		return;
	}
	throw std::runtime_error(reason);
}

void LegacyInterop()
{
	const Entries expected {
		{"capture.json", R"({"schema":1})"},
		{"trial-1/timeline.csv", "name\r\n試行\r\n"},
	};
	Check(Read("legacy.zip") == expected, "Cannot read legacy capture");
	for (const auto* path : {"duplicate.zip", "oversize.zip", "traversal.zip", "too-many.zip", "corrupt.zip"}) {
		Reject([&] { (void)Read(path); }, "Accepted invalid archive");
	}
	Save("native.zip", expected);
}

void Test(const fs::path& folder)
{
	const Entries trial {
		{"capture.json", R"({"schema":1})"},
		{"trial-1/win32.csv", "合図\r\n"},
		{"trial-1/timeline.csv", ""},
	};
	const auto zip = folder / "diagnostics.zip";
	const auto pending = folder / "other.zip";
	Save(zip, trial);
	Check(Read(zip) == trial, "Lost nested entries or content");
	Reject([&] { Save(zip, Entries {{"report.json", "discard"}}); }, "Replaced a saved capture");
	Check(Read(zip) == trial, "Changed a previous archive");
	Reject([&] { Save(pending, Entries {{"report.json", std::string(2 * 1024 * 1024 + 1, 'x')}}); },
		"Accepted oversized JSON");
	Reject([&] { Save(pending, {}); }, "Published empty bundle");
	Reject([&] { Save(pending, Entries {trial.front(), trial.front()}); }, "Accepted duplicate names");
	for (const auto* name : {"../report.json", "notes.txt", "events.etl", "trial-2/events.etl",
			"trial-1/../capture.json", "C:/capture.json", "private/timeline.csv"}) {
		Reject([&] { Save(pending, Entries {{name, "unrelated"}}); }, "Accepted private data");
	}
	const Entries aliases {
		{"marks-20260202-124830003-Toggle-a5c34b92.json", "{}"},
		{"marks-20260202-124830003-toggle-a5c34b92.json", "{}"},
	};
	Reject([&] { Save(pending, aliases); }, "Published ambiguous filenames on Windows");
	Check(!fs::exists(pending), "Rejected content was published");
	Check(std::distance(fs::directory_iterator {folder}, fs::directory_iterator {}) == 1,
		"Failed save left temporary output");
	fs::copy_file(zip, pending);
	fs::resize_file(pending, fs::file_size(pending) - 1);
	Reject([&] { (void)Read(pending); }, "Accepted truncated ZIP");
}

} // namespace

int main(int argc, char** argv)
{
	const auto folder = fs::temp_directory_path() / u8"診断 の試験" /
		std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
	try {
		if (argc == 2 && std::string_view {argv[1]} == "--interop") {
			LegacyInterop();
			return 0;
		}
		Check(fs::create_directories(folder), "Cannot create test directory");
		Test(folder);
		fs::remove_all(folder);
		return 0;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
