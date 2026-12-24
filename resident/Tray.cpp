#include "../interop/EtwTraceSession.hpp"
#include "Decode.hpp"
#include "EtwBroker.hpp"
#include "History.hpp"
#include "Toggle.hpp"
#include "Tray.hpp"
#include "TrayReport.hpp"

#ifdef MOZKEY_NATIVE_TRAY
#include "../native/tray/Field.hpp"
#include "../native/tray/Save.hpp"
#ifdef MOZKEY_TRAY_ROTATION_TEST
#include "../native/tray/RotationTest.hpp"
#endif
#else
#include "Resource.h"
#endif

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <evntprov.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wtsapi32.h>

#include "Provider.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <format>
#include <fstream>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace mozkey::trace;
constexpr UINT kTray = WM_APP + 1;
constexpr UINT_PTR kTimer = 1;

using resident::Marker;
using resident::DeclaredInput;
constexpr UINT kSampleIntervalMs = 250;
constexpr ULONGLONG kHeartbeatMs = 1'000;
constexpr auto kTimestampLength = UtcTimestampBuffer {}.size();
constexpr int kStopHotkey = VK_F11;
constexpr UINT kSaveAndExit = 1;
constexpr std::array kMarkers {Marker::ImeX, Marker::Stuck, Marker::Works};
static_assert(VK_F8 + kMarkers.size() == kStopHotkey);
constexpr USHORT kGenericDesktopPage = 0x01;
constexpr USHORT kKeyboardUsage = 0x06;
constexpr int kKeyDownMask = 0x8000;
constexpr auto kDevicePathCapacity = 1024;

constexpr std::string_view DeclareKeyboard(std::wstring_view value) {
	if (value == L"Internal") {
		return "Internal";
	}
	if (value == L"External") {
		return "External";
	}
	return "Unknown";
}

constexpr std::string_view DeclareLayout(std::wstring_view value) {
	if (value == L"US") {
		return "US";
	}
	if (value == L"JIS") {
		return "JIS";
	}
	return "Unknown";
}

static_assert(DeclareKeyboard(L"Internal") == "Internal" && DeclareKeyboard(L"External") == "External");
static_assert(DeclareLayout(L"US") == "US" && DeclareLayout(L"JIS") == "JIS");
static_assert(DeclareKeyboard(L"US") == "Unknown" && DeclareLayout(L"External") == "Unknown");
static_assert(DeclareKeyboard(resident::TrayDeclarations {}.keyboard) == "Unknown" &&
	DeclareLayout(resident::TrayDeclarations {}.layout) == "Unknown");

void Check(bool succeeded, std::string_view operation) {
	if (!succeeded) {
		throw std::runtime_error(std::string(operation));
	}
}

struct EtwError : std::runtime_error {
	EtwError(std::uint32_t status, std::string_view operation, bool canRetry = true)
		: std::runtime_error(std::format("{} (status {})", operation, status)), code(status), retryable(canRetry) {}
	std::uint32_t code;
	bool retryable;
};

void CheckEtw(std::uint32_t status, std::string_view operation, bool canRetry = true) {
	if (status != ERROR_SUCCESS) {
		throw EtwError(status, operation, canRetry);
	}
}

bool IsElevated() {
	HANDLE token {};
	Check(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token), "process token");
	TOKEN_ELEVATION elevation {};
	DWORD size {};
	const BOOL read = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size);
	CloseHandle(token);
	Check(read, "token elevation");
	return elevation.TokenIsElevated != 0;
}

std::string Now() {
	FILETIME time {};
	GetSystemTimePreciseAsFileTime(&time);
	const auto stamp = ToUtcTimestamp(Timestamp {std::bit_cast<std::int64_t>(time)});
	return std::string(std::string_view {*stamp});
}

#ifdef MOZKEY_TRAY_ROTATION_TEST
fs::path testRoot;
fs::path Root() { return testRoot; }
#else
fs::path Root() {
	PWSTR local {};
	Check(
		SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)),
		"LocalAppData"
	);
	const auto captureDir = fs::path(local) / L"MozkeyDiagnostics";
	CoTaskMemFree(local);
	fs::create_directories(captureDir);
	return captureDir;
}
#endif

fs::path PrivateDirectory(const fs::path &captureDir) {
	return captureDir.parent_path() / "private" / captureDir.filename();
}

#ifndef MOZKEY_NATIVE_TRAY
void Zip(const fs::path &staging, const fs::path &destination) {
	constexpr DWORD kArchiveTimeoutMs = 30'000;
	wchar_t system[MAX_PATH] {};
	const auto length = GetSystemDirectoryW(system, MAX_PATH);
	Check(length && length < MAX_PATH, "System32");
	const auto tar = fs::path(system) / L"tar.exe";
	wchar_t args[] = L"tar.exe -a -cf pending.zip report.json timeline.csv";
	STARTUPINFOW startup {sizeof(STARTUPINFOW)};
	PROCESS_INFORMATION process {};
	const auto launched = CreateProcessW(
		tar.c_str(),
		args,
		nullptr,
		nullptr,
		FALSE,
		CREATE_NO_WINDOW,
		nullptr,
		staging.c_str(),
		&startup,
		&process
	);
	Check(launched != FALSE, "tar.exe");
	CloseHandle(process.hThread);
	DWORD code = 1;
	const auto waitStatus = WaitForSingleObject(process.hProcess, kArchiveTimeoutMs);
	const bool finished =
		waitStatus == WAIT_OBJECT_0 && GetExitCodeProcess(process.hProcess, &code);
	CloseHandle(process.hProcess);
	// A timed-out tar process can still be writing. Publish only after successful exit.
	const auto archive = staging / "pending.zip";
	Check(finished && code == 0 && fs::file_size(archive) > 0, "ZIP");
	Check(MoveFileW(archive.c_str(), destination.c_str()) != FALSE, "publish ZIP");
	fs::remove(staging / "timeline.csv");
	fs::remove(staging / "report.json");
}
#endif

struct Target {
	DWORD pid {};
	DWORD tid {};
	unsigned long layout {};
	bool focus {};
#ifdef MOZKEY_NATIVE_TRAY
	std::optional<mozkey::observation::Target> field {};
#endif
	bool operator==(const Target &) const = default;

	static Target Read() {
#ifdef MOZKEY_NATIVE_TRAY
		const auto observed = mozkey::observation::ReadFocusedSnapshot();
		if (!observed) {
			return {};
		}
		const auto &state = observed->snapshot;
		return {state.process_id, state.thread_id, state.layout, true, observed->target};
#else
		Target target {};
		const HWND window = GetForegroundWindow();
		if (!window) {
			return {};
		}
		target.tid = GetWindowThreadProcessId(window, &target.pid);
		GUITHREADINFO gui {sizeof(GUITHREADINFO)};
		if (!target.tid || !GetGUIThreadInfo(target.tid, &gui)) {
			return {};
		}
		target.focus = gui.hwndFocus != nullptr;
		target.layout =
			static_cast<unsigned long>(reinterpret_cast<ULONG_PTR>(GetKeyboardLayout(target.tid)));
		return window == GetForegroundWindow() ? target : Target {};
#endif
	}

	std::string Line(std::string_view eventName) const {
		return std::format(
			"{},{},{},resident,,{},hkl=0x{:08X} focus={} ",
			Now(),
			pid,
			tid,
			eventName,
			layout,
			focus
		);
	}
};

auto Export(const fs::path &captureDir, const resident::History &history, TraceControlResult stop,
	DeclaredInput declared) {
#ifdef MOZKEY_NATIVE_TRAY
	auto lines = mozkey::tray::MarkedFields(history);
	Check(!lines.empty(), "No retained marker");
#else
	std::vector<std::string> lines {};
	for (const auto &row : history.rows) {
		lines.push_back(row.csv);
	}
#endif
	const auto start = lines.front().substr(0, kTimestampLength);
	unsigned rejected {};
	const auto staging = PrivateDirectory(captureDir);
	const auto summary = ReadTrace(
		staging / "events.etl",
		[] {},
		[&](const Event &event) {
			auto line = resident::DecodeRow(event);
			if (!line) {
				++rejected;
			} else if (line->compare(0, kTimestampLength, start) >= 0) {
				lines.push_back(std::move(*line));
			}
		}
	);
	Check(summary.has_value(), "ETL decode");
	const resident::TrayReport data {*summary, stop, rejected, history.truncated, declared};
#ifdef MOZKEY_NATIVE_TRAY
	return mozkey::tray::Prepare(std::move(lines), data);
#else
	std::ofstream timeline(staging / "timeline.csv", std::ios::binary);
	std::ofstream report(staging / "report.json", std::ios::binary);
	data.Write(lines, report, timeline);
	timeline.close();
	report.close();
	Check(timeline && report, "CSV/JSON");
	Zip(staging, captureDir / "diagnostics.zip");
#endif
}

bool AltDown() {
	return (GetAsyncKeyState(VK_MENU) & kKeyDownMask) != 0;
}

std::string DeviceModel(HANDLE device) {
	// Never store the device path, serial number or handle in the timeline.
	std::wstring path(kDevicePathCapacity, L'\0');
	UINT length = static_cast<UINT>(path.size());
	const auto used = GetRawInputDeviceInfoW(device, RIDI_DEVICENAME, path.data(), &length);
	if (used >= path.size()) {
		return "unknown";
	}
	return resident::Model(std::wstring_view(path).substr(0, used));
}

std::string ToggleDetails(const resident::ToggleKey &key, unsigned flags, std::string_view model) {
	constexpr auto pattern = "vk=0x{:02X} scan=0x{:02X} flags=0x{:02X} model={}";
	return std::format(pattern, key.vk, key.scan, flags, model);
}

struct Recorder {
	enum class State { Observing, Saving, Closing, Retry, Finished };

	NOTIFYICONDATAW icon {sizeof(NOTIFYICONDATAW)};
	fs::path captureDir {};
	TraceSessionHandle traceHandle {};
	std::unique_ptr<resident::EtwBroker> broker {};
	std::optional<TraceControlResult> stopped {};
	DeclaredInput declared {};
	resident::History history {};
	resident::ToggleFilter toggle {};
	resident::Comparison comparison {};
#ifdef MOZKEY_NATIVE_TRAY
	mozkey::tray::Field field {};
	mozkey::tray::PendingExport pending {};
#else
	std::future<void> pending {};
#endif
	Target last {};
	ULONGLONG lastSampleMs {};
	DWORD sessionId {};
	bool locked {};
	bool needsStop {};
	bool rawInputRegistered {};
	const std::atomic_bool *cancelled {};
	bool exitRequested {};
	State saveState {State::Observing};
	std::future<void> saving {};

	void Notify(const wchar_t *message) const {
		auto notice = icon;
		notice.uFlags = NIF_INFO;
		wcscpy_s(notice.szInfoTitle, L"Mozkey Diagnostics");
		wcscpy_s(notice.szInfo, message);
		notice.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
		Shell_NotifyIconW(NIM_MODIFY, &notice);
	}

	void Start() {
		stopped.reset();
		GUID id {};
		Check(SUCCEEDED(CoCreateGuid(&id)), "GUID");
		wchar_t guid[sizeof("{00000000-0000-0000-0000-000000000000}")] {};
		Check(StringFromGUID2(id, guid, static_cast<int>(std::size(guid))) != 0, "Format GUID");
		std::wstring suffix(guid);
		std::erase_if(suffix, [](wchar_t ch) { return ch == L'{' || ch == L'}' || ch == L'-'; });
		captureDir = Root() / suffix;
		Check(fs::create_directory(captureDir), "capture directory");
		const auto staging = PrivateDirectory(captureDir);
		const auto storage = staging.parent_path();
		fs::create_directory(storage);
		Check((GetFileAttributesW(storage.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) == 0, "private directory");
		Check(fs::create_directory(staging), "trace directory");
		resident::BrokerStartResult start {};
		if (broker) {
			start = broker->Start();
		} else {
			start.trace = StartTraceSession(L"Mozkey472-" + suffix, staging / "events.etl");
			traceHandle = start.trace.handle;
			start.stop_required = traceHandle != 0;
		}
		needsStop = start.stop_required;
		CheckEtw(start.transport_status, "ETW connection", false);
		CheckEtw(start.trace.ExitStatus(), "ETW start/provider");
		lastSampleMs = 0;
	}

	TraceControlResult Stop() {
		if (stopped) {
			return *stopped;
		}
		if (!needsStop) {
			return {.status = ERROR_WMI_INSTANCE_NOT_FOUND};
		}
		resident::BrokerStopResult stop {};
		if (broker) {
			stop = broker->Stop();
		} else {
			stop.trace = StopTraceSession(traceHandle);
		}
		CheckEtw(stop.transport_status, "ETW connection", false);
		if (!stop.trace.Stopped()) {
			throw EtwError(stop.trace.status, "ETW stop");
		}
		needsStop = false;
		traceHandle = 0;
		stopped = stop.trace;
		return *stopped;
	}

#ifdef MOZKEY_NATIVE_TRAY
	void SelectField(const Target &state, ULONGLONG tickMs) {
		field.Select(state.field, GetTickCount64(), toggle, comparison, [&] {
			// The last verified observation ends the interval. Do not expose
			// the timestamp of a key from an unverified or different field.
			if (!history.rows.empty()) {
				const auto utc = history.rows.back().csv.substr(0, kTimestampLength);
				history.Add(tickMs, utc + ",0,0,resident,,state,focus=false", resident::History::Kind::Boundary);
			}
			last = {};
			lastSampleMs = tickMs;
		});
	}

	void ResetField() {
		field.Select({}, 0, toggle, comparison, [] {});
		last = {};
	}
#endif

	void Mark(Marker marker, ULONGLONG tickMs, const Target &state) {
#ifdef MOZKEY_NATIVE_TRAY
		SelectField(state, tickMs);
		if (!field.Accept(tickMs, static_cast<DWORD>(GetMessageTime()))) {
			ResetField();
			history.Mark(tickMs, marker, Target {}.Line("marker") + "result=", resident::History::Kind::Boundary);
			return;
		}
#endif
		const auto change = comparison.Observe(marker, state.pid, state.tid, state.focus ? state.layout : 0);
		auto row = state.Line("marker");
		const auto provider = resident::Registration(state.pid);
		row += std::format("provider={} hklVsOpposite={} result=", provider, change);
		history.Mark(tickMs, marker, std::move(row));
	}

	bool ExportReady() const {
#ifdef MOZKEY_NATIVE_TRAY
		return pending.Ready();
#else
		if (!pending.valid()) {
			return false;
		}
		return pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
#endif
	}

	void FinishExport() {
#ifdef MOZKEY_NATIVE_TRAY
		if (pending.Finish()) {
#else
		if (pending.valid()) {
			pending.get();
#endif
			Notify(L"保存しました。%LOCALAPPDATA%\\MozkeyDiagnostics");
		}
	}

	void Save(bool resumeRecording) {
#ifdef MOZKEY_NATIVE_TRAY
		const auto stop = Stop();
		FinishExport();
#else
		FinishExport();
		const auto stop = Stop();
#endif
		if (!history.deadlineMs) {
			if (!captureDir.empty()) {
				const auto staging = PrivateDirectory(captureDir);
				fs::remove(staging / "events.etl");
				fs::remove(staging);
				fs::remove(captureDir);
				captureDir.clear();
			}
			return;
		}
		if (broker) {
			const auto transfer = broker->CopyTrace(PrivateDirectory(captureDir) / "events.etl");
			const bool canRetry = transfer != ERROR_BROKEN_PIPE && transfer != ERROR_PIPE_NOT_CONNECTED &&
				transfer != ERROR_TIMEOUT;
			CheckEtw(transfer, "ETL transfer", canRetry);
		}
		auto completedDir = std::move(captureDir);
		captureDir.clear();
		auto batch = std::move(history);
		history.Reset();
#ifdef MOZKEY_NATIVE_TRAY
		pending.Start(completedDir / "diagnostics.zip",
			[completedDir, batch = std::move(batch), stop, input = declared] {
				return Export(completedDir, batch, stop, input);
			});
		if (resumeRecording) {
			try {
				Start();
			} catch (...) {
				FinishExport();
				throw;
			}
		}
#else
		if (resumeRecording) {
			try {
				Start();
			} catch (...) {
				Export(completedDir, batch, stop, declared);
				throw;
			}
		}
		// Do not block the window thread on decoding or compression.
		pending = std::async(std::launch::async, Export, completedDir, std::move(batch), stop, declared);
#endif
		if (!resumeRecording) {
			FinishExport();
		}
	}

	void RequestSave(bool resumeRecording) {
		exitRequested = exitRequested || !resumeRecording;
		if (saving.valid() || saveState == State::Finished) {
			return;
		}
		saveState = resumeRecording ? State::Saving : State::Closing;
#ifdef MOZKEY_NATIVE_TRAY
		ResetField();
#else
		toggle = {};
#endif
		saving = std::async(std::launch::async, [this, resumeRecording] { Save(resumeRecording); });
	}

	void ReportSaveFailure(const std::exception &error) {
		saveState = State::Retry;
		std::fprintf(stderr, "%s\n", error.what());
		Notify(L"停止または保存に失敗しました。Ctrl+Shift+F11 で再試行できます。");
	}

	void FinishSave() {
		if (saving.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
			return;
		}
		try {
			saving.get();
		} catch (const EtwError &error) {
			if (!error.retryable) {
				saveState = State::Finished;
				PostQuitMessage(static_cast<int>(error.code));
			} else {
				ReportSaveFailure(error);
			}
			return;
		} catch (const std::exception &error) {
			ReportSaveFailure(error);
			return;
		}
		if (saveState == State::Closing) {
			saveState = State::Finished;
			PostQuitMessage(0);
		} else if (exitRequested) {
			RequestSave(false);
		} else if (saveState != State::Retry) {
			saveState = State::Observing;
		}
	}

	void Sample(ULONGLONG tickMs) {
		const auto state = locked ? Target {} : Target::Read();
#ifdef MOZKEY_NATIVE_TRAY
		SelectField(state, tickMs);
#endif
		if (!lastSampleMs || state != last || tickMs - lastSampleMs >= kHeartbeatMs) {
			history.Add(tickMs, state.Line("state"), state.focus ? resident::History::Kind::Sample : resident::History::Kind::Boundary);
			lastSampleMs = tickMs;
			last = state;
		}
	}

	void Input(LPARAM rawInputHandle, ULONGLONG tickMs) {
		RAWINPUT raw {};
		UINT size = sizeof(raw);
		const UINT bytes = GetRawInputData(
			reinterpret_cast<HRAWINPUT>(rawInputHandle),
			RID_INPUT,
			&raw,
			&size,
			sizeof(RAWINPUTHEADER)
		);
		constexpr auto keyboardBytes = sizeof(RAWINPUTHEADER) + sizeof(RAWKEYBOARD);
		const bool incomplete = bytes == UINT_MAX || bytes < keyboardBytes;
		if (locked || incomplete || raw.header.dwType != RIM_TYPEKEYBOARD) {
#ifdef MOZKEY_NATIVE_TRAY
			SelectField({}, tickMs);
#endif
			return;
		}
		const auto &packet = raw.data.keyboard;
		const resident::ToggleKey key {
			packet.VKey, packet.MakeCode, reinterpret_cast<ULONG_PTR>(raw.header.hDevice)
		};
		const auto event = toggle.Observe(key, packet.Flags, AltDown);
		if (event.empty()) {
			return;
		}
#ifdef MOZKEY_NATIVE_TRAY
		const auto state = Target::Read();
		SelectField(state, tickMs);
		if (!field.Accept(tickMs, static_cast<DWORD>(GetMessageTime()))) {
			toggle.SuppressHeld();
			return;
		}
		const auto model = DeviceModel(raw.header.hDevice);
		history.Add(tickMs, state.Line(event) + ToggleDetails(key, packet.Flags, model));
#else
		const auto model = DeviceModel(raw.header.hDevice);
		history.Add(tickMs, Target::Read().Line(event) + ToggleDetails(key, packet.Flags, model));
#endif
	}
};

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
	auto *recorder = reinterpret_cast<Recorder *>(GetWindowLongPtrW(window, GWLP_USERDATA));
	if (!recorder) {
		return DefWindowProcW(window, message, wParam, lParam);
	}
	auto &recorderState = *recorder;
	const auto tickMs = GetTickCount64();
	const bool observing = recorderState.saveState == Recorder::State::Observing;
	try {
		switch (message) {
		case WM_HOTKEY:
			if (wParam == kStopHotkey) {
				PostMessageW(window, WM_CLOSE, 0, 0);
			} else if (observing && !recorderState.locked && wParam >= VK_F8 && wParam <= VK_F10) {
				const auto marker = kMarkers[wParam - VK_F8];
				recorderState.Mark(marker, tickMs, Target::Read());
				const bool recovered = marker == Marker::Works;
				recorderState.Notify(recovered ? L"正常を記録しました" : L"症状を記録しました");
			}
			return 0;
		case WM_TIMER:
			if (recorderState.cancelled && recorderState.cancelled->load() && !recorderState.exitRequested) {
				recorderState.RequestSave(false);
			}
			if (recorderState.saving.valid()) {
				recorderState.FinishSave();
				return 0;
			}
			if (!observing) {
				return 0;
			}
			recorderState.Sample(tickMs);
			if (recorderState.ExportReady()) {
#ifdef MOZKEY_NATIVE_TRAY
				try {
					recorderState.FinishExport();
				} catch (const std::exception &error) {
					recorderState.ReportSaveFailure(error);
					// Stop the next ETW session while waiting for an explicit retry.
					recorderState.saving = std::async(std::launch::async, [recorder] { recorder->Stop(); });
					return 0;
				}
#else
				recorderState.FinishExport();
#endif
			}
			if (recorderState.history.Due(tickMs)) {
				recorderState.RequestSave(true);
			}
			return 0;
		case WM_WTSSESSION_CHANGE:
			if (static_cast<DWORD>(lParam) == recorderState.sessionId &&
				(wParam == WTS_SESSION_LOCK || wParam == WTS_SESSION_UNLOCK)) {
				recorderState.locked = wParam == WTS_SESSION_LOCK;
#ifdef MOZKEY_NATIVE_TRAY
				recorderState.ResetField();
#else
				recorderState.toggle = {};
#endif
				if (observing) {
					recorderState.history.Add(tickMs, Target {}.Line(recorderState.locked ? "lock" : "unlock"),
						resident::History::Kind::Boundary);
				}
			}
			return 0;
		case WM_INPUT_DEVICE_CHANGE:
			if (wParam == GIDC_REMOVAL) {
				recorderState.toggle.RemoveDevice(static_cast<ULONG_PTR>(lParam));
			}
			return 0;
		case WM_INPUT:
			if (observing) {
				recorderState.Input(lParam, tickMs);
			}
			break;
		case kTray:
			if (lParam == WM_RBUTTONUP) {
				HMENU menu = CreatePopupMenu();
				AppendMenuW(menu, MF_STRING, kSaveAndExit, L"保存して終了 (Ctrl+Shift+F11)");
				POINT cursorPosition {};
				GetCursorPos(&cursorPosition);
				SetForegroundWindow(window);
				const auto action = TrackPopupMenu(
					menu,
					TPM_RETURNCMD,
					cursorPosition.x,
					cursorPosition.y,
					0,
					window,
					nullptr
				);
				DestroyMenu(menu);
				if (action == kSaveAndExit) {
					PostMessageW(window, WM_CLOSE, 0, 0);
				}
			}
			return 0;
		case WM_ENDSESSION:
			if (wParam) {
				PostQuitMessage(0);
			}
			return 0;
		case WM_CLOSE:
			if (observing) {
				recorderState.Sample(tickMs);
			}
			recorderState.RequestSave(false);
			return 0;
		}
	} catch (const std::exception &error) {
		PostQuitMessage(1);
		std::fprintf(stderr, "%s\n", error.what());
		return 0;
	}
	return DefWindowProcW(window, message, wParam, lParam);
}

void Monitor(HWND window, Recorder &recorderState) {
	Check(ProcessIdToSessionId(GetCurrentProcessId(), &recorderState.sessionId), "Windows session");
	for (int hotkey = VK_F8; hotkey <= kStopHotkey; ++hotkey) {
		Check(
			RegisterHotKey(window, hotkey, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, hotkey),
			"Ctrl+Shift+F8..F11 unavailable"
		);
	}
	constexpr DWORD flags = RIDEV_INPUTSINK | RIDEV_DEVNOTIFY;
	const RAWINPUTDEVICE keyboard {kGenericDesktopPage, kKeyboardUsage, flags, window};
	Check(RegisterRawInputDevices(&keyboard, 1, sizeof(keyboard)), "Raw Input");
	recorderState.rawInputRegistered = true;
	Check(WTSRegisterSessionNotification(window, NOTIFY_FOR_THIS_SESSION), "WTS");
	recorderState.icon.hWnd = window;
	recorderState.icon.uID = 1;
	recorderState.icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
	recorderState.icon.uCallbackMessage = kTray;
	recorderState.icon.hIcon = LoadIconW(nullptr, IDI_INFORMATION);
	wcscpy_s(
		recorderState.icon.szTip,
		L"Mozkey | Ctrl+Shift+F8 × / F9 Aのまま / F10 正常 / F11 保存終了"
	);
	Check(Shell_NotifyIconW(NIM_ADD, &recorderState.icon), "tray icon");
	Check(SetTimer(window, kTimer, kSampleIntervalMs, nullptr) != 0, "timer");
	if (recorderState.cancelled && recorderState.cancelled->load()) {
		return;
	}
	recorderState.Start();
	SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&recorderState));
	recorderState.Sample(GetTickCount64());
	recorderState.Notify(L"待機中です。Ctrl+Shift+F8 × / F9 Aのまま / F10 正常 / F11 保存終了");
	MSG message {};
	int status {};
	while ((status = GetMessageW(&message, nullptr, 0, 0)) > 0) {
		DispatchMessageW(&message);
	}
	SetWindowLongPtrW(window, GWLP_USERDATA, 0);
	if (recorderState.saving.valid()) {
		recorderState.saving.get();
	}
	if (status < 0) {
		throw std::runtime_error("Recording interrupted. Check LocalAppData/MozkeyDiagnostics.");
	}
	if (message.wParam != 0) {
		throw EtwError(static_cast<std::uint32_t>(message.wParam), "Recording interrupted");
	}
	if (recorderState.saveState != Recorder::State::Finished && recorderState.saveState != Recorder::State::Closing) {
		recorderState.Save(false);
	}
}

#ifndef MOZKEY_NATIVE_TRAY
// Exercise the real ETW transport with a synthetic callback from another
// thread, then with a callback and an open transition on the target thread.
void TestCapture(Recorder &recorder, const Target &target, Marker marker) {
	static constexpr resident::ToggleKey backquote {VK_OEM_3, 0x29, 1};
	static constexpr resident::ToggleKey remapped {VK_KANJI, 0x1a, 1};
	const auto key = marker == Marker::Works ? remapped : backquote;
	for (const auto flags : {RI_KEY_MAKE, RI_KEY_MAKE, RI_KEY_BREAK}) {
		const auto event = recorder.toggle.Observe(key, flags, [] { return true; });
		if (!event.empty()) {
			const auto details = ToggleDetails(key, flags, "unknown");
			recorder.history.Add(GetTickCount64(), target.Line(event) + details);
		}
	}
	Sleep(20); // ETW uses the system clock, with coarser precision than Now().
	const auto emit = [] {
		REGHANDLE provider {};
		Check(
			EventRegister(&kMozkeyProvider, nullptr, nullptr, &provider) == ERROR_SUCCESS,
			"Test provider"
		);
		const auto registered = resident::Registration(GetCurrentProcessId());
		constexpr UCHAR information = 4;
		constexpr ULONGLONG inputDiagnostic = 0x1;
		const auto keyStatus = EventWriteString(
			provider,
			information,
			inputDiagnostic,
			L"tip.keyboard.down_result key=25 hr=0 eaten=1 open=0"
		);
		const auto modeStatus = EventWriteString(
			provider,
			information,
			inputDiagnostic,
			L"tip.mode.open_change scheduled=1 open=1"
		);
		EventUnregister(provider);
		Check(registered == "registered", "Provider lookup");
		Check(keyStatus == ERROR_SUCCESS && modeStatus == ERROR_SUCCESS, "Test events");
	};
	if (marker == Marker::Works) {
		emit();
	} else {
		std::async(std::launch::async, emit).get();
	}
	// Keep the synthetic marker out of the callback's millisecond bucket.
	Sleep(20);
	recorder.Mark(marker, GetTickCount64(), target);
}

void ExtractTip(HINSTANCE instance) {
	const auto resource = FindResourceW(instance, MAKEINTRESOURCEW(IDR_DIAGNOSTIC_TIP), RT_RCDATA);
	Check(resource != nullptr, "No diagnostic TIP embedded in this build.");
	const auto size = SizeofResource(instance, resource);
	const auto data = LockResource(LoadResource(instance, resource));
	Check(size && data, "TIP resource");
	const auto output = Root() / "mozc_tip64.dll";
	std::ofstream file(output, std::ios::binary | std::ios::noreplace);
	file.write(static_cast<const char *>(data), size);
	file.close();
	Check(file.good(), "Cannot export TIP (destination exists or write failed)");
}
#endif
} // namespace

int RunMonitor(std::wstring_view command, const std::atomic_bool *cancelled, resident::TrayDeclarations declarations) {
	const auto instance = GetModuleHandleW(nullptr);
	Recorder recorderState {};
	recorderState.cancelled = cancelled;
	recorderState.declared = {DeclareKeyboard(declarations.keyboard), DeclareLayout(declarations.layout)};
	HWND window {};
	const wchar_t *const windowName = L"MozkeyDiagnosticMonitor";
	bool windowClassRegistered {};
	int result = 0;
	try {
#ifdef MOZKEY_NATIVE_TRAY
		if (!command.empty()) {
			return ERROR_INVALID_PARAMETER;
		}
#else
		if (command == L"--self-test") {
			// CI uses the actual ETW start, rotation, reader and ZIP writer.
			// No global hotkeys, input devices or desktop probes are involved.
			const Target target {GetCurrentProcessId(), GetCurrentThreadId(), 0x04090409, true};
			recorderState.Start();
			TestCapture(recorderState, target, Marker::Stuck);
			recorderState.Save(true);
			TestCapture(recorderState, {target.pid, target.tid, 0x04110411, true}, Marker::Works);
			recorderState.Save(false);
			recorderState.Start();
			const auto unmarked = recorderState.captureDir;
			recorderState.history.Add(GetTickCount64(), target.Line("state"));
			recorderState.Save(false);
			Check(!fs::exists(unmarked) && !fs::exists(PrivateDirectory(unmarked)), "unmarked capture published");
			return 0;
		}
		if (command == L"--export-tip") {
			ExtractTip(instance);
			return 0;
		}
#endif
		if (cancelled && cancelled->load()) {
			return ERROR_CANCELLED;
		}
		if (!IsElevated()) {
			const auto status = resident::EtwBroker::Launch(recorderState.broker);
			if (status == ERROR_CANCELLED) {
				return ERROR_CANCELLED;
			}
			CheckEtw(status, "ETW permissions");
		}
		if (cancelled && cancelled->load()) {
			return ERROR_CANCELLED;
		}
		WNDCLASSW windowClass {};
		windowClass.lpfnWndProc = WindowProc;
		windowClass.hInstance = instance;
		windowClass.lpszClassName = windowName;
		Check(RegisterClassW(&windowClass) != 0, "window class");
		windowClassRegistered = true;
		window = CreateWindowW(
			windowClass.lpszClassName,
			L"Mozkey Diagnostics",
			0,
			0,
			0,
			0,
			0,
			nullptr,
			nullptr,
			instance,
			nullptr
		);
		Check(window != nullptr, "window");
		Monitor(window, recorderState);
	} catch (const EtwError &error) {
		result = 1;
		if (command.empty()) {
			std::fprintf(stderr, "%s\n", error.what());
			result = static_cast<int>(error.code);
		}
	} catch (const std::exception &error) {
		if (command.empty()) {
			std::fprintf(stderr, "%s\n", error.what());
		}
		result = 1;
	}
	for (int attempt = 0; recorderState.traceHandle && attempt < 3; ++attempt) {
		if (StopTraceSession(recorderState.traceHandle).Stopped()) {
			recorderState.traceHandle = 0;
		} else {
			Sleep(100);
		}
	}
	if (window) {
		KillTimer(window, kTimer);
		for (int hotkey = VK_F8; hotkey <= kStopHotkey; ++hotkey) {
			UnregisterHotKey(window, hotkey);
		}
		if (recorderState.rawInputRegistered) {
			const RAWINPUTDEVICE keyboard {kGenericDesktopPage, kKeyboardUsage, RIDEV_REMOVE, nullptr};
			RegisterRawInputDevices(&keyboard, 1, sizeof(keyboard));
		}
		Shell_NotifyIconW(NIM_DELETE, &recorderState.icon);
		WTSUnRegisterSessionNotification(window);
		DestroyWindow(window);
	}
	if (windowClassRegistered) {
		UnregisterClassW(windowName, instance);
	}
	return result;
}


#ifdef MOZKEY_TRAY_ROTATION_TEST
void mozkey::tray::test::Rotate(const fs::path &root, void (*emit)(), bool (*verify)(const fs::path &)) {
	testRoot = root;
	Recorder recorder {};
	const Target target {GetCurrentProcessId(), GetCurrentThreadId(), 0x04090409, true};
	const auto record = [&](Marker marker, bool resume) {
		const auto folder = recorder.captureDir;
		recorder.history.Add(GetTickCount64(), target.Line("state"));
		emit();
		recorder.history.Mark(GetTickCount64(), marker, target.Line("marker") + "result=");
		recorder.Save(resume);
		return folder;
	};
	try {
		recorder.Start();
		const auto failure = record(Marker::Stuck, true);
		const auto recovery = record(Marker::Works, false);
		Check(failure != recovery, "Reused tray directory");
		for (const auto &folder : {failure, recovery}) {
			Check(verify(PrivateDirectory(folder) / "events.etl"), "Unexpected structured events");
			const auto zip = archive::Read(folder / "diagnostics.zip");
			Check(zip.size() == 2 && zip[0].name == "report.json" && zip[1].name == "timeline.csv",
				"Unexpected tray archive");
			const bool stuck = folder == failure;
			Check(zip[0].data.contains(R"("markers":1,)") &&
				zip[1].data.contains("result=stuck") == stuck && zip[1].data.contains("result=works") != stuck,
				"Crossed markers");
			Check(!zip[1].data.contains("MozkeyToggle") && !zip[1].data.contains("ReusedOnPress"),
				"Private structured query was exported");
		}
		recorder.Start();
		const auto unmarked = recorder.captureDir;
		recorder.history.Add(GetTickCount64(), target.Line("state"));
		recorder.Save(false);
		Check(!fs::exists(unmarked) && !fs::exists(PrivateDirectory(unmarked)), "Unmarked recording published");
	} catch (...) {
		if (recorder.traceHandle) {
			(void)StopTraceSession(recorder.traceHandle);
		}
		throw;
	}
}
#endif
