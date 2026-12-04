#pragma once

#include <filesystem>

namespace mozkey::emulation {

enum class Phase
{
	kFocused,
	kRestored
};

enum class Action
{
	kShortcut,
	kLeftClick,
	kRightClick,
	kCombined
};

struct Request
{
	Phase phase;
	Action action;
	std::filesystem::path manifest;
	std::filesystem::path tip;
};

// Runs the requested measurements and reports partial observations on failure.
[[nodiscard]] bool RunEmulation(const Request& request);

} // namespace mozkey::emulation
