#pragma once

#include <algorithm>
#include <string_view>

namespace mozkey::protection {

enum class Confirmation { TooShort, Different, Accepted };

[[nodiscard]] inline Confirmation Confirm(std::wstring_view first, std::wstring_view second)
{
	// Count each UTF-16 surrogate pair once, just like the UTF-8 ZIP boundary.
	const auto count = std::ranges::count_if(first, [](wchar_t c) {
		return c < 0xdc00 || c > 0xdfff;
	});
	if (count < 12) {
		return Confirmation::TooShort;
	}
	return first == second ? Confirmation::Accepted : Confirmation::Different;
}

} // namespace mozkey::protection
