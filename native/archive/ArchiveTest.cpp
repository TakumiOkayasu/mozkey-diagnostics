#include "Archive.hpp"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <string_view>
#include <stdexcept>

#include <zip.h>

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

const std::string password {"診断用の仮のパスワードです"};

std::string Bytes(const fs::path& path)
{
	std::ifstream input {path, std::ios::binary};
	Check(input.is_open(), "Expected ZIP not found");
	return {std::istreambuf_iterator<char> {input}, {}};
}

void CheckEncrypted(const fs::path& path, const Entries& expected)
{
	const auto utf8 = path.u8string();
	const std::unique_ptr<zip_t, decltype(&zip_discard)> archive {
		zip_open(reinterpret_cast<const char*>(utf8.c_str()), ZIP_RDONLY, nullptr), zip_discard};
	Check(archive && zip_get_num_entries(archive.get(), 0) == static_cast<zip_int64_t>(expected.size()),
		"Incomplete encrypted bundle");
	for (const auto& entry : expected) {
		zip_stat_t stat {};
		Check(zip_stat(archive.get(), entry.name.c_str(), 0, &stat) == 0 &&
			stat.encryption_method == ZIP_EM_AES_256, "Missing AES-256 protection");
		using Member = std::unique_ptr<zip_file_t, decltype(&zip_fclose)>;
		Member bad {zip_fopen_encrypted(archive.get(), entry.name.c_str(), 0, "wrong"), zip_fclose};
		char first {};
		Check(!bad || zip_fread(bad.get(), &first, 1) < 0, "Accepted wrong password");
		Member member {zip_fopen_encrypted(archive.get(), entry.name.c_str(), 0, password.c_str()), zip_fclose};
		std::string bytes(entry.data.size() + 1, '\0');
		Check(member && zip_fread(member.get(), bytes.data(), bytes.size()) ==
			static_cast<zip_int64_t>(entry.data.size()), "Decryption failed");
		bytes.pop_back();
		Check(bytes == entry.data, "Decrypted content changed");
	}
}

void Encryption(const fs::path& folder)
{
	const auto saved = folder / "diagnostics.zip";
	const auto wrapped = folder / "diagnostics.encrypted.zip";
	const Entries entries {{"capture.json", "{}"}, {"trial-1/timeline.csv", ""}};
	Reject([&] { SaveEncrypted(saved, entries, ""); }, "Empty password produced a ZIP");
	Reject([&] { SaveEncrypted(saved, entries, "短いパスです"); }, "Counted bytes as characters");
	Reject([&] { SaveEncrypted(saved, entries, password + '\0'); }, "Truncated password");
	std::stop_source cancel;
	cancel.request_stop();
	Reject([&] { SaveEncrypted(saved, entries, password, cancel.get_token()); }, "Ignored cancellation");
	Check(fs::is_empty(folder), "Failed encryption left plaintext or temporary output");

	SaveEncrypted(saved, entries, password);
	CheckEncrypted(saved, entries);
	Reject([&] { (void)Read(saved); }, "Accepted encrypted entries as plain");
	fs::remove(saved);

	Save(saved, entries);
	const auto original = Bytes(saved);
	Reject([&] { Protect(saved, ""); }, "Wrapped ZIP without a password");
	Protect(saved, password);
	CheckEncrypted(wrapped, {{"diagnostics.zip", original}});
	const auto encrypted = Bytes(wrapped);
	Reject([&] { Protect(saved, password); }, "Overwrote encrypted archive");
	Check(Bytes(wrapped) == encrypted && Bytes(saved) == original, "Changed source or wrapped ZIP");
	fs::remove(wrapped);
	fs::rename(saved, folder / "arbitrary.zip");
	Reject([&] { Protect(folder / "arbitrary.zip", password); }, "Wrapped a non-diagnostics file");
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
	SaveEncrypted("diagnostics.zip", expected, password);
	Protect("diagnostics.zip", password);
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
		fs::create_directory(folder / "secure");
		Encryption(folder / "secure");
		fs::remove_all(folder);
		return 0;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
