#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace resident {

struct ToggleKey {
	unsigned vk {};
	unsigned scan {};
	std::uintptr_t device {};

	bool operator==(const ToggleKey &) const = default;

	bool IsCandidate() const {
		// Keep VK and scan paired to exclude unrelated Alt shortcuts.
		static constexpr std::pair<unsigned, unsigned> kCandidates[] {
			{0xc0, 0x29}, // VK_OEM_3
			{0x19, 0x29}, // VK_KANJI
			{0x19, 0x1a}, // Remapped VK_KANJI example in #26
			{0xf3, 0x29}, // VK_DBE_SBCSCHAR
			{0xf4, 0x29}, // VK_DBE_DBCSCHAR
		};
		return std::ranges::contains(kCandidates, std::pair {vk, scan});
	}
};

class ToggleFilter {
public:
	std::string_view Observe(ToggleKey key, unsigned flags, auto altDown) {
		constexpr unsigned kMake = 0;
		constexpr unsigned kBreak = 1;
		const bool plainPacket = flags == kMake || flags == kBreak;
		if (!plainPacket || !key.IsCandidate()) {
			return {};
		}

		const auto press = std::ranges::find(held_, key, &Press::key);
		if (flags == kBreak) {
			if (press == held_.end()) {
				return {};
			}
			const bool recorded = press->recorded;
			held_.erase(press);
			return recorded ? "toggle.up" : "";
		}

		// Remember bare keys too. Pressing Alt later must not promote a repeat.
		if (press != held_.end()) {
			return {};
		}
		const bool recorded = altDown();
		held_.push_back({key, recorded});
		return recorded ? "toggle.down" : "";
	}

	// A held key must not turn into a new press or an orphaned release in another field.
	void SuppressHeld() {
		for (auto &press : held_) {
			press.recorded = false;
		}
	}

	void RemoveDevice(std::uintptr_t device) {
		std::erase_if(held_, [device](const Press &press) { return press.key.device == device; });
	}

private:
	struct Press {
		ToggleKey key {};
		bool recorded {};
	};
	std::vector<Press> held_ {};
};

} // namespace resident
