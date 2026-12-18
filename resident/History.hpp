#pragma once

#include <algorithm>
#include <compare>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <string_view>
#include <utility>

namespace resident {

enum class Marker { ImeX, Stuck, Works };

inline std::string_view MarkerLabel(Marker marker) {
	switch (marker) {
	case Marker::ImeX:
		return "ime-x";
	case Marker::Stuck:
		return "stuck";
	case Marker::Works:
		return "works";
	}
	return "unknown";
}

inline constexpr std::uint64_t kHistoryMs = 60'000;
inline constexpr std::uint64_t kPostMarkerMs = 10'000;
inline constexpr std::uint64_t kMaxBatchMs = 60'000;
inline constexpr std::size_t kMaxHistoryRows = 8192;

struct History {
	std::deque<std::pair<std::uint64_t, std::string>> rows {};
	std::uint64_t firstMarkerMs {};
	std::uint64_t deadlineMs {};
	bool truncated {};

	void Add(std::uint64_t tickMs, std::string row) {
		if (!deadlineMs) {
			while (!rows.empty() && tickMs - rows.front().first > kHistoryMs) {
				rows.pop_front();
			}
		}
		if (rows.size() >= kMaxHistoryRows) {
			truncated = true;
			rows.pop_front();
		}
		rows.emplace_back(tickMs, std::move(row));
	}

	void Mark(std::uint64_t tickMs, Marker marker, std::string rowPrefix = {}) {
		rowPrefix += MarkerLabel(marker);
		Add(tickMs, std::move(rowPrefix));
		if (!deadlineMs) {
			firstMarkerMs = tickMs;
		}
		deadlineMs = tickMs + kPostMarkerMs;
	}

	bool Due(std::uint64_t tickMs) const {
		if (!deadlineMs) {
			return false;
		}
		const bool batchExpired = tickMs - firstMarkerMs >= kMaxBatchMs;
		return tickMs >= deadlineMs || batchExpired;
	}

	void Reset() { *this = {}; }
};

struct Comparison {
	struct Sample {
		unsigned processId {};
		unsigned threadId {};
		unsigned keyboardLayout {};
	};
	Sample failure {};
	Sample success {};

	std::string_view Observe(
		Marker marker,
		unsigned processId,
		unsigned threadId,
		unsigned keyboardLayout
	) {
		if (marker == Marker::ImeX || !processId || !threadId || !keyboardLayout) {
			return "unknown";
		}
		auto &current = marker == Marker::Stuck ? failure : success;
		const auto &other = marker == Marker::Stuck ? success : failure;
		current = {processId, threadId, keyboardLayout};
		if (processId != other.processId || threadId != other.threadId) {
			return "unknown";
		}
		return keyboardLayout == other.keyboardLayout ? "same" : "changed";
	}
};

inline std::string Model(std::wstring_view devicePath) {
	constexpr std::wstring_view vendorPrefix = L"VID_";
	constexpr std::wstring_view productPrefix = L"&PID_";
	const auto isHexId = [](std::wstring_view id) {
		return id.find_first_not_of(L"0123456789abcdefABCDEF") == id.npos;
	};
	constexpr std::size_t idLength = 4;
	constexpr auto separator = vendorPrefix.size() + idLength;
	constexpr auto productStart = separator + productPrefix.size();
	constexpr auto modelLength = productStart + idLength;
	const auto vendorStart = devicePath.find(vendorPrefix);
	if (vendorStart == devicePath.npos) {
		return "unknown";
	}
	const auto token = devicePath.substr(vendorStart);
	if (token.size() < modelLength) {
		return "unknown";
	}
	if (!token.substr(separator).starts_with(productPrefix)) {
		return "unknown";
	}
	if (token.size() > modelLength) {
		const auto next = token[modelLength];
		if (next != L'#' && next != L'&' && next != L'\0') {
			return "unknown";
		}
	}
	const auto vendor = token.substr(vendorPrefix.size(), idLength);
	const auto product = token.substr(productStart, idLength);
	if (!isHexId(vendor) || !isHexId(product)) {
		return "unknown";
	}
	std::string model {};
	for (const auto ascii : token.substr(0, modelLength)) {
		model.push_back(static_cast<char>(ascii));
	}
	return model;
}

// Keep VK and scan paired. The guided capture in #26 can inspect arbitrary
// remappings, but the resident recorder must not retain other Alt shortcuts.
inline constexpr std::pair<unsigned, unsigned> kToggleKeys[] {
	{0xc0, 0x29}, // VK_OEM_3
	{0x19, 0x29}, // VK_KANJI
	{0x19, 0x1a}, // Remapped VK_KANJI example in #26
	{0xf3, 0x29}, // VK_DBE_SBCSCHAR
	{0xf4, 0x29}, // VK_DBE_DBCSCHAR
};
inline constexpr unsigned kKeyBreak = 1;

class Toggle {
public:
	void RemoveDevice(std::uintptr_t deviceHandle) {
		std::erase_if(held_, [deviceHandle](const auto &entry) {
			return entry.first.device == deviceHandle;
		});
	}

	bool Accept(
		unsigned virtualKey,
		unsigned scanCode,
		unsigned rawFlags,
		bool altPressed,
		std::uintptr_t deviceHandle
	) {
		const bool toggleKey = std::ranges::contains(kToggleKeys, std::pair {virtualKey, scanCode});
		if (!toggleKey || rawFlags > kKeyBreak) {
			return false;
		}
		const Key key {deviceHandle, virtualKey, scanCode};
		if (rawFlags == kKeyBreak) {
			const auto press = held_.extract(key);
			return !press.empty() && press.mapped();
		}
		// Only the first make decides whether to emit either edge.
		const bool first = held_.try_emplace(key, altPressed).second;
		return first && altPressed;
	}

private:
	struct Key {
		std::uintptr_t device {};
		unsigned vk {};
		unsigned scan {};
		auto operator<=>(const Key &) const = default;
	};
	std::map<Key, bool> held_ {};
};

} // namespace resident
