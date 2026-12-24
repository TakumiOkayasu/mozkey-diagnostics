#include "Protection.hpp"

#include "Archive.hpp"
#include "Confirmation.hpp"
#include "Resource.h"

#include <stdexcept>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace mozkey::protection {
namespace {

using Password = std::optional<std::string>;

struct WipePassword {
	std::string& password;
	~WipePassword()
	{
		SecureZeroMemory(password.data(), password.size());
	}
};

struct Input {
	std::wstring first;
	std::wstring second;

	~Input()
	{
		SecureZeroMemory(first.data(), first.size() * sizeof(wchar_t));
		SecureZeroMemory(second.data(), second.size() * sizeof(wchar_t));
	}
};

void Read(HWND dialog, int id, std::wstring& value)
{
	const int length = GetWindowTextLengthW(GetDlgItem(dialog, id));
	value.resize(static_cast<std::size_t>(length));
	if (GetDlgItemTextW(dialog, id, value.data(), length + 1) != length) {
		throw std::runtime_error("Cannot read ZIP password");
	}
}

void Submit(HWND dialog, Password& result)
{
	Input input;
	Read(dialog, IDC_ZIP_FIRST, input.first);
	Read(dialog, IDC_ZIP_CONFIRM, input.second);
	switch (Confirm(input.first, input.second)) {
	case Confirmation::TooShort:
		SetDlgItemTextW(dialog, IDC_ZIP_FEEDBACK, L"12 文字以上で入力してください。");
		SetFocus(GetDlgItem(dialog, IDC_ZIP_FIRST));
		return;
	case Confirmation::Different:
		SetDlgItemTextW(dialog, IDC_ZIP_FEEDBACK, L"パスワードが一致しません。確認欄にもう一度入力してください。");
		SetDlgItemTextW(dialog, IDC_ZIP_CONFIRM, L"");
		SetFocus(GetDlgItem(dialog, IDC_ZIP_CONFIRM));
		return;
	case Confirmation::Accepted:
		break;
	}

	const int count = static_cast<int>(input.first.size());
	const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.first.data(),
		count, nullptr, 0, nullptr, nullptr);
	if (bytes <= 0) {
		throw std::runtime_error("Invalid ZIP password encoding");
	}
	result.emplace(static_cast<std::size_t>(bytes), '\0');
	if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.first.data(),
		count, result->data(), bytes, nullptr, nullptr) != bytes) {
		throw std::runtime_error("ZIP password conversion failed");
	}
	EndDialog(dialog, IDOK);
}

INT_PTR CALLBACK Dialog(HWND dialog, UINT message, WPARAM command, LPARAM data)
{
	switch (message) {
	case WM_INITDIALOG:
		SetWindowLongPtrW(dialog, DWLP_USER, data);
		return TRUE;
	case WM_CLOSE:
		EndDialog(dialog, IDCANCEL);
		return TRUE;
	case WM_COMMAND:
		if (LOWORD(command) == IDCANCEL) {
			EndDialog(dialog, IDCANCEL);
			return TRUE;
		}
		if (LOWORD(command) == IDOK) {
			auto* result = reinterpret_cast<Password*>(GetWindowLongPtrW(dialog, DWLP_USER));
			try {
				Submit(dialog, *result);
			} catch (...) {
				EndDialog(dialog, -1);
			}
			return TRUE;
		}
		break;
	}
	return FALSE;
}

} // namespace

std::optional<std::string> Prompt()
{
	Password password;
	const auto result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_ZIP_PASSWORD),
		GetActiveWindow(), Dialog, reinterpret_cast<LPARAM>(&password));
	if (result == IDCANCEL) {
		return std::nullopt;
	}
	if (result != IDOK || !password) {
		throw std::runtime_error("Cannot prompt for ZIP password");
	}
	return password;
}

int ProtectZip(const std::filesystem::path& source)
{
	try {
		if (source.filename() != "diagnostics.zip" ||
			!std::filesystem::is_regular_file(std::filesystem::symlink_status(source)) ||
			std::filesystem::exists(source.parent_path() / "diagnostics.encrypted.zip")) {
			return 1;
		}
		auto password = Prompt();
		if (!password) {
			return 2;
		}
		const WipePassword wipe {*password};
		archive::Protect(source, *password);
	} catch (const std::exception&) {
		return 1;
	}
	return 0;
}

} // namespace mozkey::protection
