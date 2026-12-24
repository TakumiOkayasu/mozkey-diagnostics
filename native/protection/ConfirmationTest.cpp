#include "Confirmation.hpp"

#include <stdexcept>

using namespace mozkey::protection;

int main()
{
	constexpr auto example = L"診断用の仮のパスワードです";
	if (Confirm(L"", L"") != Confirmation::TooShort ||
		Confirm(L"12345678901", L"12345678901") != Confirmation::TooShort ||
		Confirm(L"1234567890🔒", L"1234567890🔒") != Confirmation::TooShort ||
		Confirm(L"123456789012", L"123456789012") != Confirmation::Accepted ||
		Confirm(example, example) != Confirmation::Accepted ||
		Confirm(example, L"診断用の仮のパスワードでス") != Confirmation::Different ||
		Confirm(L"abcdefghijkl", L"Abcdefghijkl") != Confirmation::Different) {
		throw std::runtime_error("Password confirmation did not enforce length and exact match");
	}
}
