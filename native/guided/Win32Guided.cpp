#include "Workflow.hpp"
#include "../manual/Files.hpp"
#include "Win32Keys.hpp"

#include <atomic>
#include <format>
#include <iostream>
#include <random>
#include <stdexcept>

namespace mozkey::guided {
namespace {
using namespace detail;
namespace fs = std::filesystem;

std::atomic_bool interrupted {};

BOOL WINAPI Cancel(DWORD event) {
	if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) {
		return FALSE;
	}
	interrupted = true;
	return TRUE;
}

class InterruptHandler {
public:
	InterruptHandler() {
		interrupted = false;
		if (!SetConsoleCtrlHandler(Cancel, TRUE)) {
			throw std::runtime_error("Console unavailable");
		}
	}
	~InterruptHandler() { SetConsoleCtrlHandler(Cancel, FALSE); }
	InterruptHandler(const InterruptHandler &) = delete;
	InterruptHandler &operator=(const InterruptHandler &) = delete;
};

void Prompt(std::wstring_view message) {
	DWORD written {};
	if (!WriteConsoleW(GetStdHandle(STD_OUTPUT_HANDLE), message.data(), static_cast<DWORD>(message.size()), &written, nullptr)) {
		std::wcout << message << std::flush;
	}
}

std::chrono::milliseconds ActiveTime() {
	ULONGLONG ticks {};
	if (!QueryUnbiasedInterruptTime(&ticks)) {
		throw std::runtime_error("Clock unavailable");
	}
	return std::chrono::milliseconds {static_cast<std::int64_t>(ticks / 10000)};
}

class Dialog {
public:
	Dialog(const fs::path &folder, const Plan &plan, HANDLE input)
		: folder_ {folder}, plan_ {plan}, input_ {input}, deadline_ {ActiveTime() + plan.recording.minutes} {}

	wchar_t Ask(Question question) const {
		switch (question) {
		case Question::Select:
			Prompt(L"対象の入力欄で左 Alt+バッククォートと IME ボタンの左右クリックを試して戻ってください。\n"
				L"[B] ロック前  [S] 解除後の同じ欄  [N] 新しいメモ帳  [Q] 終了\n");
			break;
		case Question::Alt: Prompt(L"左 Alt+バッククォートで入力モードが切り替わりましたか? "); break;
		case Question::Left: Prompt(L"IME ボタンの左クリックで入力モードが切り替わりましたか? "); break;
		case Question::Right: Prompt(L"IME ボタンの右クリックでメニューが開きましたか? "); break;
		default: throw std::invalid_argument("Unknown question");
		}
		if (question != Question::Select) {
			Prompt(L"[Y] はい  [N] いいえ  [U] 未確認  [Q] 終了\n");
		}
		while (Active()) {
			const auto status = WaitForSingleObject(input_, 100);
			if (status == WAIT_TIMEOUT) {
				continue;
			}
			INPUT_RECORD record {};
			DWORD count {};
			if (status != WAIT_OBJECT_0 || !ReadConsoleInputW(input_, &record, 1, &count) || count != 1) {
				throw std::runtime_error("Console input failed");
			}
			if (record.EventType == KEY_EVENT && record.Event.KeyEvent.bKeyDown && record.Event.KeyEvent.uChar.UnicodeChar) {
				return record.Event.KeyEvent.uChar.UnicodeChar;
			}
		}
		return 0;
	}

	bool Wait() const {
		const auto delay = plan_.recording.delay;
		if (delay.count()) {
			Prompt(std::format(L"対象の入力欄に戻ってください。{} 秒後に状態を記録します。\n", delay.count()));
		}
		const auto due = ActiveTime() + delay;
		while (Active() && ActiveTime() < due) {
			Sleep(50);
		}
		return Active();
	}

	int Hotkey() const {
		while (Active()) {
			if (MsgWaitForMultipleObjectsEx(0, nullptr, 100, QS_HOTKEY, MWMO_INPUTAVAILABLE) == WAIT_FAILED) {
				throw std::runtime_error("Hotkey wait failed");
			}
			MSG message {};
			if (!PeekMessageW(&message, nullptr, WM_HOTKEY, WM_HOTKEY, PM_REMOVE)) {
				continue;
			}
			if (message.message == WM_QUIT) {
				PostQuitMessage(static_cast<int>(message.wParam));
				return 0;
			}
			if (message.wParam >= 8 && message.wParam <= 11 &&
				HIWORD(message.lParam) == VK_F1 + message.wParam - 1 &&
				(LOWORD(message.lParam) & ~MOD_NOREPEAT) == (MOD_CONTROL | MOD_SHIFT)) {
				return static_cast<int>(message.wParam);
			}
		}
		return 0;
	}

	bool Save(Answer answer) const {
		const auto marked = Clock::now();
		std::optional<observation::Snapshot> snapshot;
		if (answer.SnapshotRequested()) {
			const auto read = observation::ReadSnapshot();
			if (read) {
				snapshot = *read;
			} else {
				Prompt(L"入力欄を確認できません。操作結果だけを保存します。\n");
			}
		}
		if (!Active()) {
			return false;
		}
		manual::detail::Append(folder_, Evidence(answer, marked, Clock::now(), snapshot, std::random_device {}()));
		if (plan_.focusSafe) {
			Prompt(L"記録しました。\n");
			MessageBeep(MB_OK);
		}
		return true;
	}

	void MissingResult() const {
		Prompt(L"ロック解除後の結果は記録されていません。取れた記録を保存します。\n");
	}

private:
	bool Active() const {
		return !interrupted && ActiveTime() < deadline_ && !manual::detail::StopRequested(folder_);
	}

	const fs::path &folder_;
	const Plan &plan_;
	HANDLE input_;
	std::chrono::milliseconds deadline_;
};

Exit Execute(const Plan &plan, const fs::path &captures) {
	const auto input = GetStdHandle(STD_INPUT_HANDLE);
	DWORD mode {};
	if (!plan.focusSafe && !GetConsoleMode(input, &mode)) {
		return Exit::ConsoleRequired;
	}
	InterruptHandler handler;
	Keyboard keys;
	Shortcuts hold {keys};
	if (plan.focusSafe) {
		const auto result = hold.Install();
		if (result != Exit::Success) {
			return result;
		}
	}
	try {
		manual::detail::Record(fs::absolute(captures).lexically_normal(), plan.recording, [&](const fs::path &folder) {
			Dialog dialog {folder, plan, input};
			if (plan.focusSafe) {
				Prompt(L"空の入力欄で Ctrl+Shift+F8 を押し、ロック前の状態を記録してください。\n"
					L"解除後は同じ欄で左 Alt+バッククォート、IME ボタンの左クリック、ホバー、右クリックを試してください。\n"
					L"Ctrl+Shift+F9 で4つの症状がそろった、Ctrl+Shift+F10 でそろわなかった、Ctrl+Shift+F11 で保存します。\n");
				FocusSafe(dialog);
				hold.Release();
			} else {
				Interview(dialog);
			}
		});
	} catch (const std::exception &) {
		return hold.Release() == Exit::Success ? Exit::Failed : Exit::ReleaseFailed;
	}
	return hold.Release();
}

void Describe(Exit result) {
	switch (result) {
	case Exit::Success: break;
	case Exit::InvalidArguments: Prompt(L"Guided または Record -FocusSafe の引数を確認してください。\n"); break;
	case Exit::Unsupported: Prompt(L"この記録方法は未対応です。記録を開始しませんでした。\n"); break;
	case Exit::ConsoleRequired: Prompt(L"Guided はキー入力できる端末で実行してください。\n"); break;
	case Exit::Conflict: Prompt(L"Ctrl+Shift+F8 から F11 を登録できません。他のアプリの設定を確認してください。\n"); break;
	case Exit::ReleaseFailed: Prompt(L"ショートカットを解除できませんでした。記録元のプロセスを終了してください。\n"); break;
	case Exit::Failed: Prompt(L"記録を完了できません。-Action Status で状態を確認してください。\n"); break;
	}
}
} // namespace

int Run(std::span<const std::wstring_view> args, const std::filesystem::path &captures) {
	try {
		const auto plan = detail::Parse(args);
		const auto result = plan ? Execute(*plan, captures) : plan.error();
		Describe(result);
		return static_cast<int>(result);
	} catch (const std::exception &) {
		return static_cast<int>(Exit::Failed);
	}
}

} // namespace mozkey::guided
