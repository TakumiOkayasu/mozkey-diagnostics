#pragma once

#include <cstdint>
#include <optional>
#include <span>

namespace mozkey::recovery::detail {

struct Fields {
	std::uint32_t trial;
	std::uint8_t recovery;
	std::uint8_t recovered;
	std::uint8_t reused;

	[[nodiscard]] bool Valid() const {
		return trial != 0 && recovery == 1 && recovered <= 1 && reused <= recovered;
	}
};

inline std::optional<Fields> Decode(std::span<const std::uint8_t> bytes) {
	if (bytes.size() != 8 || bytes[0] != 1) {
		return {};
	}
	const auto trial = std::uint32_t {bytes[1]} | (std::uint32_t {bytes[2]} << 8) |
		(std::uint32_t {bytes[3]} << 16) | (std::uint32_t {bytes[4]} << 24);
	return Fields {trial, bytes[5], bytes[6], bytes[7]};
}

} // namespace mozkey::recovery::detail
