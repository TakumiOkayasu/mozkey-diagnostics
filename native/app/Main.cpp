#include "Completion.hpp"
#include "Options.hpp"
#include "Resource.h"
#include "../protection/Protection.hpp"
#include "../analysis/Analysis.hpp"
#include "../manual/Manual.hpp"
#include "../../resident/EtwBroker.hpp"
#include "../../resident/Tray.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>

#include <atomic>
#include <cstdio>
#include <stdexcept>
#include <thread>

namespace {
namespace fs = std::filesystem;
using namespace mozkey;
using namespace mozkey::observation;

constexpr auto kName = L"Mozkey 診断 (検証版)";
constexpr UINT kProgress = WM_APP + 1;
constexpr UINT kDone = WM_APP + 2;

std::wstring UniqueName() {
	GUID guid {};
	wchar_t id[40] {};
	if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, id, 40)) {
		throw std::runtime_error("No capture id");
	}
	return std::wstring {L"Mozkey-"} + id;
}

INT_PTR CALLBACK Choose(HWND dialog, UINT message, WPARAM command, LPARAM param) {
	if (message == WM_INITDIALOG) {
		SetWindowLongPtrW(dialog, DWLP_USER, param);
		if (param && reinterpret_cast<app::Options *>(param)->observation.locked) {
			CheckDlgButton(dialog, IDC_LOCK, BST_CHECKED);
		}
		return TRUE;
	}
	if (message == WM_COMMAND && HIWORD(command) == BN_CLICKED) {
		const auto id = LOWORD(command);
		if (id == IDOK) {
			const auto options = reinterpret_cast<app::Options *>(GetWindowLongPtrW(dialog, DWLP_USER));
			if (!options) {
				return FALSE;
			}
			options->encrypt = IsDlgButtonChecked(dialog, IDC_ENCRYPT) == BST_CHECKED;
			options->observation.locked = IsDlgButtonChecked(dialog, IDC_LOCK) == BST_CHECKED;
		} else if (id != IDCANCEL && (id < IDC_STUCK || id > IDC_UNSURE)) {
			return FALSE;
		}
		EndDialog(dialog, id);
		return TRUE;
	}
	return FALSE;
}

std::optional<diagnosis::Answer> Ask() {
	using enum diagnosis::Answer;
	switch (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_ANSWER), nullptr, Choose, 0)) {
	case IDC_STUCK: return Stuck;
	case IDC_SWITCHED: return Switched;
	case IDC_X: return ImeX;
	case IDC_OTHER: return Other;
	case IDC_UNSURE: return Unanswered;
	case -1: throw std::runtime_error("Cannot open answer dialog");
	default: return {};
	}
}

class Recording {
	std::unique_ptr<resident::EtwBroker> broker_;
	fs::path trace_;
	bool owned_ {};
	bool copied_ {};
	bool loss_ {};

public:
	explicit Recording(fs::path file) : trace_ {std::move(file)} {}
	bool Start() {
		if (resident::EtwBroker::Launch(broker_)) {
			return false;
		}
		const auto started = broker_->Start();
		owned_ = started.stop_required;
		return !started.transport_status && !started.trace.ExitStatus() && owned_;
	}

	bool Stop() {
		if (!owned_) {
			return true;
		}
		const auto result = broker_->Stop();
		if (result.transport_status || !result.trace.Stopped()) {
			return false;
		}
		owned_ = false;
		loss_ = result.trace.status || result.trace.events_lost || result.trace.log_buffers_lost;
		return true;
	}

	bool Copy() {
		copied_ = broker_->CopyTrace(trace_) == 0;
		return copied_;
	}

	bool Decode(diagnosis::Interval &interval) {
		const auto end = trace::ReadTrace(trace_, [] {}, [&](const auto &event) { interval.Visit(event); });
		std::error_code error;
		fs::remove(trace_, error);
		copied_ = bool(error);
		broker_.reset();
		return end && !loss_ && !end->events_lost && !end->buffers_lost;
	}

	~Recording() {
		if (owned_) {
			Stop();
		}
		if (copied_) {
			std::error_code error;
			fs::remove(trace_, error);
			if (error) {
				MessageBoxW(nullptr, L"一時 ETL を削除できません。共有しないでください。", kName, MB_ICONWARNING);
			}
		}
	}
};

struct Window {
	std::atomic_bool cancelled {};
	std::atomic_bool done {};
	std::jthread worker;
	std::expected<Observation, Failure> result {std::unexpected(Failure::Cancelled)};
	const app::Options &options;

	explicit Window(const app::Options &input) : options {input} {}

	void Start(HWND dialog) {
		worker = std::jthread([this, dialog] {
			try {
				const Cancelled stop = [this] { return cancelled.load(); };
				const auto target = SelectTarget(options.selection, stop);
				if (target) {
					const Prompts prompts {
						[dialog] { PostMessageW(dialog, kProgress, 1, 0); },
						[dialog] { PostMessageW(dialog, kProgress, 2, 0); },
						[dialog] { PostMessageW(dialog, kProgress, 3, 0); }
					};
					result = ObserveToggle(*target, options.observation, prompts, stop);
				} else {
					result = std::unexpected(target.error());
				}
			} catch (...) {
				result = std::unexpected(Failure::ObservationInterrupted);
			}
			done = true;
			PostMessageW(dialog, kDone, 0, 0);
		});
	}
};

INT_PTR CALLBACK Progress(HWND dialog, UINT message, WPARAM command, LPARAM param) {
	auto state = reinterpret_cast<Window *>(GetWindowLongPtrW(dialog, DWLP_USER));
	if (message == WM_INITDIALOG) {
		SetWindowLongPtrW(dialog, DWLP_USER, param);
		SetWindowPos(dialog, HWND_TOPMOST, 12, 12, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
		SetDlgItemTextW(dialog, IDC_HINT, L"10 秒以内にメモ帳の空欄に移動し、IME を A にしてください。");
		try {
			if (!SetTimer(dialog, 1, 250, nullptr)) {
				EndDialog(dialog, -1);
				return TRUE;
			}
			reinterpret_cast<Window *>(param)->Start(dialog);
		} catch (...) {
			EndDialog(dialog, -1);
		}
		return TRUE;
	}
	if (!state) {
		return FALSE;
	}
	if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(command) == IDCANCEL)) {
		state->cancelled = true;
		SetDlgItemTextW(dialog, IDC_HINT, L"記録を終了しています。");
		return TRUE;
	}
	if (message == kProgress && !state->cancelled) {
		constexpr const wchar_t *instructions[] {
			L"", L"Win + L でロックし、解除してください。",
			L"元の入力欄に戻ってください。",
			L"10 秒以内に切り替えを1回だけ試し、次の画面まで入力欄を移動しないでください。"
		};
		if (command < std::size(instructions)) {
			SetDlgItemTextW(dialog, IDC_HINT, instructions[command]);
		}
		return TRUE;
	}
	if ((message == kDone || message == WM_TIMER) && state->done && state->worker.joinable()) {
		KillTimer(dialog, 1);
		state->worker.join();
		EndDialog(dialog, state->cancelled ? IDCANCEL : IDOK);
		return TRUE;
	}
	return FALSE;
}

bool Retry(app::Retry stage) {
	const wchar_t *prompt = L"保存できません。観測済みの内容で保存だけを再試行しますか？";
	if (stage == app::Retry::Stop) {
		prompt = L"ETW の停止を再試行しますか？";
	} else if (stage == app::Retry::Copy) {
		prompt = L"ETL のコピーを再試行しますか？ いいえを選ぶと観測できた範囲だけを保存します。";
	}
	return MessageBoxW(nullptr, prompt, kName, MB_YESNO | MB_ICONWARNING) == IDYES;
}

int Diagnose(app::Options options, const fs::path &root) {
	const auto instance = GetModuleHandleW(nullptr);
	if (options.interactive && DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_START), nullptr, Choose,
		reinterpret_cast<LPARAM>(&options)) != IDOK) {
		return 2;
	}
	Recording recording {fs::temp_directory_path() / (UniqueName() + L".etl")};
	if (!recording.Start()) {
		MessageBoxW(nullptr, L"ETW を開始できません。管理者の承認と実行場所を確認してください。", kName, MB_ICONERROR);
		return 1;
	}
	Window window {options};
	const auto action = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_OBSERVE), nullptr, Progress,
		reinterpret_cast<LPARAM>(&window));
	if (action != IDOK) {
		window.cancelled = true;
		if (window.worker.joinable()) {
			window.worker.join();
		}
		return action == IDCANCEL ? 2 : 1;
	}
	if (!window.result) {
		recording.Stop();
		const auto reason = window.result.error();
		const auto error = reason == Failure::TipNoReply ? L"診断版から応答がないため操作を中止しました。" :
			L"同じ入力欄での操作を確認できません。メモ帳の空欄で再試行してください。";
		MessageBoxW(nullptr, error, kName, MB_ICONWARNING);
		return 1;
	}
	fs::path saved;
	bool cancelled {};
	auto save = [&](const archive::Entries &entries) {
		std::optional<std::string> password;
		fs::path path;
		bool created {};
		try {
			if (options.encrypt) {
				password = protection::Prompt();
				if (!password) {
					cancelled = true;
					return false;
				}
			}
			fs::create_directories(root);
			path = root / UniqueName();
			if (!fs::create_directory(path)) {
				throw std::runtime_error("Output already exists");
			}
			created = true;
			saved = path / "diagnostics.zip";
			if (password) {
				archive::SaveEncrypted(saved, entries, *password);
				SecureZeroMemory(password->data(), password->size());
			} else {
				archive::Save(saved, entries);
			}
			return true;
		} catch (...) {
			if (created) {
				std::error_code ignored;
				fs::remove(path, ignored);
			}
			if (password) {
				SecureZeroMemory(password->data(), password->size());
			}
			return false;
		}
	};
	auto retry = [&](app::Retry stage) { return !cancelled && Retry(stage); };
	const auto ask = [&] {
		const auto answer = Ask();
		cancelled = !answer;
		return answer;
	};
	if (!app::Complete(*window.result, ask, recording, retry, save)) {
		return cancelled ? 2 : 1;
	}
	std::wprintf(L"%ls\n", saved.c_str());
	MessageBoxW(nullptr, saved.c_str(), L"診断 ZIP を保存しました", MB_OK);
	return 0;
}
} // namespace

int wmain(int argc, wchar_t **argv) try {
	if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)) {
		return 1;
	}
	if (argc == 4 && std::wstring_view {argv[1]} == L"--etw-worker") {
		return resident::RunEtwBroker(argv[2], argv[3]);
	}
	std::vector<std::wstring_view> args(argv + 1, argv + argc);
	if (args.size() == 1 && args.front() == L"--tray") {
		return RunMonitor({});
	}
	if (args.size() == 2 && args.front() == L"-ProtectZip") {
		return protection::ProtectZip(fs::path {args.back()});
	}
	if (args.size() == 1 && args.front() == L"--self-test") {
		return FindResourceW(nullptr, MAKEINTRESOURCEW(IDD_START), MAKEINTRESOURCEW(5)) &&
			FindResourceW(nullptr, MAKEINTRESOURCEW(IDD_OBSERVE), MAKEINTRESOURCEW(5)) &&
			FindResourceW(nullptr, MAKEINTRESOURCEW(IDD_ANSWER), MAKEINTRESOURCEW(5)) ? 0 : 1;
	}
	if (args.size() >= 2 && args[0] == L"-Action" && args[1] == L"Compare") {
		return analysis::Run(args);
	}
	if (!args.empty() && args[0] == L"-AnalyzeZip") {
		return analysis::Run(args);
	}
	const auto root = fs::current_path() / "captures";
	if (args.size() >= 2 && args[0] == L"-Action" && args[1] != L"Diagnose") {
		return manual::Run(args, root);
	}
	const auto options = app::Parse(args);
	if (!options) {
		std::fputs("Unsupported arguments. Use -Action Diagnose -Symptom A or -ProtectZip FILE.\n", stderr);
		return 2;
	}
	return Diagnose(*options, root);
} catch (const std::exception &) {
	std::fputs("Native diagnostics failed.\n", stderr);
	return 1;
}
