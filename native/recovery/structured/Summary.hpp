#pragma once

#include "Payload.hpp"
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
		const auto fields = detail::Decode(bytes);
		if (!process || !thread || !ticket_ || !fields) {
			trial_.LoseAssociation();
			return;
		}
		if (fields->trial != ticket_) {
			return;
		}
		if (!fields->Valid()) {
			trial_.LoseAssociation();
			return;
		}
		trial_.ConfirmRecoveryBuild();
		trial_.ToggleInInterval();
		if (fields->recovered) {
			trial_.RecoveredDuringTest();
			if (fields->reused) {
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
