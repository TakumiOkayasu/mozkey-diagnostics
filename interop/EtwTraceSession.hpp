#pragma once

#include <cstddef>
#include <filesystem>
#include <string>

namespace mozkey::trace {

inline constexpr std::size_t kMaxTracePathLength {1023};
inline constexpr int kInvalidTraceCommandExitStatus {87};

[[nodiscard]] int StartTraceSession(const std::wstring& name, const std::filesystem::path& path, bool require_all = false);
[[nodiscard]] int StopTraceSession(const std::wstring& name);
[[nodiscard]] int QueryTraceSession(const std::wstring& name);

} // namespace mozkey::trace
