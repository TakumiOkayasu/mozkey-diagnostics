#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace mozkey::trace {

struct WindowsEvent
{
	std::uint16_t id;
	std::string_view label;
};

inline constexpr auto kWindowsTsfEvents = std::to_array<WindowsEvent>({
	{19, "tip.activate.start"}, {20, "tip.activate.stop"},
	{21, "tip.deactivate.start"}, {22, "tip.deactivate.stop"},
	{31, "thread_input_focus.start"}, {32, "thread_input_focus.stop"},
	{33, "global_input_focus.start"}, {34, "global_input_focus.stop"},
	{52, "thread_focus.gain.start"}, {53, "thread_focus.gain.stop"},
	{54, "thread_focus.lose.start"}, {55, "thread_focus.lose.stop"},
	{56, "document_focus.set.start"}, {57, "document_focus.set.stop"},
	{73, "input_profile.activate"}, {74, "input_profile.activate"},
	{75, "input_profile.activate"}, {76, "input_profile.deactivate"},
	{77, "input_profile.deactivate"}, {78, "input_profile.deactivate"},
	{79, "document_focus.change"}, {80, "document_focus.change"},
	{81, "document_focus.change"}, {82, "document_focus.change"},
});

inline constexpr auto kWindowsTsfUiEvents = std::to_array<WindowsEvent>({
	{213, "context_menu.requested"},
	{214, "context_menu.mode_selected"},
	{215, "context_menu.canceled"},
});

template <std::size_t N>
constexpr auto EventIds(const std::array<WindowsEvent, N>& events)
{
	std::array<std::uint16_t, N> ids {};
	std::ranges::transform(events, ids.begin(), &WindowsEvent::id);
	return ids;
}

} // namespace mozkey::trace
