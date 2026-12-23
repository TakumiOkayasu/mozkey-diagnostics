#include "Analysis.hpp"
#include "Archive.hpp"

#include <array>
#include <chrono>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace mozkey;

namespace {

void Check(bool valid, const char* reason)
{
	if (!valid) {
		throw std::runtime_error(reason);
	}
}

void Write(const fs::path& path, std::string_view stamp, std::string_view result,
	std::string_view target = "11,22", unsigned raw = 2)
{
	const auto prefix = std::string {stamp} + "," + std::string {target};
	const auto rows = "utc,pid,tid,source,event_id,event,details\r\n" +
		prefix + ",resident,,toggle.down,hkl=0x04090409 focus=true device=DO_NOT_PRINT\r\n" +
		prefix + ",mozkey,1,tip.keyboard.down,key=25\r\n" +
		prefix + ",resident,,marker,hkl=0x04090409 focus=true provider=registered "
			"hklVsOpposite=unknown result=" + std::string {result} + "\r\n";
	const auto report = R"({"schema":1,"markers":1,"traceLossKnown":false,"evidence":[{"markerLine":4,"raw":[)" +
		std::to_string(raw) + R"(],"keyboard":[3],"openChange":[],"profile":[],"service":[]}]})";
	archive::Save(path, archive::Entries {{"report.json", report}, {"timeline.csv", rows}});
}

int Compare(const fs::path& before, const fs::path& after)
{
	const auto left = before.wstring();
	const auto right = after.wstring();
	const std::array<std::wstring_view, 6> args {
		L"-Action", L"Compare", L"-FailureZip", left, L"-RecoveryZip", right};
	return analysis::Run(args);
}

} // namespace

int main()
{
	const auto folder = fs::temp_directory_path() /
		("resident-analysis-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	Check(fs::create_directory(folder), "Temporary folder in use");
	const auto stuck = folder / "failure.zip";
	const auto works = folder / "recovery.zip";
	constexpr auto later = "2026-01-01T00:00:00.0000001Z";
	Write(stuck, "2026-01-01T09:00:00+09:00", "stuck");
	Write(works, later, "works");
	std::ostringstream summary;
	auto* output = std::cout.rdbuf(summary.rdbuf());
	const int result = Compare(stuck, works);
	std::cout.rdbuf(output);
	Check(result == 0, "Did not match the reported recovery");
	const auto text = summary.str();
	Check(text.contains("stuck") && text.contains("works") && text.contains("4 → 4") &&
		text.contains("欠落") && text.contains("keyboard  1 → 1") && !text.contains("DO_NOT_PRINT"),
		"Lost the evidence, warned incorrectly, or copied raw input");
	Check(Compare(works, stuck) != 0, "Accepted reversed observations");
	Write(folder / "wrong.zip", later, "works", "11,77");
	Check(Compare(stuck, folder / "wrong.zip") != 0, "Crossed thread boundary");
	Write(folder / "mixed.zip", later, "works", "11,22", 3);
	Check(Compare(stuck, folder / "mixed.zip") != 0, "Counted keyboard callback as Raw Input");
	Write(folder / "early.zip", "2026-01-01T00:00:00Z", "works");
	Check(Compare(stuck, folder / "early.zip") != 0, "Accepted simultaneous markers");
	fs::remove_all(folder);
}
