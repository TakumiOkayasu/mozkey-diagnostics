#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string_view>

namespace resident::etw_broker {

inline constexpr std::uint32_t kVersion {1};
inline constexpr std::size_t kNonceLength {32};
inline constexpr std::uint32_t kMaxTraceBytes {32 * 1024 * 1024};

enum class Request : std::uint32_t { kStart = 1, kStop, kCopy };
enum class CaptureState { kEmpty, kActive, kStopped };

constexpr std::optional<std::uint32_t> ParseCallerPid(std::wstring_view arg)
{
	if (arg.empty() || arg.front() == L'0') {
		return std::nullopt;
	}
	std::uint32_t pid {};
	for (const auto ch : arg) {
		if (ch < L'0' || ch > L'9') {
			return std::nullopt;
		}
		const auto digit = static_cast<std::uint32_t>(ch - L'0');
		if (pid > (std::numeric_limits<std::uint32_t>::max() - digit) / 10) {
			return std::nullopt;
		}
		pid = pid * 10 + digit;
	}
	return pid;
}

constexpr bool IsNonce(std::wstring_view arg)
{
	if (arg.size() != kNonceLength) {
		return false;
	}
	for (const auto ch : arg) {
		const bool is_digit = ch >= L'0' && ch <= L'9';
		const bool is_hex_letter = ch >= L'a' && ch <= L'f';
		if (!is_digit && !is_hex_letter) {
			return false;
		}
	}
	return true;
}

constexpr std::optional<Request> ParseRequest(std::span<const std::uint32_t> words)
{
	if (words.size() != 2 || words[0] != kVersion) {
		return std::nullopt;
	}
	switch (const auto request = static_cast<Request>(words[1]); request) {
	case Request::kStart:
	case Request::kStop:
	case Request::kCopy:
		return request;
	}
	return std::nullopt;
}

constexpr bool Allows(CaptureState state, Request request)
{
	switch (request) {
	case Request::kStart:
		return state != CaptureState::kActive;
	case Request::kStop:
		return state != CaptureState::kEmpty;
	case Request::kCopy:
		return state == CaptureState::kStopped;
	}
	return false;
}

constexpr bool ValidTraceSize(std::uint64_t size)
{
	return size != 0 && size <= kMaxTraceBytes;
}

constexpr std::uint64_t RemainingMilliseconds(std::uint64_t now, std::uint64_t deadline)
{
	return now < deadline ? deadline - now : 0;
}

} // namespace resident::etw_broker
