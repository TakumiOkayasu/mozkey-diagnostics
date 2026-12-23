#pragma once

#include <span>
#include <string_view>

namespace mozkey::analysis {

[[nodiscard]] int Run(std::span<const std::wstring_view> args);

} // namespace mozkey::analysis
