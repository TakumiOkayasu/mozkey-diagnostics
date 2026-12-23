#include "Files.hpp"
#include "../protection/Protection.hpp"
#include "../../interop/EtwTraceSession.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <format>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>

namespace mozkey::manual::detail {
namespace {

void Require(bool success) {
	if (!success) {
		throw std::runtime_error("Recording operation failed");
	}
}

struct Close {
	void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, Close>;

bool Exists(const fs::path &path, bool directory = false) {
	const auto attributes = GetFileAttributesW(path.c_str());
	if (attributes == INVALID_FILE_ATTRIBUTES) {
		const auto error = GetLastError();
		Require(error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND);
		return false;
	}
	Require(!(attributes & FILE_ATTRIBUTE_REPARSE_POINT));
	Require(((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == directory);
	return true;
}

Handle Open(const fs::path &path, DWORD access, DWORD sharing, DWORD create) {
	const auto handle = CreateFileW(path.c_str(), access, sharing, nullptr, create,
		FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
	if (handle == INVALID_HANDLE_VALUE) {
		Require(create == OPEN_ALWAYS && GetLastError() == ERROR_SHARING_VIOLATION);
		return {};
	}
	Handle result {handle};
	BY_HANDLE_FILE_INFORMATION info {};
	Require(GetFileInformationByHandle(handle, &info) && info.nNumberOfLinks == 1 &&
		!(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)));
	return result;
}

Handle Lock(const fs::path &root) {
	return Open(root / "record.lock", GENERIC_WRITE, 0, OPEN_ALWAYS);
}

Handle LockMarkers(const fs::path &folder) {
	for (int attempt = 0; attempt < 100; ++attempt) {
		auto handle = Open(folder / "marks.lock", GENERIC_WRITE, 0, OPEN_ALWAYS);
		if (handle) {
			return handle;
		}
		Sleep(20);
	}
	throw std::runtime_error("Recording busy");
}

std::string Read(const fs::path &path) {
	const auto file = Open(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, OPEN_EXISTING);
	LARGE_INTEGER length {};
	Require(GetFileSizeEx(file.get(), &length) && length.QuadPart >= 0 && length.QuadPart <= 128 * 1024);
	auto count = static_cast<DWORD>(length.QuadPart);
	std::string text(count, '\0');
	DWORD read {};
	Require(ReadFile(file.get(), text.data(), count, &read, nullptr) && read == count);
	return text;
}

std::string OptionalText(const fs::path &path) {
	return Exists(path) ? Read(path) : std::string {};
}

std::string NewId() {
	std::random_device random;
	return std::format("{:08x}{:08x}{:08x}{:08x}", random(), random(), random(), random());
}

void Write(const fs::path &path, const std::string &data, bool replace = false) {
	const auto pending = path.parent_path() / (NewId() + ".pending");
	auto output = Open(pending, GENERIC_WRITE, 0, CREATE_NEW);
	try {
		DWORD written {};
		Require(WriteFile(output.get(), data.data(), static_cast<DWORD>(data.size()), &written, nullptr)
			&& written == data.size() && FlushFileBuffers(output.get()));
		output.reset();
		Require(MoveFileExW(pending.c_str(), path.c_str(), replace ? MOVEFILE_REPLACE_EXISTING : 0) != FALSE);
	} catch (...) {
		output.reset();
		DeleteFileW(pending.c_str());
		throw;
	}
}

fs::path Create(const fs::path &root, std::string_view prefix) {
	const auto folder = root / std::format("{}-{}-{}", prefix, FileTime(Clock::now()).substr(0, 15), NewId());
	Require(fs::create_directory(folder) && Exists(folder, true));
	return folder;
}

void Save(const fs::path &folder, const archive::Entries &entries, bool encrypt) {
	const auto path = folder / "diagnostics.zip";
	if (encrypt) {
		auto password = protection::Prompt();
		Require(password.has_value());
		try {
			archive::SaveEncrypted(path, entries, *password);
		} catch (...) {
			SecureZeroMemory(password->data(), password->size());
			throw;
		}
		SecureZeroMemory(password->data(), password->size());
	} else {
		archive::Save(path, entries);
	}
	std::wcout << path.native() << L'\n';
}

struct State {
	fs::path folder;
	Manifest manifest;
	bool complete;
	bool archived;
	[[nodiscard]] bool Pending() const {
		return manifest.Pending(archived);
	}
};

std::optional<State> Latest(const fs::path &root) {
	if (!Exists(root, true) || !Exists(root / "current.txt")) {
		return {};
	}
	const auto record = Current(Read(root / "current.txt"));
	const auto folder = root / record.folder;
	if (!Exists(folder, true)) {
		Require(record.done);
		return {};
	}
	const bool archived = Exists(folder / "diagnostics.zip");
	if (record.done || (archived && !Exists(folder / "capture.json"))) {
		return State {folder, {}, true, archived};
	}
	const auto manifest = ReadManifest(record, Read(folder / "capture.json"));
	return State {folder, manifest, Exists(folder / "complete.txt"), archived};
}

void RememberStop(const fs::path &folder, const trace::TraceControlResult &result) {
	Write(folder / "etw-stop.txt", std::format("control_status={} events_lost={} log_buffers_lost={}",
		result.status, result.events_lost, result.log_buffers_lost), true);
	if (!result.Stopped()) {
		std::wcerr << L"ETW を停止できませんでした。記録を開始した権限で -Action Stop を実行してください。\n";
		throw std::runtime_error("Stop failed");
	}
	if (result.status || result.events_lost || result.log_buffers_lost) {
		std::wcerr << L"ETW は停止済みですが、記録に欠落がある可能性があります。\n";
	}
}

fs::path TracePath(const fs::path &folder, bool privateTrace) {
	if (!privateTrace) {
		return folder / "events.etl";
	}
	const auto storage = folder.parent_path() / "private";
	const auto directory = storage / folder.filename();
	// Reject reparse points even during recovery after a process restart.
	Exists(storage, true);
	Exists(directory, true);
	return directory / "events.etl";
}

struct TraceSession {
	fs::path folder;
	std::string session;

	trace::TraceStartResult Start() const {
		const auto path = TracePath(folder, true);
		const auto storage = path.parent_path().parent_path();
		fs::create_directory(storage);
		Require(Exists(storage, true));
		Require(fs::create_directory(path.parent_path()) && Exists(path.parent_path(), true));
		Write(folder / "etw-starting.txt", session);
		return trace::StartTraceSession(std::wstring {session.begin(), session.end()}, path);
	}

	void Persist(const trace::TraceStartResult &start) const {
		auto text = std::format("start_status={}\nmozkey_enable={}\nwindows_tsf_enable={}\nwindows_tsf_ui_enable={}\n",
			start.start_status, start.mozkey_enable, start.windows_tsf_enable, start.windows_tsf_ui_enable);
		if (start.rollback_status) {
			text += std::format("stop_status={}\n", *start.rollback_status);
		}
		Write(folder / "etw-start.txt", text);
		if (const auto error = start.ExitStatus()) {
			std::wcerr << L"ETW を開始できませんでした (コード " << error << L")。";
			if (error == ERROR_ACCESS_DENIED) {
				std::wcerr << L"管理者権限が必要です。";
			}
			std::wcerr << L" -Action Stop で今回の記録を終了してください。\n";
		}
	}

	void Stop(trace::TraceSessionHandle handle) const {
		RememberStop(folder, trace::StopTraceSession(handle));
	}
};

void RecoverTrace(const fs::path &folder, bool privateTrace) {
	const auto session = Current(folder.filename().string()).Session();
	const auto start = OptionalText(folder / "etw-start.txt");
	const auto previous = OptionalText(folder / "etw-stop.txt");
	const auto attempted = OptionalText(folder / "etw-starting.txt");
	const auto path = TracePath(folder, privateTrace);
	const auto recovery = TraceRecovery(start, previous, attempted, session, Exists(path));
	Require(recovery != Recovery::Unconfirmed);
	if (recovery == Recovery::Stop) {
		RememberStop(folder, trace::StopMatchingTrace(std::wstring {session.begin(), session.end()}, path));
	}
}

void AddTraceMetadata(const fs::path &folder, archive::Entries &entries) {
	TraceMetadata metadata;
	for (const auto &entry : entries) {
		if (entry.name.starts_with("marks-")) {
			metadata.Include(entry);
		}
	}
	const auto path = TracePath(folder, true);
	const auto start = OptionalText(folder / "etw-start.txt");
	const auto stop = OptionalText(folder / "etw-stop.txt");
	std::optional<trace::Summary> read;
	if (metadata.CanRead(start, stop) && Exists(path)) {
		const auto file = Open(path, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
		const auto result = trace::ReadTrace(path, [] {}, [&](const trace::Event &event) { metadata.Visit(event); });
		if (result) {
			read = *result;
		}
	}
	if (!read) {
		std::wcerr << L"ETW の記録を読み取れませんでした。操作の申告と確認できた状態だけを保存します。\n";
	} else if (read->events_lost || read->buffers_lost) {
		std::wcerr << L"ETW の記録に欠落があります。\n";
	}
	auto &capture = entries.front().data;
	capture = metadata.Report(capture, start, stop, read);
}

constexpr auto archiveConflict =
	L"既存の diagnostics.zip の保存完了を確認できません。別の場所に移動してから -Action Stop を再実行してください。\n";

void Complete(const State &state) {
	const auto &folder = state.folder;
	if (state.complete && !state.Pending()) {
		std::wcout << folder.native() << L'\n';
		return;
	}
	const auto writing = LockMarkers(folder);
	if (!state.complete) {
		RecoverTrace(folder, state.manifest.require_etw);
		Write(folder / "complete.txt", Time(Clock::now(), false));
	}
	if (!state.Pending()) {
		std::wcout << folder.native() << L'\n';
		return;
	}
	if (state.archived) {
		std::wcerr << archiveConflict;
		throw std::runtime_error("Unconfirmed archive");
	}
	archive::Entries entries {{"capture.json", state.manifest.shareable}, {"complete.txt", CompletionTime(Read(folder / "complete.txt"))}};
	for (const auto &file : fs::directory_iterator {folder}) {
		const auto name = file.path().filename().string();
		if (name.ends_with(".etl") || name.ends_with(".csv")) {
			std::wcerr << L"記録は停止しました。旧版の ETL や CSV を含む記録は ZIP に変換できません。記録先を保持しました。\n";
			throw std::runtime_error("Legacy evidence remains private");
		}
		if (name.starts_with("marks-") && name.ends_with(".json")) {
			Require(entries.size() < 1024);
			entries.push_back(ShareMarker(name, Read(file.path())));
		}
	}
	if (state.manifest.require_etw) {
		AddTraceMetadata(folder, entries);
	}
	Save(folder, entries, state.manifest.encrypt);
	Write(folder.parent_path() / "current.txt", "done:" + folder.filename().string(), true);
	// Only our own files are disposable. Keep legacy source data for the operator.
	if (state.manifest.manual) {
		for (const auto &entry : entries) {
			fs::remove(folder / entry.name);
		}
		fs::remove(folder / "stop.request");
	}
}

} // namespace

void Inspect(const fs::path &root, Action action) {
	Handle lock;
	if (action == Action::Stop && Exists(root, true)) {
		lock = Lock(root);
	}
	const auto state = Latest(root);
	if (!state) {
		std::wcout << L"記録はありません。\n";
		Require(action == Action::Status);
		return;
	}
	if (action == Action::Status) {
		std::wcout << state->folder.native() << L'\n';
		if (!state->complete) {
			std::wcout << L"記録の終了を確認できません。中断した場合は -Action Stop を実行してください。\n";
		} else if (state->Pending() && state->archived) {
			std::wcout << archiveConflict;
		} else if (state->Pending()) {
			std::wcout << L"記録は終了し、ZIP は未保存です。-Action Stop で保存を再試行できます。\n";
		} else {
			std::wcout << L"記録は終了しています。\n";
		}
	} else if (!lock) {
		if (!state->complete && !StopRequested(state->folder)) {
			Write(state->folder / "stop.request", Time(Clock::now(), false));
		}
		std::wcout << L"記録元の処理が終了するまでお待ちください。\n";
	} else {
		Complete(*state);
	}
}

void Record(const fs::path &root, const Request &request, const Monitor &monitor) {
	fs::create_directories(root);
	Require(Exists(root, true));
	const auto lock = Lock(root);
	Require(lock != nullptr);
	const auto previous = Latest(root);
	if (previous && (!previous->complete || previous->Pending())) {
		std::wcerr << L"前の記録が未完了です。-Action Stop で前の記録を確認してください。\n";
		throw std::runtime_error("Incomplete recording");
	}
	const auto folder = Create(root, "capture");
	const auto record = Current(folder.filename().string());
	const auto manifest = Begin(record, request, Clock::now());
	Write(folder / "capture.json", manifest.shareable);
	Write(root / "current.txt", record.folder, true);
	if (request.require_etw) {
		TraceSession session {folder, record.Session()};
		WithTrace(session, [&] { monitor(folder); });
	} else {
		monitor(folder);
	}
	Complete({folder, manifest, false, false});
}

bool StopRequested(const fs::path &folder) {
	return Exists(folder / "stop.request");
}

fs::path Active(const fs::path &root) {
	const auto state = Latest(root);
	Require(state && !state->complete && state->manifest.manual && !Lock(root));
	return state->folder;
}

void Append(const fs::path &folder, const archive::Entry &entry) {
	const auto writing = LockMarkers(folder);
	Require(Active(folder.parent_path()) == folder && !StopRequested(folder));
	Write(folder / entry.name, entry.data);
}

void SaveSnapshot(const fs::path &root, const archive::Entry &entry, bool encrypt) {
	fs::create_directories(root);
	Require(Exists(root, true));
	Save(Create(root, "snapshot"), {entry}, encrypt);
}

} // namespace mozkey::manual::detail
