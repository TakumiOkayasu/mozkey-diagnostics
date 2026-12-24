#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace mozkey::protection {

// Cancellation is distinct from a dialog or encryption failure.
[[nodiscard]] std::optional<std::string> Prompt();
[[nodiscard]] int ProtectZip(const std::filesystem::path& source);

} // namespace mozkey::protection
