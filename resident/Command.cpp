#include "EtwBroker.hpp"
#include "GuiWorker.hpp"
#include "PowerShell.hpp"
#include "Resource.h"
#include "Tray.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <appmodel.h>
#include <shlobj.h>

#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>

int RunTraceControl(int argc, wchar_t **argv);
int RunDecoder(const wchar_t *path);

namespace {
int WritePackage() {
	const auto resource = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_COLLECTOR), RT_RCDATA);
	const auto size = SizeofResource(nullptr, resource);
	const auto data = LockResource(LoadResource(nullptr, resource));
	if (!data || !size) {
		return 1;
	}
	return std::fwrite(data, 1, size, stdout) == size ? 0 : 1;
}

resident::PackageLocation FindPackage(const wchar_t* family) {
	// Accept one registered main package. Reject ambiguous or development registrations.
	UINT32 count = 1;
	UINT32 length = PACKAGE_FULL_NAME_MAX_LENGTH + 1;
	wchar_t buffer[PACKAGE_FULL_NAME_MAX_LENGTH + 1] {};
	PWSTR name {};
	UINT32 properties {};
	const auto status = FindPackagesByPackageFamily(family, PACKAGE_FILTER_HEAD, &count, &name, &length, buffer, &properties);
	if (status != ERROR_SUCCESS || count != 1 || (properties & PACKAGE_PROPERTY_DEVELOPMENT_MODE)) {
		return {};
	}
	UINT32 size {};
	if (GetPackagePathByFullName(name, &size, nullptr) != ERROR_INSUFFICIENT_BUFFER) {
		return {};
	}
	std::wstring path(size, L'\0');
	if (GetPackagePathByFullName(name, &size, path.data()) != ERROR_SUCCESS) {
		return {};
	}
	return {name, path.c_str()};
}

} // namespace

std::filesystem::path resident::FindInstalledPowerShell() {
	PWSTR programs {};
	if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &programs))) {
		return {};
	}
	const std::filesystem::path programFiles(programs);
	CoTaskMemFree(programs);
	return FindPowerShell(programFiles, FindPackage);
}

namespace {
int RunCollector(int argc, wchar_t **argv) {
	const auto pwsh = resident::FindInstalledPowerShell();
	if (pwsh.empty()) {
		std::fputs("PowerShell 7.5+ (x64) not found. Check the PowerShell 7 or MSIX installation in Program Files.\n", stderr);
		return 1;
	}

	std::wstring exe(32768, L'\0');
	const auto length = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
	if (!length || length >= exe.size()) {
		return 1;
	}
	exe.resize(length);

	// Only the built-in resource is parsed as code. The collector binds the
	// original arguments as data, including names containing spaces.
	std::wstring command =
		L"pwsh.exe -NoLogo -NoProfile -CommandWithArgs \"$ErrorActionPreference='Stop'; "
		L"$binary=$args[0]; $options=$args[1..($args.Length-1)]; "
		L"$package=& $binary --package | ConvertFrom-Json; "
		L"& ([scriptblock]::Create($package.Collector)) @options\" \"";
	command += exe + L"\"";
	for (int index = 1; index < argc; ++index) {
		const std::wstring_view arg {argv[index]};
		if (arg.contains(L'"') || arg.ends_with(L'\\')) {
			std::fputs("Invalid diagnostic argument. See --help.\n", stderr);
			return 2;
		}
		command += L" \"";
		command += arg;
		command += L'"';
	}

	STARTUPINFOW startup {sizeof(STARTUPINFOW)};
	PROCESS_INFORMATION child {};
	if (!CreateProcessW(pwsh.c_str(), command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &child)) {
		std::fprintf(stderr, "Cannot launch PowerShell 7.5+ (x64). Windows error %lu.\n", GetLastError());
		return 1;
	}
	CloseHandle(child.hThread);
	DWORD code = 1;
	if (WaitForSingleObject(child.hProcess, INFINITE) == WAIT_OBJECT_0) {
		GetExitCodeProcess(child.hProcess, &code);
	}
	CloseHandle(child.hProcess);
	return static_cast<int>(code);
}
} // namespace

int wmain(int argc, wchar_t **argv) {
	if (argc == 1) {
		FreeConsole();
		return resident::RunDiagnosticDialog();
	}
	const std::wstring_view command {argv[1]};
	if (argc == 2 && command == L"--gui") {
		FreeConsole();
		return resident::RunDiagnosticDialog();
	}
	if (argc == 2 && command == L"--dialog-self-test") {
		return resident::RunDiagnosticDialog(true);
	}
	if (argc == 4 && command == L"--etw-worker") {
		return resident::RunEtwBroker(argv[2], argv[3]);
	}
	if (argc == 2 && command == L"--tray") {
		FreeConsole();
		return RunMonitor({});
	}
	if (argc == 2 && (command == L"--help" || command == L"-h")) {
		std::puts(
			"MozkeyDiagnostics.exe -AnalyzeZip PATH [-RecoveryZip PATH]    Analyze offline or compare with #545\n"
			"MozkeyDiagnostics.exe -Action Compare -FailureZip FILE -RecoveryZip FILE\n"
			"MozkeyDiagnostics.exe                 Launch the diagnostic settings\n"
			"MozkeyDiagnostics.exe --tray          Start the tray monitor explicitly\n"
			"MozkeyDiagnostics.exe -ProtectZip PATH   Encrypt a saved diagnostics.zip\n"
			"Add -Encrypt to a manual capture to prompt for a ZIP password on save.\n"
			"MozkeyDiagnostics.exe -Action Watch -SnapshotsOnly\n"
			"MozkeyDiagnostics.exe -Symptom A -Keyboard External -HardwareLayout US\n"
			"Actions: Diagnose, Watch, WatchImeX, Guided, Snapshot, Record, Mark, Status, Stop\n"
			"Recording: -Minutes 1..240 -SnapshotsOnly | -RequireEtw -KeepFiles\n"
			"Diagnose: -Symptom A|X -TargetProcess NAME -NoLock -TipSnapshot\n"
			"          -Keyboard External|Internal|Unknown -HardwareLayout US|JIS|Unknown\n"
			"Record: -FocusSafe (add -RequireEtw for -TipSnapshot)\n"
			"Mark/Snapshot: -Step LABEL -Result Works|Fails|MenuOpens|NoMenu|Observed\n"
			"               -ObservedAt ISO8601 -DelaySeconds 0..30 (Diagnose: 1..30)\n"
			"Manual diagnostics require PowerShell 7.5+ (x64)."
		);
		return 0;
	}
	if (argc == 2 && (command == L"--self-test" || command == L"--export-tip")) {
		return RunMonitor(command);
	}
	if (argc == 2 && command == L"--package") {
		return WritePackage();
	}
	if (argc == 3 && command == L"--decode") {
		return RunDecoder(argv[2]);
	}
	if (command == L"start" || command == L"stop" || command == L"query") {
		return RunTraceControl(argc, argv);
	}
	if (!command.starts_with(L'-') || command.starts_with(L"--")) {
		std::fputs("Unknown command. See --help.\n", stderr);
		return 2;
	}
	return RunCollector(argc, argv);
}
