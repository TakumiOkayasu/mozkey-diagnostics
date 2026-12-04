// Copyright 2026, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
// * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
// * Redistributions in binary form must reproduce the above copyright
// notice, this list of conditions and the following disclaimer in the
// documentation and/or other materials provided with the distribution.
// * Neither the name of Google Inc. nor the names of its contributors may
// be used to endorse or promote products derived from this software without
// specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "TsfEmulation.hpp"
#include "../PrintLine.hpp"

#include <windows.h>
#include <ctffunc.h>
#include <dbghelp.h>
#include <msctf.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace mozkey::emulation {
namespace {
using Microsoft::WRL::ComPtr;

constexpr GUID kMozkeyTextService
{
	0x10a67bc8,
	0x22fa,
	0x4a59,
	{0x90, 0xdc, 0x25, 0x46, 0x65, 0x2c, 0x56, 0xbf}
};
constexpr GUID kMozkeyProfile
{
	0x186f700c,
	0x71cf,
	0x43fe,
	{0xa0, 0x0e, 0xaa, 0xcb, 0x1d, 0x9e, 0x6d, 0x3d}
};
constexpr GUID kSwitchInputMode
{
	0xf16b7d92,
	0x84b0,
	0x4ac6,
	{0xa3, 0x5b, 0x06, 0xea, 0x77, 0x18, 0x0a, 0x18}
};

constexpr LANGID kJapanese = MAKELANGID(LANG_JAPANESE, SUBLANG_DEFAULT);

bool CheckResult(HRESULT result, std::string_view operation)
{
	if (SUCCEEDED(result)) {
		return true;
	}

	PrintLine(stderr, "{}に失敗しました (HRESULT 0x{:08X})", operation, static_cast<unsigned long>(result));
	return false;
}

struct TestSession
{
	ComPtr<ITfThreadMgrEx> thread;
	ComPtr<ITfDocumentMgr> text;
	bool activated = false;
	bool text_pushed = false;

	~TestSession()
	{
		if (text_pushed) {
			text->Pop(TF_POPF_ALL);
		}

		if (activated) {
			thread->Deactivate();
		}
	}
};

bool SelectJapaneseLayoutForTestThread()
{
	const int size = GetKeyboardLayoutList(0, nullptr);

	if (size <= 0) {
		return false;
	}

	std::vector<HKL> layouts(static_cast<std::size_t>(size));
	const int count = GetKeyboardLayoutList(size, layouts.data());

	if (count <= 0) {
		return false;
	}

	const auto loaded = std::span(layouts).first(static_cast<std::size_t>(count));
	const auto japanese = std::ranges::find_if(loaded, [](HKL layout) {
		return LOWORD(reinterpret_cast<ULONG_PTR>(layout)) == kJapanese;
	});

	// Flags 0 affect only the calling thread.
	return japanese != loaded.end() && ActivateKeyboardLayout(*japanese, 0) != nullptr;
}

HMODULE GetImplementationModule(const void *object)
{
	if (!object) {
		return nullptr;
	}

	// Resolve the module that owns the COM object's vtable.
	const void* vtable {};
	std::memcpy(&vtable, object, sizeof(vtable));
	HMODULE module {};
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(vtable), &module);

	return module;
}

bool VerifyTipModule(HMODULE module, const std::filesystem::path& expected)
{
	if (!module) {
		return false;
	}

	std::array<wchar_t, 32768> path {};
	const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
	const bool has_complete_path = length != 0 && length < path.size();

	if (!has_complete_path) {
		return false;
	}

	std::error_code error {};
	return std::filesystem::equivalent(std::wstring_view(path.data(), length), expected, error) && !error;
}

std::optional<bool> ImeIsOpen(ITfThreadMgr *thread)
{
	ComPtr<ITfCompartmentMgr> compartments {};
	ComPtr<ITfCompartment> compartment {};

	const bool has_ime_compartment =
		SUCCEEDED(thread->QueryInterface(IID_PPV_ARGS(&compartments))) && compartments
		&& SUCCEEDED(compartments->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, &compartment)) && compartment;

	if (!has_ime_compartment) {
		return std::nullopt;
	}

	VARIANT value {};

	const HRESULT result = compartment->GetValue(&value);
	const bool compartment_is_empty = result == S_FALSE && value.vt == VT_EMPTY;
	const bool has_open_state = result == S_OK && value.vt == VT_I4;
	std::optional<bool> open = compartment_is_empty ? false : has_open_state ? V_I4(&value) != 0 : std::optional<bool> {};

	VariantClear(&value);
	return open;
}

std::optional<bool> WaitForImeChange(ITfThreadMgr *thread, bool was_open)
{
	// Left click may request an asynchronous TSF edit session.
	const ULONGLONG deadline = GetTickCount64() + 1000;

	for (;;) {
		MSG message {};

		while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
			TranslateMessage(&message);
			DispatchMessageW(&message);
		}

		const auto open = ImeIsOpen(thread);
		const bool measurement_finished = !open || *open != was_open || GetTickCount64() >= deadline;

		if (measurement_finished) {
			return open;
		}

		Sleep(10);
	}
}

bool PressShortcut(ITfKeystrokeMgr *keystrokes, ITfContext *context)
{
	const TF_PRESERVEDKEY chord {VK_OEM_3, TF_MOD_ALT};
	GUID command {};
	const bool shortcut_is_registered = keystrokes->GetPreservedKey(context, &chord, &command) == S_OK && IsEqualGUID(command, kSwitchInputMode);

	if (!shortcut_is_registered) {
		PrintLine(stderr, "Mozkey の Alt＋バッククォートの割り当てを確認できませんでした。");
		return false;
	}

	BOOL handled = FALSE;
	const HRESULT result = keystrokes->SimulatePreservedKey(context, command, &handled);

	PrintLine(stdout, "KeyHandled={:d}", handled != FALSE);

	return CheckResult(result, "TSF ショートカットの実行");
}

std::optional<bool> MeasureSwitch(ITfThreadMgr* thread, std::string_view key, bool was_open = false)
{
	const auto open = WaitForImeChange(thread, was_open);

	if (!open) {
		PrintLine(stderr, "IME の開閉状態を読み取れませんでした。");
		return std::nullopt;
	}

	PrintLine(stdout, "{}={:d}", key, *open);

	return open;
}

struct PopupObservation
{
	HWND owner = nullptr;
	bool reached = false;
	bool owner_matches = false;
	int item_count = 0;
};

thread_local PopupObservation popup {};

HWND WINAPI ProbeGetFocus() { return popup.owner; }

BOOL WINAPI ProbeTrackPopupMenu(HMENU menu, UINT, int, int, int, HWND owner, const RECT*)
{

	popup.reached = true;
	popup.owner_matches = owner == popup.owner;
	popup.item_count = GetMenuItemCount(menu);
	return FALSE;
}

class ScopedImport {
public:
	ScopedImport() = default;
	ScopedImport(const ScopedImport&) = delete;
	ScopedImport& operator=(const ScopedImport&) = delete;

	bool Replace(HMODULE module, std::string_view name, FARPROC substitute)
	{
		ULONG size {};
		const auto* imports = static_cast<const IMAGE_IMPORT_DESCRIPTOR*>(ImageDirectoryEntryToDataEx(module, TRUE, IMAGE_DIRECTORY_ENTRY_IMPORT, &size, nullptr));

		if (!imports) {
			return false;
		}

		auto *base = reinterpret_cast<BYTE *>(module);

		for (const auto& import : std::span {imports, size / sizeof(*imports)}) {
			if (import.Name == 0) {
				break;
			}

			const auto* module_name = reinterpret_cast<const char*>(base + import.Name);
			const bool is_named_user32_import = import.OriginalFirstThunk && _stricmp(module_name, "user32.dll") == 0;

			if (!is_named_user32_import) {
				continue;
			}

			auto* names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + import.OriginalFirstThunk);
			auto* functions = reinterpret_cast<IMAGE_THUNK_DATA*>(base + import.FirstThunk);

			for (; names->u1.AddressOfData; ++names, ++functions) {
				if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) {
					continue;
				}

				const auto* entry = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);

				if (std::string_view {entry->Name} != name) {
					continue;
				}

				slot_ = &functions->u1.Function;

				if (!VirtualProtect(slot_, sizeof(*slot_), PAGE_READWRITE, &protection_)) {
					slot_ = nullptr;
					return false;
				}

				DWORD scratch {};
				original_ = *slot_;
				*slot_ = reinterpret_cast<ULONG_PTR>(substitute);

				return VirtualProtect(slot_, sizeof(*slot_), protection_, &scratch) != FALSE;
			}
		}
		return false;
	}

	~ScopedImport()
	{
		if (!slot_) {
			return;
		}

		DWORD scratch {};

		if (VirtualProtect(slot_, sizeof(*slot_), PAGE_READWRITE, &scratch)) {
			*slot_ = original_;
			VirtualProtect(slot_, sizeof(*slot_), protection_, &scratch);
		}
	}

private:
	ULONG_PTR* slot_ = nullptr;
	ULONG_PTR original_ = 0;
	DWORD protection_ = 0;
};

bool ObservePopupCall(HMODULE module, ITfLangBarItemButton* button, const POINT& point, const RECT& rect)
{
	using WindowOwner = std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)>;
	const WindowOwner owner(CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr), DestroyWindow);

	if (!owner) {
		PrintLine(stderr, "非表示の検証用ウィンドウを作成できませんでした (Win32 {})。", GetLastError());
		return false;
	}

	popup = {.owner = owner.get()};
	ScopedImport focus_import {}, popup_import {};
	const bool menu_probes_installed = focus_import.Replace(module, "GetFocus", reinterpret_cast<FARPROC>(ProbeGetFocus)) && popup_import.Replace(module, "TrackPopupMenu", reinterpret_cast<FARPROC>(ProbeTrackPopupMenu));

	if (!menu_probes_installed) {
		PrintLine(stderr, "メニュー表示 API の呼び出しを記録する準備に失敗しました。");
		return false;
	}

	// The probe records the menu call and returns FALSE to suppress the UI.
	const HRESULT result = button->OnClick(TF_LBI_CLK_RIGHT, point, &rect);

	PrintLine(
		stdout,
		"RightClickResult=0x{:08X}\nMenuApiReached={:d}\nMenuOwnerExpected={:d}\nMenuItems={}",
		static_cast<unsigned long>(result), popup.reached, popup.owner_matches, (std::max)(0, popup.item_count)
	);

	return true;
}

std::string ToUtf8(std::wstring_view text)
{
	if (!std::in_range<int>(text.size())) {
		return {};
	}

	const int size = static_cast<int>(text.size());
	const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(), size, nullptr, 0, nullptr, nullptr);

	if (bytes <= 0) {
		return {};
	}

	std::string utf8 {};

	utf8.resize_and_overwrite(static_cast<std::size_t>(bytes), [&](char* buffer, std::size_t) noexcept {
		const int written = WideCharToMultiByte(CP_UTF8, 0, text.data(), size, buffer, bytes, nullptr, nullptr);
		return written == bytes ? static_cast<std::size_t>(written) : std::size_t {0};
	});

	return utf8;
}

bool ClickInputMode(TfLBIClick click, HMODULE expected_module)
{
	ComPtr<ITfLangBarItemMgr> items;
	ComPtr<ITfLangBarItem> item;
	ComPtr<ITfLangBarItemButton> button;
	TF_LANGBARITEMINFO info {};

	const bool has_isolated_ime_button =
		CheckResult(CoCreateInstance(CLSID_TF_LangBarItemMgr, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&items)), "言語バー項目マネージャーの作成") && items &&
		CheckResult(items->GetItem(GUID_LBI_INPUTMODE, &item), "IME ボタン項目の取得") && item &&
		CheckResult(item->GetInfo(&info), "IME ボタン項目の情報取得") &&
		IsEqualGUID(info.clsidService, kMozkeyTextService) &&
		CheckResult(item.As(&button), "Mozkey の IME ボタンの取得") &&
		GetImplementationModule(button.Get()) == expected_module;

	if (!has_isolated_ime_button) {
		PrintLine(stderr, "隔離コピーの IME ボタンを取得できませんでした。");
		return false;
	}

	const POINT point {};
	const RECT rect {};

	if (click == TF_LBI_CLK_LEFT) {
		return CheckResult(button->OnClick(click, point, &rect), "Mozkey の IME ボタンの左クリック処理");
	}

	BSTR value = nullptr;

	const HRESULT tooltip_result = item->GetTooltipString(&value);
	const std::unique_ptr<OLECHAR, decltype(&SysFreeString)> tooltip(value, SysFreeString);
	const UINT tooltip_length = SysStringLen(tooltip.get());
	const bool tooltip_present = tooltip_result == S_OK && tooltip_length > 0;

	PrintLine(stdout, "TooltipPresent={:d}\nTooltipLength={}", tooltip_present, tooltip_length);

	if (tooltip_present) {
		if (const auto text = ToUtf8(std::wstring_view(tooltip.get(), tooltip_length)); !text.empty()) {
			PrintLine(stdout, "TooltipText={}", std::string_view(text.data()));
		}
	}

	return ObservePopupCall(expected_module, button.Get(), point, rect);
}

bool RunTest(bool restore, Action action, const std::filesystem::path& expected)
{
	TestSession session {};
	TfClientId client_id {TF_CLIENTID_NULL};
	const bool tsf_activated = CheckResult(CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&session.thread)), "TSF スレッド マネージャーの作成")
		&& CheckResult(session.thread->ActivateEx(&client_id, TF_TMAE_NOACTIVATETIP | TF_TMAE_NOACTIVATEKEYBOARDLAYOUT), "TSF の初期化");

	if (!tsf_activated) {
		return false;
	}

	session.activated = true;

	ComPtr<ITfDocumentMgr> empty;
	ComPtr<ITfContext> context;
	TfEditCookie edit_cookie {TF_INVALID_EDIT_COOKIE};
	const bool context_prepared =
		CheckResult(session.thread->CreateDocumentMgr(&session.text), "入力ドキュメントの作成") &&
		CheckResult(session.text->CreateContext(client_id, 0, nullptr, &context, &edit_cookie), "既存の入力欄を模擬するコンテキストの作成") &&
		CheckResult(session.text->Push(context.Get()), "入力コンテキストの設定");

	if (!context_prepared) {
		return false;
	}

	session.text_pushed = true;

	const bool can_set_initial_focus = !restore || CheckResult(session.thread->CreateDocumentMgr(&empty), "空のドキュメントの作成");
	const bool initial_focus_set = can_set_initial_focus && CheckResult(session.thread->SetFocus(restore ? empty.Get() : session.text.Get()), "Mozkey 有効化前の TSF フォーカスの設定");

	if (!initial_focus_set) {
		return false;
	}

	if (!SelectJapaneseLayoutForTestThread()) {
		PrintLine(stderr, "日本語キーボードを使えません。Windows の入力言語の設定を確認してください。" );
		return false;
	}

	ComPtr<ITfInputProcessorProfileMgr> profiles;
	ComPtr<ITfFunctionProvider> provider;
	const bool mozkey_activated = CheckResult(CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&profiles)), "プロファイル マネージャーの作成")
		&& CheckResult(profiles->ActivateProfile(TF_PROFILETYPE_INPUTPROCESSOR, kJapanese, kMozkeyTextService, kMozkeyProfile, nullptr, TF_IPPMF_FORPROCESS), "登録済み Mozkey プロファイルの有効化")
		// Resolve the TIP while the test's logical focus remains on this document.
		&& CheckResult(session.thread->GetFunctionProvider(kMozkeyTextService, &provider), "Mozkey TIP の読み込み");

	if (!mozkey_activated) {
		PrintLine(stderr,
			"隔離プロセスで Mozkey を有効にできませんでした。通常のデスクトップで、サインイン中のユーザーが Mozkey を日本語の入力方法に選べるか確認してください。"
		);

		return false;
	}

	const HMODULE tip_module = GetImplementationModule(provider.Get());

	if (!VerifyTipModule(tip_module, expected)) {
		PrintLine(stderr, "隔離プロセスが指定の DLL を使っているか確認できませんでした。");
		return false;
	}

	ComPtr<ITfDocumentMgr> focused {};
	ComPtr<ITfContext> top {};
	ComPtr<ITfKeystrokeMgr> keystrokes {};
	GUID foreground {};
	const bool focus_restored = !restore || CheckResult(session.thread->SetFocus(session.text.Get()), "既存の入力ドキュメントへのフォーカス復帰");
	const bool has_expected_start = focus_restored && session.thread->GetFocus(&focused) == S_OK && focused && focused->GetTop(&top) == S_OK
		&& top.Get() == context.Get() && CheckResult(session.thread.As(&keystrokes), "TSF キー入力マネージャーの取得") && keystrokes->GetForeground(&foreground) == S_OK
		&& IsEqualGUID(foreground, kMozkeyTextService) && ImeIsOpen(session.thread.Get()) == std::optional {false};

	if (!has_expected_start) {
		PrintLine(stderr, "開始条件を確認できませんでした。元の入力コンテキストにフォーカスがあり、Mozkey が有効で、IME がオフの状態が必要です。");
		return false;
	}

	switch (action) {
	case Action::kShortcut: return PressShortcut(keystrokes.Get(), context.Get()) && MeasureSwitch(session.thread.Get(), "ImeOpened").has_value();
	case Action::kLeftClick: return ClickInputMode(TF_LBI_CLK_LEFT, tip_module) && MeasureSwitch(session.thread.Get(), "ImeOpened").has_value();
	case Action::kRightClick: return ClickInputMode(TF_LBI_CLK_RIGHT, tip_module);
	case Action::kCombined: {
		if (!PressShortcut(keystrokes.Get(), context.Get())) {
			return false;
		}

		const auto key_opened = MeasureSwitch(session.thread.Get(), "KeyOpened");

		return key_opened.has_value()
			&& ClickInputMode(TF_LBI_CLK_LEFT, tip_module)
			&& MeasureSwitch(session.thread.Get(), "LeftOpened", *key_opened).has_value()
			&& ClickInputMode(TF_LBI_CLK_RIGHT, tip_module);
		}
	}
	return false;
}

bool RunTestProcess(const Request& request)
{
	ACTCTXW activation {
		.cbSize = sizeof(ACTCTXW),
		.lpSource = request.manifest.c_str(),
	};

	const HANDLE handle = CreateActCtxW(&activation);

	if (handle == INVALID_HANDLE_VALUE) {
		PrintLine(stderr, "隔離用 COM マニフェストを読み取れませんでした (Win32 {})。", GetLastError());
		return false;
	}
	const std::unique_ptr<void, decltype(&ReleaseActCtx)> context(handle, ReleaseActCtx);

	ULONG_PTR cookie {};

	if (!ActivateActCtx(context.get(), &cookie)) {
		PrintLine(stderr, "隔離用 COM マニフェストを有効にできませんでした (Win32 {})。", GetLastError());
		return false;
	}

	bool measured = false;

	if (CheckResult(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), "COM の初期化")) {
		measured = RunTest(request.phase == Phase::kRestored, request.action, request.tip);
		CoUninitialize();
	}

	DeactivateActCtx(0, cookie);

	return measured;
}

} // namespace

bool RunEmulation(const Request& request)
{
	const HWND foreground = GetForegroundWindow();
	const HWND focus = GetFocus();
	const bool measured = RunTestProcess(request);
	const bool foreground_unchanged = GetForegroundWindow() == foreground;
	const bool thread_focus_unchanged = GetFocus() == focus;

	PrintLine(stdout, "ForegroundUnchanged={:d}\nThreadFocusUnchanged={:d}", foreground_unchanged, thread_focus_unchanged);

	return measured;
}

} // namespace mozkey::emulation
