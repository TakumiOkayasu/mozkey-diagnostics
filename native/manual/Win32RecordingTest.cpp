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

int main() {
	Fixture test;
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
	Inspect(test.root, Action::Stop);
	assert(!fs::exists(third / "etw-stop.txt"));
	assert(fs::exists(third / "diagnostics.zip"));
}
