#pragma once

#include "../../diagnosis/ToggleTrial.hpp"

#include <cstdint>
#include <span>

namespace mozkey::recovery {

// Experiment for a single positive toggle observation. An absent event does
// not establish whether a callback ran. Never forward a ticket or raw payload.
class Summary {
public:
	Summary(diagnosis::ToggleTrial& trial, std::uint32_t process, std::uint32_t thread, std::uint32_t ticket)
		: trial_ {trial}, process_ {process}, thread_ {thread}, ticket_ {ticket} {}

	void Read(std::uint32_t process, std::uint32_t thread, std::span<const std::uint8_t> bytes) const {
		if (process != process_ || thread != thread_) {
			return;
		}
		if (!process || !thread || !ticket_ || bytes.size() != 8 || bytes[0] != 1) {
			trial_.LoseAssociation();
			return;
		}
		const auto ticket = std::uint32_t {bytes[1]} | (std::uint32_t {bytes[2]} << 8) |
			(std::uint32_t {bytes[3]} << 16) | (std::uint32_t {bytes[4]} << 24);
		if (ticket != ticket_) {
			return;
		}
		const auto recovery_build = bytes[5];
		const auto recovered = bytes[6];
		const auto reused = bytes[7];
		if (recovery_build != 1 || recovered > 1 || reused > recovered) {
			trial_.LoseAssociation();
			return;
		}
		trial_.ConfirmRecoveryBuild();
		trial_.ToggleInInterval();
		if (recovered) {
			trial_.RecoveredDuringTest();
			if (reused) {
				trial_.ReusedOnPress();
			}
		}
	}

private:
	diagnosis::ToggleTrial& trial_;
	std::uint32_t process_;
	std::uint32_t thread_;
	std::uint32_t ticket_;
};

} // namespace mozkey::recovery
