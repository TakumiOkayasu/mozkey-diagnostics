#include "interop/TsfEmulation.hpp"
#include "PrintLine.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <optional>
#include <string_view>
#include <utility>

namespace {

using mozkey::emulation::Action;
using mozkey::emulation::Phase;
using ActionName = std::pair<std::wstring_view, Action>;

constexpr int kSetupFailure {2};
constexpr auto kActions = std::to_array<ActionName> ({
	{L"key", Action::kShortcut},
	{L"left", Action::kLeftClick},
	{L"right", Action::kRightClick},
	{L"combined", Action::kCombined},
});

std::optional<Action> ParseAction(std::wstring_view name)
{
	const auto action = std::ranges::find(kActions, name, &ActionName::first);

	if (action == kActions.end()) {
		return std::nullopt;
	}

	return action->second;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
	const bool has_expected_arguments = argc == 5;
	const auto action = has_expected_arguments ? ParseAction(argv[2]) : std::nullopt;
	const std::wstring_view phase {has_expected_arguments ? argv[1] : L""};
	const bool has_expected_phase = phase == L"focused" || phase == L"restored";

	if (!has_expected_phase || !action) {
		mozkey::PrintLine(stderr, "隔離テストは Invoke-Mozkey472Emulation.ps1 から起動してください。");
		return kSetupFailure;
	}

	const mozkey::emulation::Request request {
		.phase = phase == L"restored" ? Phase::kRestored : Phase::kFocused,
		.action = *action,
		.manifest = argv[3],
		.tip = argv[4],
	};

	return mozkey::emulation::RunEmulation(request) ? 0 : kSetupFailure;
}
