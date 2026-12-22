#pragma once

#include <atomic>
#include <string_view>

namespace resident {
struct TrayDeclarations {
	std::wstring_view keyboard {L"Unknown"};
	std::wstring_view layout {L"Unknown"};
};
} // namespace resident

int RunMonitor(std::wstring_view command, const std::atomic_bool *cancelled = nullptr,
	resident::TrayDeclarations declarations = {});
