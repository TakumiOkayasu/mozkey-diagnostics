#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace mozkey::guided::detail {

struct Keyboard {
	static constexpr UINT kModifiers = MOD_NOREPEAT | MOD_CONTROL | MOD_SHIFT;
	bool Register(int number) {
		return RegisterHotKey(nullptr, number, kModifiers, static_cast<UINT>(VK_F1 + number - 1)) != FALSE;
	}
	bool Unregister(int number) {
		return UnregisterHotKey(nullptr, number) != FALSE;
	}
};

} // namespace mozkey::guided::detail
