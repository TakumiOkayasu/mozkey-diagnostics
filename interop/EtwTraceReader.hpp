#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <ratio>
#include <span>
#include <string>

namespace mozkey::trace {

enum class Provider
{
	kMozkey,
	kWindowsTsf,
	kWindowsTsfUi
};

// Trace time in 100 ns units from 1601-01-01 UTC.
using Timestamp = std::chrono::duration<std::int64_t, std::ratio<1, 10'000'000>>;
using UtcTimestampBuffer = std::array<char, 24>;

struct Event
{
	Provider provider;
	std::uint16_t id;
	std::uint32_t process_id {};
	std::uint32_t thread_id {};
	Timestamp timestamp {};
	// Only Mozkey events can expose payload bytes. The view lasts for the visit.
	std::span<const std::byte> mozkey_payload {};
	bool mozc_service {};

	void IdentifyTextService(std::uint8_t, std::span<const std::byte>) {}
};

struct Summary
{
	std::uint32_t events_lost;
	std::uint32_t buffers_lost;
	Timestamp end_time;
};

// Both callbacks are required. on_open runs once before the first visit.
[[nodiscard]] std::expected<Summary, std::string> ReadTrace(const std::filesystem::path& path, std::move_only_function<void()> on_open, std::move_only_function<void(const Event&)> visit);
[[nodiscard]] std::optional<UtcTimestampBuffer> ToUtcTimestamp(Timestamp timestamp);

} // namespace mozkey::trace
