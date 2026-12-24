#pragma once

#include <algorithm>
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
	// Borrowed only for this visit, never populated for a string event.
	std::span<const std::uint8_t> recovery_summary {};
	bool malformed_recovery_summary {};

	void IdentifyTextService(std::uint8_t version, std::span<const std::byte> data)
	{
		// Mozkey v1.4.0 win32/base/tsf_profile.cc, kMozcTextService in Windows GUID byte order.
		static constexpr std::array<std::uint8_t, 16> clsid {
			0xc8, 0x7b, 0xa6, 0x10, 0xfa, 0x22, 0x59, 0x4a,
			0x90, 0xdc, 0x25, 0x46, 0x65, 0x2c, 0x56, 0xbf
		};
		const bool lifecycle = provider == Provider::kWindowsTsf && id >= 19 && id <= 22;
		mozc_service = lifecycle && version == 0 && data.size() == clsid.size() &&
			std::ranges::equal(data, std::as_bytes(std::span {clsid}));
	}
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
