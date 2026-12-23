#include "RunTrial.hpp"
#include "../buttons/Operation.hpp"
#include "../../resident/Toggle.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wtsapi32.h>

#include <array>
#include <atomic>
#include <mutex>
#include <random>
#include <string_view>

namespace mozkey::observation {
namespace {
using namespace std::chrono_literals;
using detail::Focus;

constexpr UINT kSendFlags = SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT;
constexpr wchar_t kWindowClass[] = L"MozkeyDiagnostics.Observation";
constexpr wchar_t kRequest[] = L"Mozkey.472.FocusSnapshot.v2.{D6229DFA-F7EE-4D79-A935-73E69D63799B}";

constexpr wchar_t kRecovery[] = L"Mozkey.472.FocusSnapshot.v3.{D6229DFA-F7EE-4D79-A935-73E69D63799B}";

bool SafeEdit(HWND window) {
	wchar_t name[128] {};
	if (!GetClassNameW(window, name, static_cast<int>(std::size(name)))) {
		return false;
	}
	// A browser may expose the same HWND for both plain and secret fields.
	const bool known = _wcsicmp(name, L"Edit") == 0 || _wcsicmp(name, L"RichEdit20W") == 0 ||
		_wcsicmp(name, L"RichEditD2DPT") == 0 || _wcsicmp(name, L"RICHEDIT50W") == 0;
	const auto style = GetWindowLongPtrW(window, GWL_STYLE);
	if (!known || !style || (style & ES_PASSWORD)) {
		return false;
	}
	DWORD_PTR password {};
	return SendMessageTimeoutW(window, EM_GETPASSWORDCHAR, 0, 0, kSendFlags, 100, &password) && !password;
}

std::expected<Focus, Failure> ReadFocus() {
	const HWND window = GetForegroundWindow();
	DWORD process {};
	const auto thread = GetWindowThreadProcessId(window, &process);
	GUITHREADINFO gui {sizeof(GUITHREADINFO)};
	if (!thread || !GetGUIThreadInfo(thread, &gui) || !gui.hwndFocus) {
		return std::unexpected(Failure::TargetUnavailable);
	}
	DWORD owner {};
	const auto focusThread = GetWindowThreadProcessId(gui.hwndFocus, &owner);
	if (!focusThread || !process || owner != process) {
		return std::unexpected(Failure::FocusChanged);
	}
	if (!SafeEdit(gui.hwndFocus)) {
		return std::unexpected(Failure::ProtectedInput);
	}
	GUITHREADINFO verified {sizeof(GUITHREADINFO)};
	if (!GetGUIThreadInfo(thread, &verified) || verified.hwndFocus != gui.hwndFocus ||
		window != GetForegroundWindow() ||
		GetWindowThreadProcessId(verified.hwndFocus, &owner) != focusThread || owner != process) {
		return std::unexpected(Failure::FocusChanged);
	}
	return Focus {reinterpret_cast<std::uintptr_t>(window), reinterpret_cast<std::uintptr_t>(gui.hwndFocus),
		process, focusThread};
}

bool MatchesProcess(DWORD process, std::wstring_view expected) {
	if (expected.empty()) {
		return true;
	}
	const auto handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process);
	if (!handle) {
		return false;
	}
	std::array<wchar_t, 32768> path {};
	DWORD size = static_cast<DWORD>(path.size());
	const auto read = QueryFullProcessImageNameW(handle, 0, path.data(), &size);
	CloseHandle(handle);
	if (!read) {
		return false;
	}
	std::wstring_view name {path.data(), size};
	name.remove_prefix(name.find_last_of(L"\\/") + 1);
	const auto stripExtension = [](std::wstring_view value) {
		if (value.size() >= 4 && _wcsnicmp(value.data() + value.size() - 4, L".exe", 4) == 0) {
			value.remove_suffix(4);
		}
		return value;
	};
	name = stripExtension(name);
	expected = stripExtension(expected);
	return !expected.empty() && name.size() == expected.size() &&
		CompareStringOrdinal(name.data(), static_cast<int>(name.size()), expected.data(),
			static_cast<int>(expected.size()), TRUE) == CSTR_EQUAL;
}

bool Requested(const Selection &selection, const Focus &focus) {
	if (selection.edit_window) {
		return focus.process == GetCurrentProcessId() && focus.edit == selection.edit_window;
	}
	return focus.process != GetCurrentProcessId() && MatchesProcess(focus.process, selection.process_name);
}

Reply QueryTip(const Focus &target, WPARAM phase, LPARAM token, bool recovery = false) {
	const auto message = RegisterWindowMessageW(recovery ? kRecovery : kRequest);
	if (!message) {
		return Reply::Unavailable;
	}
	HWND candidate {};
	while ((candidate = FindWindowExW(HWND_MESSAGE, candidate, L"Mozc Immersive Task Message Window", nullptr))) {
		DWORD process {};
		const auto thread = GetWindowThreadProcessId(candidate, &process);
		if (process != target.process || thread != target.thread) {
			continue;
		}
		const auto current = ReadFocus();
		if (!current || !current->Matches(target.Select())) {
			return Reply::Unavailable;
		}
		DWORD_PTR answer {};
		if (!SendMessageTimeoutW(candidate, message, phase, token, kSendFlags, 250, &answer)) {
			return Reply::NoReply;
		}
		return answer == (recovery ? 0x473u : 0x472u) ? Reply::Acknowledged : Reply::Rejected;
	}
	return Reply::Unavailable;
}

bool KeyboardAvailable(HWND expectedOwner) {
	std::array<RAWINPUTDEVICE, 64> registrations {};
	UINT count = static_cast<UINT>(registrations.size());
	const UINT n = GetRegisteredRawInputDevices(registrations.data(), &count, sizeof(RAWINPUTDEVICE));
	if (n > registrations.size()) {
		return false;
	}
	for (UINT i = 0; i < n; ++i) {
		const auto &entry = registrations[i];
		if (entry.usUsagePage == 1 && (entry.usUsage == 6 || entry.usUsage == 0)) {
			return expectedOwner && entry.hwndTarget == expectedOwner && entry.usUsage == 6;
		}
	}
	return !expectedOwner;
}

detail::Key Classify(const RAWKEYBOARD &packet) {
	if (packet.Flags & ~(RI_KEY_BREAK)) {
		return detail::Key::Other;
	}
	if ((packet.VKey == VK_MENU || packet.VKey == VK_LMENU) && packet.MakeCode == 0x38) {
		return detail::Key::Alt;
	}
	const resident::ToggleKey candidate {packet.VKey, packet.MakeCode};
	if (!candidate.IsCandidate()) {
		return detail::Key::Other;
	}
	return packet.VKey == VK_OEM_3 ? detail::Key::Backquote : detail::Key::Ime;
}

class Desktop {
public:
	Desktop(DWORD id, bool locked, bool recovery)
		: session {id, locked}, recovery_ {recovery} {}
	Desktop(const Desktop &) = delete;
	Desktop &operator=(const Desktop &) = delete;

	bool Start() {
		WNDCLASSW definition {};
		definition.hInstance = GetModuleHandleW(nullptr);
		definition.lpszClassName = kWindowClass;
		definition.lpfnWndProc = Procedure;
		registered_ = RegisterClassW(&definition) != 0;
		if (!registered_) {
			return false;
		}
		window_ = CreateWindowExW(0, kWindowClass, nullptr, 0, 0, 0, 0, 0,
			HWND_MESSAGE, nullptr, definition.hInstance, this);
		subscribed_ = window_ && WTSRegisterSessionNotification(window_, NOTIFY_FOR_THIS_SESSION);
		return subscribed_;
	}

	~Desktop() {
		StopListening();
		if (subscribed_) {
			WTSUnRegisterSessionNotification(window_);
		}
		if (window_) {
			DestroyWindow(window_);
		}
		if (registered_) {
			UnregisterClassW(kWindowClass, GetModuleHandleW(nullptr));
		}
	}

	static auto Now() { return std::chrono::steady_clock::now(); }
	static trace::Timestamp Utc() {
		FILETIME time {};
		GetSystemTimePreciseAsFileTime(&time);
		return trace::Timestamp {(static_cast<std::int64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime};
	}
	static auto Read() { return ReadFocus(); }

	Reply Request(const Focus &target, bool begin) const {
		return QueryTip(target, begin ? 1 : 2, token_, recovery_);
	}

	void AttachProbe(Observation &result) const {
		if (recovery_) {
			result.recovery_ticket = token_;
		}
	}

	void CancelProbe(const Target &target) const {
		// Only a verified, non-sensitive target may receive a cancellation.
		const auto focus = ReadFocus();
		if (focus && focus->Matches(target)) {
			QueryTip(*focus, 0, token_, true);
		}
	}

	static Reply Snapshot(const Focus &target) {
		// Phase and token zero request a snapshot without starting key observation.
		return QueryTip(target, 0, 0);
	}

	static bool AtTaskbar() {
		const auto foreground = GetForegroundWindow();
		const auto owner = GetAncestor(foreground, GA_ROOTOWNER);
		const auto shell = GetShellWindow();
		DWORD process {};
		DWORD shellProcess {};
		wchar_t name[64] {};
		if (!foreground || !owner || !shell || !GetWindowThreadProcessId(owner, &process) ||
			!GetWindowThreadProcessId(shell, &shellProcess) || process != shellProcess ||
			!GetClassNameW(owner, name, static_cast<int>(std::size(name)))) {
			return false;
		}
		const std::wstring_view type {name};
		return (type == L"Shell_TrayWnd" || type == L"Shell_SecondaryTrayWnd") &&
			GetForegroundWindow() == foreground;
	}

	std::expected<void, Failure> Listen() {
		if (!KeyboardAvailable(nullptr)) {
			return std::unexpected(Failure::RegistrationConflict);
		}
		const RAWINPUTDEVICE device {1, 6, RIDEV_INPUTSINK | RIDEV_DEVNOTIFY, window_};
		if (!RegisterRawInputDevices(&device, 1, sizeof(device))) {
			return std::unexpected(Failure::ObservationInterrupted);
		}
		listening_ = true;
		return {};
	}

	void Arm() {
		prompt_ = GetTickCount();
	}

	void StopListening() {
		if (!listening_) {
			return;
		}
		const RAWINPUTDEVICE remove {1, 6, RIDEV_REMOVE, nullptr};
		if (!KeyboardAvailable(window_) || !RegisterRawInputDevices(&remove, 1, sizeof(remove))) {
			session.Interrupt();
			return;
		}
		listening_ = false;
	}

	void Pause() {
		if (MsgWaitForMultipleObjectsEx(0, nullptr, 20, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED) {
			session.Interrupt();
			return;
		}
		MSG message {};
		for (int i = 0; i < 64 && PeekMessageW(&message, window_, 0, 0, PM_REMOVE); ++i) {
			if (message.message == WM_QUIT) {
				session.Interrupt();
				PostQuitMessage(static_cast<int>(message.wParam));
				break;
			}
			if (message.message == WM_INPUT_DEVICE_CHANGE && listening_ && message.wParam == GIDC_REMOVAL) {
				session.Interrupt();
			}
			if (message.message == WM_INPUT && listening_ && !keyboard.Done() &&
				detail::AfterPrompt(prompt_, message.time) && !session.Interrupted()) {
				Consume(reinterpret_cast<HRAWINPUT>(message.lParam));
			}
			DispatchMessageW(&message);
		}
	}

	detail::Session session;
	detail::Keyboard keyboard;

private:
	static LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
		if (message == WM_NCCREATE) {
			const auto creation = reinterpret_cast<const CREATESTRUCTW *>(lParam);
			SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
		}
		if (message == WM_WTSSESSION_CHANGE) {
			const auto self = reinterpret_cast<Desktop *>(GetWindowLongPtrW(window, GWLP_USERDATA));
			if (self && wParam == WTS_SESSION_LOCK) {
				self->session.Lock(static_cast<DWORD>(lParam));
			} else if (self && wParam == WTS_SESSION_UNLOCK) {
				self->session.Unlock(static_cast<DWORD>(lParam));
			}
			return 0;
		}
		return DefWindowProcW(window, message, wParam, lParam);
	}

	void Consume(HRAWINPUT input) {
		RAWINPUT packet {};
		UINT size = sizeof(packet);
		const auto read = GetRawInputData(input, RID_INPUT, &packet, &size, sizeof(RAWINPUTHEADER));
		if (read > sizeof(packet) || read < sizeof(RAWINPUTHEADER) + sizeof(RAWKEYBOARD) ||
			packet.header.dwSize != read || packet.header.dwType != RIM_TYPEKEYBOARD) {
			session.Interrupt();
			return;
		}
		const auto key = Classify(packet.data.keyboard);
		const auto device = reinterpret_cast<std::uintptr_t>(packet.header.hDevice);
		if (packet.data.keyboard.Flags & RI_KEY_BREAK) {
			keyboard.Release(key, device);
		} else {
			keyboard.Press(key, device);
		}
	}

	HWND window_ {};
	bool registered_ {};
	bool subscribed_ {};
	bool listening_ {};
	DWORD prompt_ {};
	const bool recovery_;
	const std::uint32_t token_ = std::random_device {}() % 0x7fff'fffeu + 1;
};
} // namespace

std::expected<FocusedSnapshot, Failure> ReadFocusedSnapshot() {
	const auto focus = ReadFocus();
	if (!focus) {
		return std::unexpected(focus.error());
	}
	GUITHREADINFO state {sizeof(GUITHREADINFO)};
	if (!GetGUIThreadInfo(focus->thread, &state) || reinterpret_cast<std::uintptr_t>(state.hwndFocus) != focus->edit) {
		return std::unexpected(Failure::FocusChanged);
	}
	const auto layout = reinterpret_cast<std::uintptr_t>(GetKeyboardLayout(focus->thread));
	const auto confirmed = ReadFocus();
	if (!confirmed || !confirmed->Matches(focus->Select())) {
		return std::unexpected(Failure::FocusChanged);
	}
	const DWORD menuFlags = GUI_INMENUMODE | GUI_SYSTEMMENUMODE | GUI_POPUPMENUMODE;
	return FocusedSnapshot {{focus->process, focus->thread, static_cast<std::uint32_t>(layout),
		state.hwndCaret != nullptr, (state.flags & menuFlags) != 0, state.hwndMenuOwner != nullptr},
		focus->Select()};
}

std::expected<Snapshot, Failure> ReadSnapshot() {
	const auto result = ReadFocusedSnapshot();
	if (!result) {
		return std::unexpected(result.error());
	}
	return result->snapshot;
}

std::expected<Target, Failure> SelectTarget(const Selection &selection, const Cancelled &cancelled) {
	const auto limit = Desktop::Now() + 10s;
	auto reason = Failure::TargetUnavailable;
	while (!cancelled()) {
		const auto focus = ReadFocus();
		if (focus && Requested(selection, *focus)) {
			return focus->Select();
		}
		if (!focus && focus.error() == Failure::ProtectedInput) {
			reason = focus.error();
		}
		if (Desktop::Now() >= limit) {
			return std::unexpected(reason);
		}
		Sleep(50);
	}
	return std::unexpected(Failure::Cancelled);
}

static std::expected<Observation, Failure> ObserveInteraction(detail::Interaction mode,
	const Target &target, const Options &options, const Prompts &prompts, const Cancelled &cancelled) {
	static std::mutex registration;
	std::unique_lock lock {registration, std::try_to_lock};
	if (!lock) {
		return std::unexpected(Failure::RegistrationConflict);
	}
	DWORD id {};
	if (!ProcessIdToSessionId(GetCurrentProcessId(), &id)) {
		return std::unexpected(Failure::ObservationInterrupted);
	}
	Desktop desktop {id, options.locked, options.tip == TipRequest::Recovery};
	if (!desktop.Start()) {
		return std::unexpected(Failure::ObservationInterrupted);
	}
	using enum detail::Interaction;
	switch (mode) {
	case Toggle: {
		auto result = detail::RunTrial<Toggle>(desktop, target, options, prompts, cancelled);
		if (result) {
			desktop.AttachProbe(*result);
		}
		return result;
	}
	case Visual: return detail::RunTrial<Visual>(desktop, target, options, prompts, cancelled);
	case Taskbar: return detail::RunTrial<Taskbar>(desktop, target, options, prompts, cancelled);
	}
	return std::unexpected(Failure::ObservationInterrupted);
}

std::expected<Observation, Failure> ObserveToggle(
	const Target &target, const Options &options, const Prompts &prompts, const Cancelled &cancelled) {
	return ObserveInteraction(detail::Interaction::Toggle, target, options, prompts, cancelled);
}
} // namespace mozkey::observation

namespace mozkey::buttons {
std::expected<observation::Observation, observation::Failure> Observe(
	Operation operation, const observation::Target& target, const observation::Options& options,
	const observation::Prompts& prompts, const observation::Cancelled& cancelled) {
	using observation::detail::Interaction;
	const auto mode = operation == Operation::ObserveX ? Interaction::Visual : Interaction::Taskbar;
	return observation::ObserveInteraction(mode, target, options, prompts, cancelled);
}
} // namespace mozkey::buttons
