#pragma once

#include <utility>

namespace mozkey::diagnosis {

// User declarations only. Neither the active HKL nor the key sequence identifies the hardware.
struct Hardware {
	enum class Keyboard { Unknown, Internal, External };
	enum class Layout { Unknown, US, JIS };
	Keyboard keyboard {};
	Layout layout {};
};

inline const char *Label(Hardware::Keyboard value) {
	switch (value) {
	case Hardware::Keyboard::Unknown: return "Unknown";
	case Hardware::Keyboard::Internal: return "Internal";
	case Hardware::Keyboard::External: return "External";
	}
	std::unreachable();
}

inline const char *Label(Hardware::Layout value) {
	switch (value) {
	case Hardware::Layout::Unknown: return "Unknown";
	case Hardware::Layout::US: return "US";
	case Hardware::Layout::JIS: return "JIS";
	}
	std::unreachable();
}

} // namespace mozkey::diagnosis
