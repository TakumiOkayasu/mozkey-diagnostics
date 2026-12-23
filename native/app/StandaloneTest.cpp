#include "../archive/Archive.hpp"
#include "../../resident/Resource.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cassert>
#include <random>
#include <stdexcept>
#include <nlohmann/json.hpp>

namespace {
namespace fs = std::filesystem;

struct Folder {
	fs::path root = fs::temp_directory_path() / ("mozkey-preview-" + std::to_string(std::random_device {}()));
	Folder() {
		if (!fs::create_directory(root)) {
			throw std::runtime_error("Test fixture already exists");
		}
	}
	~Folder() { std::error_code error; fs::remove_all(root, error); }
};

struct Owner {
	HANDLE value;
	~Owner() { CloseHandle(value); }
};

// Limit the child to one process. The test's own console remains available.
DWORD Run(const fs::path &exe, const wchar_t *args) {
	Owner job {CreateJobObjectW(nullptr, nullptr)};
	assert(job.value);
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {};
	limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
	limits.BasicLimitInformation.ActiveProcessLimit = 1;
	assert(SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits)));
	STARTUPINFOW startup {sizeof(startup)};
	PROCESS_INFORMATION created {};
	auto command = L"\"" + exe.native() + L"\" " + args;
	assert(CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED,
		nullptr, exe.parent_path().c_str(), &startup, &created));
	Owner process {created.hProcess};
	Owner thread {created.hThread};
	if (!AssignProcessToJobObject(job.value, process.value)) {
		TerminateProcess(process.value, 1);
		throw std::runtime_error("Could not restrict the process tree");
	}
	assert(ResumeThread(thread.value) != DWORD(-1));
	assert(WaitForSingleObject(process.value, 15000) == WAIT_OBJECT_0);
	DWORD code {};
	assert(GetExitCodeProcess(process.value, &code));
	JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting {};
	assert(QueryInformationJobObject(job.value, JobObjectBasicAccountingInformation, &accounting, sizeof(accounting), nullptr));
	assert(accounting.TotalProcesses == 1);
	return code;
}
} // namespace

int wmain() {
	wchar_t image_path[32768] {};
	const auto size = GetModuleFileNameW(nullptr, image_path, 32768);
	assert(size && size < 32768);
	Folder folder;
	const auto exe = folder.root / L"診断 検証.exe";
	assert(fs::copy_file(fs::path {image_path}.parent_path() / L"MozkeyDiagnosticsNative.exe", exe));
	const HMODULE image = LoadLibraryExW(exe.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
	assert(image);
	assert(!FindResourceW(image, MAKEINTRESOURCEW(IDR_COLLECTOR), MAKEINTRESOURCEW(10)));
	FreeLibrary(image);
	assert(Run(exe, L"--self-test") == 0);
	assert(Run(exe, L"--package") == 2);
	assert(Run(exe, L"-Action Snapshot -Step preview -DelaySeconds 0") == 0);
	const auto root = folder.root / "captures";
	unsigned archives {};
	for (const auto &file : fs::recursive_directory_iterator {root}) {
		if (file.is_directory()) {
			continue;
		}
		assert(file.path().filename() == "diagnostics.zip");
		const auto entries = mozkey::archive::Read(file.path());
		assert(entries.size() == 1 && entries.front().name.starts_with("snapshot-"));
		const auto mark = nlohmann::json::parse(entries.front().data);
		assert(mark.at("Step") == "preview");
		assert(!mark.contains("ProcessName") && !mark.contains("WindowTitle"));
		++archives;
	}
	assert(archives == 1);
}
