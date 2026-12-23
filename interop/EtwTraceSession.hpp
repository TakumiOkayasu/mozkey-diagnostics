#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace mozkey::trace {

inline constexpr std::size_t kMaxTracePathLength {1023};
inline constexpr int kInvalidTraceCommandExitStatus {87};

using TraceSessionHandle = std::uint64_t;

struct TraceStartResult {
	std::uint32_t start_status {};
	std::uint32_t mozkey_enable {};
	std::uint32_t windows_tsf_enable {};
	std::uint32_t windows_tsf_ui_enable {};
	std::optional<std::uint32_t> rollback_status {};
	TraceSessionHandle handle {};

	[[nodiscard]] std::uint32_t ExitStatus() const;
};

struct TraceControlResult {
	std::uint32_t status {};
	std::uint32_t events_lost {};
	std::uint32_t log_buffers_lost {};

	[[nodiscard]] bool Stopped() const;
};

[[nodiscard]] TraceStartResult StartTraceSession(const std::wstring& name, const std::filesystem::path& path);
[[nodiscard]] TraceControlResult StopTraceSession(TraceSessionHandle handle);
[[nodiscard]] TraceControlResult StopTraceSession(const std::wstring& name);
// Recovery must never stop an unrelated session that reuses the same name.
[[nodiscard]] TraceControlResult StopMatchingTrace(const std::wstring& name, const std::filesystem::path& trace);
[[nodiscard]] TraceControlResult QueryTraceSession(const std::wstring& name);

} // namespace mozkey::trace
