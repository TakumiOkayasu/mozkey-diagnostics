#include "GuiWorker.hpp"
#include "Resource.h"
#include "Tray.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <array>
#include <condition_variable>
#include <format>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>

namespace resident {
namespace {
constexpr UINT kDiagnosisUpdate = WM_APP + 1;
constexpr UINT kDiagnosisFinished = WM_APP + 2;

constexpr auto kSettings = std::to_array({
	IDC_GUI_MODE_LABEL, IDC_GUI_MODE, IDC_GUI_SYMPTOMS_LABEL, IDC_GUI_SYMPTOM_TOGGLE, IDC_GUI_SYMPTOM_X,
	IDC_GUI_SYMPTOM_BUTTON, IDC_GUI_KEYBOARD_LABEL, IDC_GUI_KEYBOARD, IDC_GUI_LAYOUT_LABEL, IDC_GUI_LAYOUT,
	IDC_GUI_TARGET_LABEL, IDC_GUI_TARGET, IDC_GUI_ENCRYPT,
});

struct Choice {
	const wchar_t *label;
	const wchar_t *value;
};

constexpr auto kKeyboard = std::to_array<Choice>({{L"内蔵", L"Internal"}, {L"外付け", L"External"}, {L"不明", L"Unknown"}});
constexpr auto kLayout = std::to_array<Choice>({{L"US", L"US"}, {L"JIS", L"JIS"}, {L"不明", L"Unknown"}});
constexpr auto kTarget = std::to_array<Choice>({{L"この画面の入力欄", L"Internal"}, {L"別のアプリ", L"External"}});

bool NormalIntegrity() {
	HANDLE token {};
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
		return false;
	}
	TOKEN_ELEVATION elevation {};
	DWORD size {};
	const bool read = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size) != FALSE;
	CloseHandle(token);
	return read && !elevation.TokenIsElevated;
}

std::filesystem::path TrayFolder() {
	PWSTR local {};
	if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) {
		return {};
	}
	const std::filesystem::path folder = std::filesystem::path(local) / L"MozkeyDiagnostics";
	CoTaskMemFree(local);
	std::error_code error;
	return std::filesystem::is_directory(folder, error) ? folder : std::filesystem::path {};
}

struct Dialog {
	HWND window {};
	std::thread worker;
	std::atomic_bool cancelled {};
	std::mutex reply_mutex;
	std::condition_variable reply_ready;
	std::optional<std::wstring> reply;
	std::filesystem::path output;
	std::wstring prompt_kind;
	std::vector<Choice> answers;
	DiagnosisOptions options;
	bool tray {};

	void Text(int id, const wchar_t *text) const { SetDlgItemTextW(window, id, text); }

	void Show(bool visible, std::initializer_list<int> items) const {
		for (const int id : items) {
			ShowWindow(GetDlgItem(window, id), visible ? SW_SHOWNA : SW_HIDE);
		}
	}

	void SetChoices(int id, const auto &choices, int selection) const {
		SendDlgItemMessageW(window, id, CB_RESETCONTENT, 0, 0);
		for (const auto &choice : choices) {
			SendDlgItemMessageW(window, id, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(choice.label));
		}
		SendDlgItemMessageW(window, id, CB_SETCURSEL, selection, 0);
	}

	std::size_t Selection(int id) const {
		const auto selected = SendDlgItemMessageW(window, id, CB_GETCURSEL, 0, 0);
		return selected == CB_ERR ? 0 : static_cast<std::size_t>(selected);
	}

	void Default(int id) const { SendMessageW(window, DM_SETDEFID, id, 0); }
	bool Checked(int id) const { return IsDlgButtonChecked(window, id) == BST_CHECKED; }

	void Initialize() {
		constexpr auto modes = std::to_array<Choice>({{L"今すぐ試す", L""}, {L"症状が出るまで待つ", L""}});
		SetChoices(IDC_GUI_MODE, modes, 0);
		SetChoices(IDC_GUI_KEYBOARD, kKeyboard, 2);
		SetChoices(IDC_GUI_LAYOUT, kLayout, 2);
		SetChoices(IDC_GUI_TARGET, kTarget, 0);
		SetChoices(IDC_GUI_METHOD, kLayout, 2);
		for (const auto id : {IDC_GUI_PASSWORD, IDC_GUI_PASSWORD_CONFIRM}) {
			SendDlgItemMessageW(window, id, EM_SETLIMITTEXT, 256, 0);
		}
		Text(IDCANCEL, L"閉じる");
		UpdateMode();
	}

	void UpdateMode() {
		const bool immediate = Selection(IDC_GUI_MODE) == 0;
		Show(immediate, {IDC_GUI_TARGET_LABEL, IDC_GUI_TARGET, IDC_GUI_ENCRYPT});
		EnableWindow(GetDlgItem(window, IDC_GUI_SYMPTOM_BUTTON), immediate);
		if (!immediate) {
			CheckDlgButton(window, IDC_GUI_SYMPTOM_BUTTON, BST_UNCHECKED);
		}
		Text(IDC_GUI_PROMPT, immediate
			? L"症状を選び、診断を開始してください。ロックなしとロック解除後を、同じ空の入力欄で比べます。"
			: L"アプリをまたいで状態と切り替え候補を観測します。Ctrl+Shift+F8 (×)、F9 (A)、F10 (あ) で記録し、F11 で保存して終了します。");
		Text(IDC_GUI_STATUS, immediate ? L"" : L"IME ボタンの比較には「今すぐ試す」を選んでください。印がない場合は ZIP を作りません。");
	}

	std::wstring Exchange(DiagnosisUpdate update) {
		const bool wait = update.needs_reply;
		auto payload = std::make_unique<DiagnosisUpdate>(std::move(update));
		if (!PostMessageW(window, kDiagnosisUpdate, 0, reinterpret_cast<LPARAM>(payload.get()))) {
			return L"Cancel";
		}
		payload.release();
		if (!wait) {
			return {};
		}
		std::unique_lock lock(reply_mutex);
		reply_ready.wait(lock, [&] { return reply.has_value() || cancelled; });
		if (cancelled) {
			if (reply) {
				SecureZeroMemory(reply->data(), reply->size() * sizeof(wchar_t));
				reply.reset();
			}
			return L"Cancel";
		}
		auto result = std::move(*reply);
		reply.reset();
		return result;
	}

	void Begin() {
		if (worker.joinable()) {
			return;
		}
		tray = Selection(IDC_GUI_MODE) == 1;
		options.operations.clear();
		if (Checked(IDC_GUI_SYMPTOM_TOGGLE)) {
			options.operations.emplace_back(L"Toggle");
		}
		if (Checked(IDC_GUI_SYMPTOM_X)) {
			options.operations.emplace_back(L"ObserveX");
		}
		if (Checked(IDC_GUI_SYMPTOM_BUTTON)) {
			options.operations.insert(options.operations.end(), {L"ClickLeft", L"Hover", L"ClickRight"});
		}
		if (options.operations.empty()) {
			Text(IDC_GUI_STATUS, L"症状を 1 つ以上選んでください。");
			return;
		}
		const auto pwsh = tray ? std::filesystem::path() : FindInstalledPowerShell();
		if (!tray && pwsh.empty()) {
			Text(IDC_GUI_STATUS, L"今すぐ試すには PowerShell 7.5 以降 (x64) が必要です。通常版または Microsoft Store 版をインストールしてください。");
			return;
		}
		options.keyboard = kKeyboard[Selection(IDC_GUI_KEYBOARD)].value;
		options.layout = kLayout[Selection(IDC_GUI_LAYOUT)].value;
		options.target = kTarget[Selection(IDC_GUI_TARGET)].value;
		options.encrypt = !tray && Checked(IDC_GUI_ENCRYPT);
		options.edit_window = reinterpret_cast<std::uintptr_t>(GetDlgItem(window, IDC_GUI_INPUT));
		{
			const std::lock_guard lock(reply_mutex);
			cancelled = false;
			reply.reset();
		}
		output.clear();
		for (const int id : kSettings) {
			Show(false, {id});
		}
		Show(false, {IDC_GUI_BEGIN, IDC_GUI_OPEN_FOLDER});
		Text(IDCANCEL, L"中止");
		Text(IDC_GUI_STATUS, L"");
		Text(IDC_GUI_INPUT, L"");
		Text(IDC_GUI_PROMPT, tray
			? L"権限確認後に待機します。印は Ctrl+Shift+F8、F9、F10。保存して終えるには Ctrl+Shift+F11。"
			: L"保存先と PowerShell を確認しています。");
		Default(IDCANCEL);

		worker = std::thread([this, pwsh] {
			if (tray) {
				const int status = RunMonitor({}, &cancelled, {options.keyboard, options.layout});
				Exchange({{L"trayDone", std::to_wstring(status)}});
			} else {
				RunImmediateGui(pwsh, options, cancelled, [this](auto update) { return Exchange(std::move(update)); });
			}
			PostMessageW(window, kDiagnosisFinished, 0, 0);
		});
	}

	void HideReply() {
		Show(false, {IDC_GUI_READY, IDC_GUI_SKIP, IDC_GUI_ANSWER_LABEL, IDC_GUI_ANSWER,
			IDC_GUI_METHOD_LABEL, IDC_GUI_METHOD, IDC_GUI_PASSWORD_LABEL, IDC_GUI_PASSWORD,
			IDC_GUI_PASSWORD_CONFIRM_LABEL, IDC_GUI_PASSWORD_CONFIRM});
		prompt_kind.clear();
		Default(IDCANCEL);
	}

	void Ask(const std::wstring &kind, const wchar_t *ready, const wchar_t *skip = nullptr) {
		prompt_kind = kind;
		Text(IDC_GUI_READY, ready);
		Show(true, {IDC_GUI_READY});
		if (skip) {
			Text(IDC_GUI_SKIP, skip);
			Show(true, {IDC_GUI_SKIP});
		}
		Default(IDC_GUI_READY);
	}

	void SendReply(std::wstring value) {
		HideReply();
		{
			const std::lock_guard lock(reply_mutex);
			reply = std::move(value);
		}
		reply_ready.notify_one();
	}

	void Ready() {
		if (prompt_kind == L"Answer") {
			const auto method = kLayout[Selection(IDC_GUI_METHOD)].value;
			SendReply(std::format(L"Ready\t{}\t{}", answers[Selection(IDC_GUI_ANSWER)].value, method));
		} else if (prompt_kind == L"password") {
			std::array<wchar_t, 257> first {}, second {};
			const auto size = GetDlgItemTextW(window, IDC_GUI_PASSWORD, first.data(), static_cast<int>(first.size()));
			GetDlgItemTextW(window, IDC_GUI_PASSWORD_CONFIRM, second.data(), static_cast<int>(second.size()));
			const bool matches = size >= 12 && std::wstring_view(first.data()) == second.data();
			std::wstring pair;
			if (matches) {
				pair = std::format(L"{}\n{}", first.data(), second.data());
			}
			SecureZeroMemory(first.data(), sizeof(first));
			SecureZeroMemory(second.data(), sizeof(second));
			if (!matches) {
				Text(IDC_GUI_STATUS, L"12 文字以上の同じパスワードを両方に入力してください。");
				return;
			}
			Text(IDC_GUI_PASSWORD, L"");
			Text(IDC_GUI_PASSWORD_CONFIRM, L"");
			SendReply(std::move(pair));
		} else if (prompt_kind == L"Prepare") {
			SendReply(L"Ready");
			if (options.target == L"Internal") {
				SetFocus(GetDlgItem(window, IDC_GUI_INPUT));
			}
		} else if (!prompt_kind.empty()) {
			SendReply(L"Retry");
		}
	}

	void Skip() {
		if (prompt_kind == L"password" || prompt_kind == L"saveFailed" || prompt_kind == L"copyFailed") {
			Text(IDC_GUI_PASSWORD, L"");
			Text(IDC_GUI_PASSWORD_CONFIRM, L"");
			SendReply(L"Cancel");
		} else if (!prompt_kind.empty()) {
			SendReply(L"Skip");
		}
	}

	void Cancel() {
		if (!worker.joinable()) {
			EndDialog(window, 0);
			return;
		}
		{
			const std::lock_guard lock(reply_mutex);
			cancelled = true;
		}
		reply_ready.notify_one();
		Text(IDC_GUI_PASSWORD, L"");
		Text(IDC_GUI_PASSWORD_CONFIRM, L"");
		HideReply();
		Text(IDC_GUI_PROMPT, L"記録を止めています。保存の結果をお待ちください。");
	}

	void Finished() {
		if (worker.joinable()) {
			worker.join();
		}
		HideReply();
		SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
		Show(false, {IDC_GUI_INPUT_LABEL, IDC_GUI_INPUT});
		Text(IDC_GUI_INPUT, L"");
		for (const int id : kSettings) {
			Show(true, {id});
		}
		Show(!tray, {IDC_GUI_TARGET_LABEL, IDC_GUI_TARGET, IDC_GUI_ENCRYPT});
		const bool saved = !output.empty();
		Show(saved, {IDC_GUI_OPEN_FOLDER});
		Show(true, {IDC_GUI_BEGIN});
		Text(IDCANCEL, L"閉じる");
		Default(saved ? IDC_GUI_OPEN_FOLDER : IDC_GUI_BEGIN);
	}

	std::wstring Operation(const std::wstring &operation, const std::wstring &layout) const {
		if (operation == L"Toggle") {
			if (layout == L"US") {
				return L"左 Alt と「1」の左のキーを Shift なしで 1 回押して離してください。";
			}
			if (layout == L"JIS") {
				return L"半角/全角キーを 1 回押して離してください。";
			}
			return L"普段の方法で 1 回切り替えてください。US は左 Alt と「1」の左のキー、JIS は半角/全角です。";
		}
		if (operation == L"ObserveX") {
			return L"キーやマウスに触れず 10 秒間、「×」が出るか見てください。";
		}
		if (operation == L"ClickLeft") {
			return L"タスクバーの IME ボタンを左クリックして切り替わるか確認し、同じ入力欄に戻ってください。";
		}
		if (operation == L"Hover") {
			return L"タスクバーの IME ボタンに数秒マウスを置き、ツールチップが出るか確認して同じ入力欄へ戻ってください。";
		}
		return L"タスクバーの IME ボタンを右クリックし、メニューを確認してください。Esc で閉じて同じ入力欄へ戻ってください。";
	}

	void SetAnswers(const std::wstring &operation) {
		if (operation == L"Toggle") {
			answers = {{L"A", L"A"}, {L"あ", L"Hiragana"}, {L"×", L"X"}, {L"その他", L"Other"}};
		} else if (operation == L"ObserveX") {
			answers = {{L"出た", L"Appeared"}, {L"出なかった", L"Absent"}};
		} else if (operation == L"ClickLeft") {
			answers = {{L"切り替わった", L"Switched"}, {L"変わらなかった", L"NoChange"}};
		} else if (operation == L"Hover") {
			answers = {{L"表示された", L"Shown"}, {L"表示されなかった", L"NotShown"}};
		} else {
			answers = {{L"開いた", L"Opened"}, {L"開かなかった", L"NotOpened"}};
		}
		answers.push_back({L"不明", L"Unknown"});
		SetChoices(IDC_GUI_ANSWER, answers, static_cast<int>(answers.size() - 1));
		Show(true, {IDC_GUI_ANSWER_LABEL, IDC_GUI_ANSWER});
		const bool method = operation == L"Toggle";
		Show(method, {IDC_GUI_METHOD_LABEL, IDC_GUI_METHOD});
		if (method) {
			SendDlgItemMessageW(window, IDC_GUI_METHOD, CB_SETCURSEL, options.layout == L"US" ? 0 : options.layout == L"JIS" ? 1 : 2, 0);
		}
	}

	void Prompt(const std::vector<std::wstring> &fields) {
		if (fields.size() != 7 || cancelled) {
			return;
		}
		const auto &kind = fields[1];
		const auto &operation = fields[2];
		const bool lock = fields[3] == L"1";
		const auto &layout = fields[4];
		if (kind == L"Prepare") {
			Show(options.target == L"Internal", {IDC_GUI_INPUT_LABEL, IDC_GUI_INPUT});
			const bool toggle = operation == L"Toggle";
			const bool internal = options.target == L"Internal";
			if (!internal) {
				SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
			}
			Text(IDC_GUI_PROMPT, internal
				? (toggle ? L"この入力欄で IME を「A」に戻し、「次へ」を押してください。" : L"この画面の空の入力欄を使います。準備ができたら「次へ」を押してください。")
				: (toggle ? L"空の入力欄で「A」に戻し、「次へ」を押してから同じ欄へ戻ってください。この画面は入力欄と重ならない位置に置けます。"
					: L"この画面を入力欄と重ならない位置に置き、「次へ」を押したら外部アプリの空欄へ移ってください。認証用の入力欄は使わないでください。"));
			Text(IDC_GUI_STATUS, lock ? L"ロックありの試行" : L"ロックなしの試行");
			Ask(kind, L"次へ", L"この試行を省略");
		} else if (kind == L"AwaitTarget") {
			Text(IDC_GUI_PROMPT, L"診断に使う入力欄にフォーカスを置いて、案内の更新をお待ちください。");
		} else if (kind == L"Lock") {
			const auto instruction = operation == L"Toggle" ? L"「A」に戻し、" : L"";
			Text(IDC_GUI_PROMPT, std::format(L"{}同じ入力欄にフォーカスを置いたまま Win+L を押してください。解除後は次の案内までキーやマウスに触れないでください。", instruction).c_str());
		} else if (kind == L"TargetRetry") {
			Text(IDC_GUI_PROMPT, L"元の入力欄に戻ってください。あと 10 秒待ちます。");
		} else if (kind == L"TargetUnavailable") {
			Text(IDC_GUI_STATUS, L"同じ入力欄を確認できませんでした。比較用の記録は不足しています。");
		} else if (kind == L"Observe") {
			Text(IDC_GUI_PROMPT, Operation(operation, layout).c_str());
			Text(IDC_GUI_STATUS, L"観測中 (10 秒)");
		} else if (kind == L"Answer") {
			Text(IDC_GUI_PROMPT, L"観測が終わりました。見えた結果を選んでください。");
			SetAnswers(operation);
			Ask(kind, L"結果を記録", L"未実施");
		} else if (kind == L"Retry") {
			Text(IDC_GUI_PROMPT, L"観測できなかった試行をやり直すか、省略してください。");
			Ask(kind, L"やり直す", L"この試行を省略");
		}
	}

	void Update(const DiagnosisUpdate &update) {
		const auto &fields = update.fields;
		const auto &kind = fields.front();
		if (kind == L"msg") {
			Prompt(fields);
		} else if (kind == L"elevating") {
			Text(IDC_GUI_PROMPT, L"ETW の記録を開始するため、Windows の権限確認に応じてください。");
		} else if (kind == L"saving") {
			Text(IDC_GUI_PROMPT, L"記録を停止して、共有用 ZIP を準備しています。");
		} else if (kind == L"password" && !cancelled) {
			Show(false, {IDC_GUI_INPUT_LABEL, IDC_GUI_INPUT});
			Show(true, {IDC_GUI_PASSWORD_LABEL, IDC_GUI_PASSWORD, IDC_GUI_PASSWORD_CONFIRM_LABEL, IDC_GUI_PASSWORD_CONFIRM});
			Text(IDC_GUI_PROMPT, L"ZIP の暗号化に使うパスワードを 2 回入力してください。");
			Ask(kind, L"暗号化して保存", L"保存を取り消す");
			SetFocus(GetDlgItem(window, IDC_GUI_PASSWORD));
		} else if ((kind == L"saveFailed" || kind == L"copyFailed" || kind == L"stopFailed") && !cancelled) {
			Text(IDC_GUI_PROMPT, kind == L"stopFailed" ? L"ETW の停止に失敗しました。停止を再試行してください。"
				: L"保存に失敗しました。記録を続けず、保存だけを再試行できます。");
			Ask(kind, L"再試行", kind == L"stopFailed" ? nullptr : L"再試行しない");
		} else if (kind == L"saved" && fields.size() >= 5) {
			output = update.folder;
			Text(IDC_GUI_PROMPT, fields[1] == L"1" ? L"共有用 ZIP を保存しました。" : L"共有用 ZIP を保存しました。記録には不足があります。");
			const auto count = [](const std::wstring &value) { return value == L"?" ? L"不明" : value + L" 件"; };
			const auto reproduced = fields.size() < 6 || fields[5] == L"Unknown" ? L"不明"
				: (fields[5] == L"Reproduced" ? L"あり" : L"なし");
			Text(IDC_GUI_STATUS, std::format(L"症状の再現: {}\r\nMozkey {} / Windows TSF {} / TSF UI {}",
				reproduced, count(fields[2]), count(fields[3]), count(fields[4])).c_str());
		} else if (kind == L"trayDone") {
			if (fields[1] == L"0") {
				output = TrayFolder();
				Text(IDC_GUI_PROMPT, L"待機を終了しました。保存された記録は通知や保存先で確認できます。");
			} else {
				Text(IDC_GUI_PROMPT, fields[1] == L"1223" ? L"権限確認が取り消されました。記録は始まっていません。"
					: L"待機を開始または継続できませんでした。権限確認と実行中の記録を確認してください。");
			}
		} else if (kind == L"unwritable") {
			Text(IDC_GUI_PROMPT, L"保存先に書き込めません。EXE を書き込めるフォルダーへ移してから診断を開始してください。");
		} else if (kind == L"powerShellFailed") {
			Text(IDC_GUI_PROMPT, L"PowerShell 7.5 以降 (x64) を起動できません。通常版または Microsoft Store 版のインストールを確認してください。");
		} else if (kind == L"elevationFailed" || kind == L"startFailed") {
			Text(IDC_GUI_PROMPT, fields[1] == L"1223" ? L"権限確認が取り消されました。記録は始まっていません。"
				: std::format(L"ETW を開始できませんでした (コード {})。権限または実行中の記録を確認し、診断を開始し直してください。", fields[1]).c_str());
		} else if (kind == L"failed" || kind == L"unsaved") {
			Text(IDC_GUI_PROMPT, L"共有用 ZIP は保存されませんでした。記録の状態を確認してください。");
			if (!update.folder.empty()) {
				output = update.folder;
			}
		}
	}
};

INT_PTR CALLBACK DialogProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
	if (message == WM_INITDIALOG) {
		auto &dialog = *reinterpret_cast<Dialog *>(lparam);
		dialog.window = window;
		SetWindowLongPtrW(window, DWLP_USER, lparam);
		dialog.Initialize();
		return TRUE;
	}
	auto *dialog = reinterpret_cast<Dialog *>(GetWindowLongPtrW(window, DWLP_USER));
	if (!dialog) {
		return FALSE;
	}
	switch (message) {
	case WM_COMMAND:
		switch (LOWORD(wparam)) {
		case IDC_GUI_MODE:
			if (HIWORD(wparam) == CBN_SELCHANGE) {
				dialog->UpdateMode();
			}
			return TRUE;
		case IDC_GUI_BEGIN:
			try {
				dialog->Begin();
			} catch (const std::exception &) {
				dialog->Text(IDC_GUI_PROMPT, L"診断の準備ができませんでした。記録は始まっていません。");
				dialog->Finished();
			}
			return TRUE;
		case IDC_GUI_READY:
			dialog->Ready();
			return TRUE;
		case IDC_GUI_SKIP:
			dialog->Skip();
			return TRUE;
		case IDC_GUI_OPEN_FOLDER:
			if (!dialog->output.empty()) {
				ShellExecuteW(window, L"open", dialog->output.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
			}
			return TRUE;
		case IDCANCEL:
			dialog->Cancel();
			return TRUE;
		}
		return FALSE;
	case kDiagnosisUpdate: {
		const std::unique_ptr<DiagnosisUpdate> update(reinterpret_cast<DiagnosisUpdate *>(lparam));
		dialog->Update(*update);
		return TRUE;
	}
	case kDiagnosisFinished:
		dialog->Finished();
		return TRUE;
	case WM_CLOSE:
		dialog->Cancel();
		return TRUE;
	}
	return FALSE;
}
} // namespace

int RunDiagnosticDialog(bool self_test) {
	if (!self_test && !NormalIntegrity()) {
		MessageBoxW(nullptr, L"診断画面は通常権限で起動してください。記録を開始するときに Windows が権限を確認します。",
			L"Mozkey 診断", MB_OK | MB_ICONINFORMATION);
		return 1;
	}
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	Dialog dialog;
	const auto instance = GetModuleHandleW(nullptr);
	const auto resource = MAKEINTRESOURCEW(IDD_DIAGNOSTICS);
	const auto context = reinterpret_cast<LPARAM>(&dialog);
	if (self_test) {
		const auto window = CreateDialogParamW(instance, resource, nullptr, DialogProcedure, context);
		if (!window) {
			return 1;
		}
		const bool idle = IsWindowEnabled(GetDlgItem(window, IDC_GUI_BEGIN)) && !dialog.worker.joinable() &&
			dialog.Selection(IDC_GUI_MODE) == 0 && dialog.Selection(IDC_GUI_KEYBOARD) == 2 &&
			dialog.Selection(IDC_GUI_LAYOUT) == 2 && dialog.Selection(IDC_GUI_TARGET) == 0;
		DestroyWindow(window);
		return idle ? 0 : 1;
	}
	return DialogBoxParamW(instance, resource, nullptr, DialogProcedure, context) == -1 ? 1 : 0;
}
} // namespace resident
