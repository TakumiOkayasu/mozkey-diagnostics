#include "Files.hpp"
#include "Manual.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <iostream>
#include <random>
#include <stdexcept>

namespace mozkey::manual {
namespace {
using namespace detail;

std::atomic_bool cancelled {};

BOOL WINAPI Interrupt(DWORD reason) {
	if (reason != CTRL_C_EVENT && reason != CTRL_BREAK_EVENT) {
		return FALSE;
	}
	cancelled = true;
	return TRUE;
}

class Console {
public:
	Console() {
		cancelled = false;
		if (!SetConsoleCtrlHandler(Interrupt, TRUE)) {
			throw std::runtime_error("Console unavailable");
		}
	}
	~Console() { SetConsoleCtrlHandler(Interrupt, FALSE); }
	Console(const Console &) = delete;
	Console &operator=(const Console &) = delete;
};

struct Keyboard {
	bool Register(int number) {
		constexpr UINT modifiers = MOD_NOREPEAT | MOD_CONTROL | MOD_SHIFT;
		return RegisterHotKey(nullptr, number, modifiers, static_cast<UINT>(VK_F1 + number - 1)) != FALSE;
	}
	bool Unregister(int number) {
		return UnregisterHotKey(nullptr, number) != FALSE;
	}
};

std::chrono::milliseconds ActiveTime() {
	ULONGLONG ticks {};
	if (!QueryUnbiasedInterruptTime(&ticks)) {
		throw std::runtime_error("Active clock unavailable");
	}
	return std::chrono::milliseconds {static_cast<std::int64_t>(ticks / 10000)};
}

archive::Entry Capture(const Request &request) {
	const auto marked = Clock::now();
	const auto deadline = ActiveTime() + request.delay;
	while (!cancelled && ActiveTime() < deadline) {
		Sleep(50);
	}
	if (cancelled) {
		throw std::runtime_error("Cancelled");
	}
	const auto state = observation::ReadSnapshot();
	std::optional<observation::Snapshot> snapshot;
	if (state) {
		snapshot = *state;
	} else {
		std::wcerr << L"入力欄の安全性やフォーカスを確認できないため、操作結果だけを保存します。\n";
	}
	return Mark(request, marked, Clock::now(), snapshot, std::random_device {}());
}

void Wait(const fs::path &folder, Request request) {
	const auto start = ActiveTime();
	if (request.action == Action::Watch) {
		std::wcout << L"Ctrl+Shift+F9 で症状を記録して終了、Ctrl+Shift+F11 で記録せず終了します。\n";
	} else if (request.action == Action::WatchImeX) {
		std::wcout << L"Ctrl+Shift+F8 で X なし、F9 で X ありを記録し、Ctrl+Shift+F11 で終了します。\n";
	} else {
		std::wcout << L"別の端末で -Action Mark で記録、-Action Stop で停止できます。\n";
	}
	request.delay = std::chrono::seconds {0};
	while (!cancelled && !StopRequested(folder)) {
		if (request.minutes.count() && ActiveTime() - start >= request.minutes) {
			break;
		}
		if (request.action == Action::Record) {
			Sleep(100);
			continue;
		}
		const auto wait = MsgWaitForMultipleObjectsEx(0, nullptr, 100, QS_HOTKEY, MWMO_INPUTAVAILABLE);
		if (wait == WAIT_FAILED) {
			throw std::runtime_error("Hotkey wait failed");
		}
		MSG message {};
		if (!PeekMessageW(&message, nullptr, WM_HOTKEY, WM_HOTKEY, PM_REMOVE)) {
			continue;
		}
		if (message.message == WM_QUIT) {
			PostQuitMessage(static_cast<int>(message.wParam));
			break;
		}
		if (message.wParam == 11) {
			break;
		}
		const bool watch = request.action == Action::Watch;
		if (message.wParam == 9) {
			request.step = watch ? "symptom-observed" : "ime-x-present";
		} else if (!watch && message.wParam == 8) {
			request.step = "ime-x-absent";
		} else {
			continue;
		}
		Append(folder, Capture(request));
		MessageBeep(MB_OK);
		if (watch) {
			break;
		}
	}
}

int Execute(const detail::Request &request, const fs::path &root) {
	if (request.action == Action::Status || request.action == Action::Stop) {
		Inspect(root, request.action);
		return 0;
	}
	Console console;
	if (request.action == Action::Snapshot) {
		SaveSnapshot(root, Capture(request), request.encrypt);
		return 0;
	}
	if (request.action == Action::Mark) {
		const auto folder = Active(root);
		Append(folder, Capture(request));
		std::wcout << folder.native() << L'\n';
		return 0;
	}
	Keyboard keyboard;
	Hotkeys hold {keyboard};
	if (request.action != Action::Record && !hold.Register(request.action)) {
		std::wcerr << L"必要なショートカットを登録できません。別のアプリでの使用状況を確認してください。\n";
		return 1;
	}
	Record(root, request, [&](const fs::path &folder) {
		Wait(folder, request);
		if (!hold.Release()) {
			throw std::runtime_error("Hotkey release failed");
		}
	});
	return 0;
}
} // namespace

int Run(std::span<const std::wstring_view> args, const std::filesystem::path &captures) {
	try {
		const auto request = detail::Parse(args);
		if (!request) {
			std::wcerr << L"この引数には対応していません。Watch、WatchImeX、Record は -SnapshotsOnly または -RequireEtw の一方を指定してください。\n";
			return 2;
		}
		return Execute(*request, std::filesystem::absolute(captures).lexically_normal());
	} catch (const std::exception &) {
		std::wcerr << L"処理を完了できませんでした。記録を中断した場合は -Action Status で状態を確認してください。\n";
		return 1;
	}
}

} // namespace mozkey::manual
