#include "GuiWorker.hpp"
#include "EtwBroker.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace resident {
namespace {
namespace fs = std::filesystem;

constexpr std::size_t kLineLimit = 4096;

struct Handle {
	HANDLE value {};

	~Handle() { Close(); }
	Handle() = default;
	Handle(const Handle &) = delete;
	Handle &operator=(const Handle &) = delete;

	void Close() {
		if (value && value != INVALID_HANDLE_VALUE) {
			CloseHandle(value);
			value = nullptr;
		}
	}
};

void Check(bool success, const char *operation) {
	if (!success) {
		throw std::runtime_error(operation);
	}
}

std::wstring ExePath() {
	std::wstring path(32768, L'\0');
	const auto size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
	Check(size > 0 && size < path.size(), "GetModuleFileNameW");
	path.resize(size);
	return path;
}

fs::path CreateCaptureFolder(const fs::path &exe) {
	GUID guid {};
	Check(SUCCEEDED(CoCreateGuid(&guid)), "CoCreateGuid");
	wchar_t id[39] {};
	Check(StringFromGUID2(guid, id, static_cast<int>(std::size(id))) != 0, "StringFromGUID2");
	std::wstring suffix(id);
	std::erase_if(suffix, [](wchar_t ch) { return ch == L'{' || ch == L'}' || ch == L'-'; });
	std::ranges::transform(suffix, suffix.begin(), [](wchar_t ch) {
		return ch >= L'A' && ch <= L'F' ? static_cast<wchar_t>(ch - L'A' + L'a') : ch;
	});
	SYSTEMTIME time {};
	GetSystemTime(&time);
	const auto root = exe.parent_path() / L"captures";
	fs::create_directories(root);
	const auto folder = root / std::format(L"capture-{:04}{:02}{:02}-{:02}{:02}{:02}-{}",
		time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond, suffix);
	Check(fs::create_directory(folder), "capture directory");
	return folder;
}

std::wstring FromUtf8(std::string_view text) {
	if (text.empty()) {
		return {};
	}
	const int length = static_cast<int>(text.size());
	const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), length, nullptr, 0);
	Check(size > 0, "UTF-8 input");
	std::wstring wide(size, L'\0');
	Check(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), length, wide.data(), size) == size, "UTF-8 input");
	return wide;
}

std::string ToUtf8(std::wstring_view text) {
	const int length = static_cast<int>(text.size());
	const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, nullptr, 0, nullptr, nullptr);
	Check(size > 0, "UTF-8 output");
	std::string bytes(size, '\0');
	Check(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, bytes.data(), size, nullptr, nullptr) == size, "UTF-8 output");
	return bytes;
}

std::vector<std::wstring> Fields(std::wstring_view line) {
	std::vector<std::wstring> fields;
	for (;;) {
		const auto tab = line.find(L'\t');
		fields.emplace_back(line.substr(0, tab));
		if (tab == std::wstring_view::npos) {
			return fields;
		}
		line.remove_prefix(tab + 1);
	}
}

struct WorkerProcess {
	Handle process;
	Handle input;
	Handle output;
	std::string pending;

	~WorkerProcess() {
		input.Close();
		if (process.value && WaitForSingleObject(process.value, 5000) == WAIT_TIMEOUT) {
			TerminateProcess(process.value, ERROR_CANCELLED);
		}
	}

	void Start(const fs::path &pwsh, const std::wstring &exe) {
		SECURITY_ATTRIBUTES inheritable {sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
		Handle childInput, childOutput, childError;
		Check(CreatePipe(&childInput.value, &input.value, &inheritable, 0) != FALSE, "worker input");
		Check(CreatePipe(&output.value, &childOutput.value, &inheritable, 0) != FALSE, "worker output");
		Check(SetHandleInformation(input.value, HANDLE_FLAG_INHERIT, 0) &&
			SetHandleInformation(output.value, HANDLE_FLAG_INHERIT, 0), "worker pipe inheritance");
		childError.value = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
			&inheritable, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		Check(childError.value != INVALID_HANDLE_VALUE, "worker error stream");

		std::wstring command =
			L"pwsh.exe -NoLogo -NoProfile -NonInteractive -CommandWithArgs \""
			L"$ErrorActionPreference='Stop'; $binary=$args[0]; "
			L"if ($PSVersionTable.PSVersion -lt [version]'7.5' -or ![Environment]::Is64BitProcess) { exit 1 }; "
			L"$package=& $binary --package | ConvertFrom-Json; $immediateWorker=$true; [Console]::WriteLine('ready'); "
			L"& ([scriptblock]::Create($package.Collector))\" \"" + exe + L"\"";
		STARTUPINFOW startup {sizeof(STARTUPINFOW)};
		startup.dwFlags = STARTF_USESTDHANDLES;
		startup.hStdInput = childInput.value;
		startup.hStdOutput = childOutput.value;
		startup.hStdError = childError.value;
		PROCESS_INFORMATION child {};
		Check(CreateProcessW(pwsh.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
			nullptr, nullptr, &startup, &child) != FALSE, "PowerShell process");
		CloseHandle(child.hThread);
		process.value = child.hProcess;
	}

	void Send(std::wstring line) {
		line.push_back(L'\n');
		auto bytes = ToUtf8(line);
		SecureZeroMemory(line.data(), line.size() * sizeof(wchar_t));
		DWORD written {};
		const bool sent = WriteFile(input.value, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
			written == bytes.size();
		SecureZeroMemory(bytes.data(), bytes.size());
		Check(sent, "worker reply");
	}

	std::optional<std::wstring> Read(const fs::path &folder, const std::atomic_bool &cancelled,
		std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max()) {
		for (;;) {
			const auto newline = pending.find('\n');
			if (newline != std::string::npos) {
				auto line = FromUtf8(std::string_view(pending).substr(0, newline));
				pending.erase(0, newline + 1);
				if (line.ends_with(L'\r')) {
					line.pop_back();
				}
				return line;
			}
			Check(pending.size() < kLineLimit, "worker message size");
			if (cancelled && !cancel_sent) {
				std::ofstream request(folder / L"stop.request");
				Check(static_cast<bool>(request), "worker cancellation");
				cancel_sent = true;
			}
			DWORD bytes {};
			if (!PeekNamedPipe(output.value, nullptr, 0, nullptr, &bytes, nullptr)) {
				return std::nullopt;
			}
			if (!bytes) {
				if (WaitForSingleObject(process.value, 50) == WAIT_OBJECT_0 || std::chrono::steady_clock::now() >= deadline) {
					return std::nullopt;
				}
				continue;
			}
			std::array<char, 512> buffer {};
			DWORD read {};
			Check(ReadFile(output.value, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) != FALSE,
				"worker message");
			pending.append(buffer.data(), read);
		}
	}

	bool cancel_sent {};
};

void FinishTrace(EtwBroker &broker, WorkerProcess &worker, const fs::path &folder, const DiagnosisExchange &exchange) {
	BrokerStopResult result;
	for (;;) {
		result = broker.Stop();
		if (!result.transport_status && result.trace.Stopped()) {
			break;
		}
		const auto reply = exchange({{L"stopFailed"}, folder, true});
		if (reply != L"Retry") {
			worker.Send(L"Cancel");
			return;
		}
	}
	const auto trace = folder / L"events.etl";
	bool copied = false;
	for (;;) {
		const auto status = broker.CopyTrace(trace);
		if (!status) {
			copied = true;
			break;
		}
		const auto reply = exchange({{L"copyFailed"}, folder, true});
		if (reply != L"Retry") {
			break;
		}
	}
	const auto &stop = result.trace;
	const bool incomplete = !copied || stop.status || stop.events_lost || stop.log_buffers_lost;
	worker.Send(incomplete ? L"Stopped\t1" : L"Stopped\t0");
}
} // namespace

void RunImmediateGui(const fs::path &pwsh, const DiagnosisOptions &options,
	const std::atomic_bool &cancelled, const DiagnosisExchange &exchange) {
	fs::path folder;
	try {
		const auto exe = ExePath();
		try {
			folder = CreateCaptureFolder(exe);
		} catch (const std::exception &) {
			exchange({{L"unwritable"}});
			return;
		}
		WorkerProcess worker;
		try {
			worker.Start(pwsh, exe);
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
			if (worker.Read(folder, cancelled, deadline) != L"ready") {
				exchange({{L"powerShellFailed"}, folder});
				return;
			}
		} catch (const std::exception &) {
			exchange({{L"powerShellFailed"}, folder});
			return;
		}
		if (cancelled) {
			exchange({{L"unsaved"}, folder});
			return;
		}
		exchange({{L"elevating"}, folder});
		std::unique_ptr<EtwBroker> broker;
		const auto launch = EtwBroker::Launch(broker);
		if (launch || cancelled) {
			exchange({{L"elevationFailed", std::to_wstring(cancelled ? ERROR_CANCELLED : launch)}, folder});
			return;
		}
		const auto start = broker->Start();
		const auto status = start.transport_status ? start.transport_status : start.trace.ExitStatus();
		if (status) {
			exchange({{L"startFailed", std::to_wstring(status)}, folder});
			return;
		}
		worker.Send(folder.native());
		std::wstring operations;
		for (const auto &operation : options.operations) {
			if (!operations.empty()) {
				operations += L',';
			}
			operations += operation;
		}
		worker.Send(std::format(L"{}\t{}\t{}\t{}\t{}\t{}\t{}", options.keyboard, options.layout, options.target,
			options.encrypt ? 1 : 0, GetCurrentProcessId(), options.edit_window, operations));
		while (const auto line = worker.Read(folder, cancelled)) {
			auto fields = Fields(*line);
			const auto &kind = fields.front();
			if (kind == L"stop") {
				exchange({{L"saving"}, folder});
				FinishTrace(*broker, worker, folder, exchange);
			} else if (kind == L"msg" || kind == L"password" || kind == L"saveFailed") {
				const bool request = kind != L"msg" || (fields.size() == 7 && fields[5] == L"1");
				auto reply = exchange({std::move(fields), folder, request});
				if (request) {
					worker.Send(std::move(reply));
				}
			} else if (kind == L"saved" || kind == L"unsaved" || kind == L"failed") {
				exchange({std::move(fields), folder});
				return;
			} else {
				throw std::runtime_error("unknown worker message");
			}
		}
		exchange({{L"failed"}, folder});
	} catch (const std::exception &) {
		exchange({{L"failed"}, folder});
	}
}
} // namespace resident
