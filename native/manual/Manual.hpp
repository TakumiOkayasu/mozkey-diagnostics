#pragma once

#include <filesystem>
#include <span>
#include <string_view>

namespace mozkey::manual {

// Receives only the options after the executable name.
int Run(std::span<const std::wstring_view> args, const std::filesystem::path &captures);

} // namespace mozkey::manual
