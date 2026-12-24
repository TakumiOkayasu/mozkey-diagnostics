#include "Protection.hpp"
#include "Resource.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace {

enum class Step { Cancel, Short, Different, Retry, Complete, Failed };
Step step {Step::Cancel};
constexpr auto sample = L"診断用の仮のパスワードです";

BOOL CALLBACK Respond(HWND dialog, LPARAM)
{
	if (!GetDlgItem(dialog, IDC_ZIP_FIRST)) {
		return TRUE;
	}
	for (const int id : {IDC_ZIP_FIRST, IDC_ZIP_CONFIRM}) {
		if (SendDlgItemMessageW(dialog, id, EM_GETPASSWORDCHAR, 0, 0) == 0) {
			step = Step::Failed;
		}
	}
	if (step == Step::Cancel || step == Step::Failed) {
		SendMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
		return FALSE;
	}
	if (step != Step::Short && GetWindowTextLengthW(GetDlgItem(dialog, IDC_ZIP_FEEDBACK)) == 0) {
		step = Step::Failed;
		SendMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
		return FALSE;
	}
	SetDlgItemTextW(dialog, IDC_ZIP_FIRST, step == Step::Short ? L"short" : sample);
	SetDlgItemTextW(dialog, IDC_ZIP_CONFIRM, step == Step::Retry ? sample : L"short");
	step = step == Step::Short ? Step::Different : step == Step::Different ? Step::Retry : Step::Complete;
	SendMessageW(dialog, WM_COMMAND, IDOK, 0);
	return FALSE;
}

void CALLBACK Timer(HWND, UINT, UINT_PTR, DWORD)
{
	EnumThreadWindows(GetCurrentThreadId(), Respond, 0);
}

} // namespace

int main()
{
	using mozkey::protection::Prompt;
	const auto timer = SetTimer(nullptr, 0, 30, Timer);
	if (!timer || Prompt() || step != Step::Cancel) {
		return 1;
	}
	step = Step::Short;
	const auto password = Prompt();
	KillTimer(nullptr, timer);
	return step == Step::Complete && password == "診断用の仮のパスワードです" ? 0 : 1;
}
