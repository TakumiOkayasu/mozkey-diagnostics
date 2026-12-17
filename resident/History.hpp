#pragma once

#include <cstdint>
#include <deque>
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

inline constexpr unsigned kBackquoteScanCode = 0x29;
inline constexpr unsigned kKanjiKey = 0x19;
inline constexpr unsigned kOem3Key = 0xc0;
inline constexpr unsigned kKeyBreak = 1;

class Toggle {
public:
	bool Accept(
		unsigned virtualKey,
		unsigned scanCode,
		unsigned rawFlags,
		bool altPressed,
		std::uintptr_t deviceHandle
	) {
		const bool toggleKey = virtualKey == kKanjiKey || virtualKey == kOem3Key;
		if (!toggleKey || scanCode != kBackquoteScanCode || rawFlags > kKeyBreak) {
			return false;
		}
		const bool samePress = pressedKey_ == virtualKey && pressedDevice_ == deviceHandle;
		if (rawFlags == kKeyBreak) {
			if (!samePress) {
				return false;
			}
			pressedKey_ = 0;
			return true;
		}
		if (!altPressed || samePress) {
			return false;
		}
		pressedKey_ = virtualKey;
		pressedDevice_ = deviceHandle;
		return true;
	}

private:
	unsigned pressedKey_ {};
	std::uintptr_t pressedDevice_ {};
};

} // namespace resident
