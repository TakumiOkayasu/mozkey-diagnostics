#pragma once

#include <filesystem>
#include <span>
#include <string_view>

namespace mozkey::guided {

enum class Exit { Success = 0, Failed = 1, InvalidArguments = 2, Unsupported = 3, Conflict = 4, ReleaseFailed = 5, ConsoleRequired = 6 };

[[nodiscard]] int Run(std::span<const std::wstring_view> args, const std::filesystem::path &captures);

} // namespace mozkey::guided
