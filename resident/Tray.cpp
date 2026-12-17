#include "Decode.hpp"
#include "History.hpp"
#include "../interop/EtwTraceSession.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wtsapi32.h>

#include <algorithm>
#include <bit>
#include <format>
#include <fstream>
#include <future>
#include <chrono>
#include <stdexcept>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace mozkey::trace;
constexpr UINT kTray = WM_APP + 1;
constexpr UINT_PTR kTimer = 1;

void Check(bool ok, const char* what)
{
	if (!ok) {
		throw std::runtime_error(what);
	}
}

std::string Now()
{
	FILETIME time {};
	GetSystemTimePreciseAsFileTime(&time);
	const auto stamp = ToUtcTimestamp(Timestamp {std::bit_cast<std::int64_t>(time)});
	return std::string(std::string_view {*stamp});
}

fs::path Root()
{
	PWSTR local {};
	Check(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)), "LocalAppData");
	const auto dir = fs::path(local) / L"MozkeyDiagnostics";
	CoTaskMemFree(local);
	fs::create_directories(dir);
	return dir;
}

void Zip(const fs::path& dir)
{
	wchar_t system[MAX_PATH] {};
	const auto length = GetSystemDirectoryW(system, MAX_PATH);
	Check(length && length < MAX_PATH, "System32");
	const auto tar = fs::path(system) / L"tar.exe";
	wchar_t args[] = L"tar.exe -a -cf diagnostics.zip report.json timeline.csv";
	STARTUPINFOW startup {sizeof(STARTUPINFOW)};
	PROCESS_INFORMATION process {};
	Check(CreateProcessW(tar.c_str(), args, nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
		nullptr, dir.c_str(), &startup, &process), "tar.exe");
	CloseHandle(process.hThread);
	DWORD code = 1;
	const bool finished = WaitForSingleObject(process.hProcess, 30000) == WAIT_OBJECT_0 &&
		GetExitCodeProcess(process.hProcess, &code);
	CloseHandle(process.hProcess);
	Check(finished && code == 0 && fs::file_size(dir / "diagnostics.zip") > 0, "ZIP");
	fs::remove(dir / "timeline.csv");
	fs::remove(dir / "report.json");
}

struct Target
{
	DWORD pid {}, tid {};
	unsigned long layout {};
	bool focus {};
	bool operator==(const Target&) const = default;

	static Target Read()
	{
		Target target;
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
		target.layout = static_cast<unsigned long>(reinterpret_cast<ULONG_PTR>(GetKeyboardLayout(target.tid)));
		return window == GetForegroundWindow() ? target : Target {};
	}

	std::string Line(std::string_view kind) const
	{
		return std::format("{},{},{},resident,,{},hkl=0x{:08X} focus={} ", Now(), pid, tid, kind, layout, focus);
	}
};

void Export(const fs::path& dir, const resident::History& history)
{
	std::vector<std::string> lines;
	for (const auto& row : history.rows) {
		lines.push_back(row.second);
	}
	const auto start = lines.front().substr(0, 24);
	const auto markers = std::ranges::count_if(lines, [](const auto& row) {
		return row.contains(",resident,,marker,");
	});
	unsigned tsf {}, tip {}, rejected {};
	const auto summary = ReadTrace(dir / "events.etl", [] {}, [&](const Event& event) {
		auto line = resident::DecodeRow(event);
		if (!line) {
			++rejected;
		} else if (line->compare(0, 24, start) >= 0) {
			(event.provider == Provider::kMozkey ? tip : tsf)++;
			lines.push_back(std::move(*line));
		}
	});
	Check(summary.has_value(), "ETL decode");
	std::ranges::stable_sort(lines, {}, [](const std::string& line) { return std::string_view(line).substr(0, 24); });
	std::ofstream timeline(dir / "timeline.csv");
	timeline << "utc,pid,tid,source,event_id,event,details\n";
	for (const auto& line : lines) {
		timeline << line << '\n';
	}
	timeline.close();
	std::ofstream report(dir / "report.json");
	report << std::format(R"({{"schema":1,"markers":{},"tsfRows":{},"tipRows":{},"rejected":{},"eventsLost":{},"buffersLost":{},"historyTruncated":{},"tipObserved":{}}})",
		markers, tsf, tip, rejected, summary->events_lost, summary->buffers_lost, history.truncated, tip > 0);
	report.close();
	Check(timeline && report, "CSV/JSON");
	Zip(dir);
}

struct Recorder
{
	NOTIFYICONDATAW icon {sizeof(NOTIFYICONDATAW)};
	fs::path dir;
	std::wstring session;
	resident::History history;
	resident::Toggle toggle;
	resident::Comparison comparison;
	std::future<void> pending;
	Target last {};
	ULONGLONG previous {};
	bool running {}, locked {};

	void Notify(const wchar_t* message)
	{
		icon.uFlags = NIF_INFO;
		wcscpy_s(icon.szInfoTitle, L"Mozkey Diagnostics");
		wcscpy_s(icon.szInfo, message);
		icon.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
		Shell_NotifyIconW(NIM_MODIFY, &icon);
	}

	void Start()
	{
		GUID id {};
		Check(SUCCEEDED(CoCreateGuid(&id)), "GUID");
		wchar_t guid[40] {};
		StringFromGUID2(id, guid, 40);
		std::wstring suffix(guid + 1, 36);
		std::erase(suffix, L'-');
		session = L"Mozkey472-" + suffix;
		dir = Root() / suffix;
		Check(fs::create_directory(dir), "capture directory");
		const int status = StartTraceSession(session, dir / "events.etl", true);
		Check(status == 0, "ETW start/provider (run as administrator)");
		running = true;
		previous = 0;
	}

	void Stop()
	{
		if (running) {
			Check(StopTraceSession(session) == 0, "ETW stop");
			running = false;
		}
	}

	void Mark(int key, ULONGLONG tick, const Target& state)
	{
		const auto change = comparison.Observe(key, state.pid, state.tid, state.layout);
		history.Mark(tick, key, state.Line("marker") + std::format("hklVsOpposite={} result=", change));
	}

	void FinishExport()
	{
		if (pending.valid()) {
			pending.get();
			Notify(L"保存しました。%LOCALAPPDATA%\\MozkeyDiagnostics");
		}
	}

	void Save(bool resume)
	{
		Stop();
		const auto closed = dir;
		auto batch = std::move(history);
		history.Reset();
		if (resume) {
			try {
				Start();
			} catch (...) {
				Export(closed, batch);
				throw;
			}
		}
		// Do not block the window thread on decoding or compression.
		FinishExport();
		pending = std::async(std::launch::async, Export, closed, std::move(batch));
		if (!resume) {
			FinishExport();
		}
	}

	void Sample(ULONGLONG tick)
	{
		const auto state = locked ? Target {} : Target::Read();
		if (!previous || state != last || tick - previous >= 1000) {
			history.Add(tick, state.Line("state"));
			previous = tick;
			last = state;
		}
	}

	void Input(LPARAM param, ULONGLONG tick)
	{
		RAWINPUT raw {};
		UINT size = sizeof(raw);
		const UINT bytes = GetRawInputData(reinterpret_cast<HRAWINPUT>(param), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER));
		if (locked || bytes == UINT_MAX || bytes < sizeof(RAWINPUTHEADER) + sizeof(RAWKEYBOARD) ||
			raw.header.dwType != RIM_TYPEKEYBOARD) {
			return;
		}
		const auto& key = raw.data.keyboard;
		const bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
		if (toggle.Accept(key.VKey, key.MakeCode, key.Flags, alt, reinterpret_cast<ULONG_PTR>(raw.header.hDevice))) {
			// Emit only the two fixed-width hexadecimal model IDs. Never store
			// device handles, HID paths, serial numbers or keyboard text.
			std::wstring path(1024, L'\0');
			UINT length = static_cast<UINT>(path.size());
			const auto used = GetRawInputDeviceInfoW(raw.header.hDevice, RIDI_DEVICENAME, path.data(), &length);
			std::string model = "unknown";
			if (used < path.size()) {
				const auto pos = path.find(L"VID_");
				if (pos != path.npos && pos + 17 <= used && path.compare(pos + 8, 5, L"&PID_") == 0) {
					const auto vid = path.substr(pos + 4, 4);
					const auto pid = path.substr(pos + 13, 4);
					if ((vid + pid).find_first_not_of(L"0123456789abcdefABCDEF") == path.npos) {
						model = "VID_" + std::string(vid.begin(), vid.end()) + "&PID_" + std::string(pid.begin(), pid.end());
					}
				}
			}
			history.Add(tick, Target::Read().Line(key.Flags ? "toggle.up" : "toggle.down") +
				std::format("vk=0x{:02X} scan=0x29 flags=0x{:02X} model={}", key.VKey, key.Flags, model));
		}
	}
};

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM key, LPARAM param)
{
	auto* recorder = reinterpret_cast<Recorder*>(GetWindowLongPtrW(window, GWLP_USERDATA));
	if (!recorder) {
		return DefWindowProcW(window, message, key, param);
	}
	auto& app = *recorder;
	const auto tick = GetTickCount64();
	try {
		switch (message) {
		case WM_HOTKEY:
			if (key == 11) {
				PostMessageW(window, WM_CLOSE, 0, 0);
			} else if (!app.locked && key >= 8 && key <= 10) {
				app.Mark(static_cast<int>(key), tick, Target::Read());
				app.Notify(key == 10 ? L"正常を記録しました" : L"症状を記録しました");
			}
			return 0;
		case WM_TIMER:
			app.Sample(tick);
			if (app.pending.valid() && app.pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
				app.FinishExport();
			}
			if (app.history.Due(tick)) {
				app.Save(true);
			}
			return 0;
		case WM_WTSSESSION_CHANGE:
			if (key == WTS_SESSION_LOCK || key == WTS_SESSION_UNLOCK) {
				app.locked = key == WTS_SESSION_LOCK;
				app.toggle = {};
				app.history.Add(tick, Target {}.Line(app.locked ? "lock" : "unlock"));
			}
			return 0;
		case WM_INPUT:
			app.Input(param, tick);
			break;
		case kTray:
			if (param == WM_RBUTTONUP) {
				HMENU menu = CreatePopupMenu();
				AppendMenuW(menu, MF_STRING, 1, L"保存して終了 (Ctrl+Shift+F11)");
				POINT pt {};
				GetCursorPos(&pt);
				SetForegroundWindow(window);
				const auto action = TrackPopupMenu(menu, TPM_RETURNCMD, pt.x, pt.y, 0, window, nullptr);
				DestroyMenu(menu);
				if (action == 1) {
					PostMessageW(window, WM_CLOSE, 0, 0);
				}
			}
			return 0;
		case WM_ENDSESSION:
			if (!key) {
				return 0;
			}
			[[fallthrough]];
		case WM_CLOSE:
			PostQuitMessage(0);
			return 0;
		}
	} catch (const std::exception& error) {
		PostQuitMessage(1);
		MessageBoxA(nullptr, error.what(), "Mozkey Diagnostics", MB_ICONERROR);
		return 0;
	}
	return DefWindowProcW(window, message, key, param);
}

void Monitor(HWND window, Recorder& app)
{
	for (int i = 8; i <= 11; ++i) {
		Check(RegisterHotKey(window, i, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_F1 + i - 1), "Ctrl+Shift+F8..F11 unavailable");
	}
	const RAWINPUTDEVICE keyboard {1, 6, RIDEV_INPUTSINK, window};
	Check(RegisterRawInputDevices(&keyboard, 1, sizeof(keyboard)), "Raw Input");
	Check(WTSRegisterSessionNotification(window, NOTIFY_FOR_THIS_SESSION), "WTS");
	app.icon.hWnd = window;
	app.icon.uID = 1;
	app.icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
	app.icon.uCallbackMessage = kTray;
	app.icon.hIcon = LoadIconW(nullptr, IDI_INFORMATION);
	wcscpy_s(app.icon.szTip, L"Mozkey | Ctrl+Shift+ F8 × / F9 Aのまま / F10 正常 / F11 保存終了");
	Check(Shell_NotifyIconW(NIM_ADD, &app.icon), "tray icon");
	Check(SetTimer(window, kTimer, 250, nullptr) != 0, "timer");
	app.Start();
	SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&app));
	app.Sample(GetTickCount64());
	app.Notify(L"待機中です。Ctrl+Shift+ F8 × / F9 Aのまま / F10 正常 / F11 保存終了");
	MSG msg {};
	int status;
	while ((status = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
		DispatchMessageW(&msg);
	}
	SetWindowLongPtrW(window, GWLP_USERDATA, 0);
	if (status < 0 || msg.wParam != 0) {
		throw std::runtime_error("Recording interrupted. Check LocalAppData/MozkeyDiagnostics.");
	}
	app.Sample(GetTickCount64());
	app.Save(false);
}

void ExtractTip(HINSTANCE instance)
{
	const auto resource = FindResourceW(instance, MAKEINTRESOURCEW(101), RT_RCDATA);
	Check(resource != nullptr, "No diagnostic TIP embedded in this build.");
	const auto size = SizeofResource(instance, resource);
	const auto data = LockResource(LoadResource(instance, resource));
	Check(size && data, "TIP resource");
	const auto output = Root() / "mozc_tip64.dll";
	std::ofstream file(output, std::ios::binary | std::ios::noreplace);
	file.write(static_cast<const char*>(data), size);
	file.close();
	Check(file.good(), "Cannot export TIP (destination exists or write failed)");
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR command, int)
{
	Recorder app;
	HWND window {};
	int result = 0;
	try {
		if (std::wstring_view(command) == L"--self-test") {
			// CI uses the actual ETW start, rotation, reader and ZIP writer.
			// No global hotkeys, input devices or desktop probes are involved.
			app.Start();
			app.Mark(9, 100, {100, 2, 0x04090409, true});
			app.Save(true);
			app.Mark(10, 200, {100, 2, 0x04110411, true});
			app.Save(false);
			return 0;
		}
		if (std::wstring_view(command) == L"--export-tip") {
			ExtractTip(instance);
			return 0;
		}
		WNDCLASSW wc {};
		wc.lpfnWndProc = WindowProc;
		wc.hInstance = instance;
		wc.lpszClassName = L"MozkeyDiagnosticMonitor";
		Check(RegisterClassW(&wc) != 0, "window class");
		window = CreateWindowW(wc.lpszClassName, L"Mozkey Diagnostics", 0, 0, 0, 0, 0,
			nullptr, nullptr, instance, nullptr);
		Check(window != nullptr, "window");
		Monitor(window, app);
	} catch (const std::exception& error) {
		if (app.running) {
			(void)StopTraceSession(app.session);
		}
		result = 1;
		if (*command) {
			return result;
		}
		MessageBoxA(nullptr, error.what(), "Mozkey Diagnostics", MB_ICONERROR);
	}
	if (window) {
		Shell_NotifyIconW(NIM_DELETE, &app.icon);
		WTSUnRegisterSessionNotification(window);
		DestroyWindow(window);
	}
	return result;
}
