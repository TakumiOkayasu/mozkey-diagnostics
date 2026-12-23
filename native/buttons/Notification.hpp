#pragma once

#include <cstddef>
#include <span>

namespace mozkey::buttons {

enum class Notification { Other, Invalid, Left, Right, PopupRequest, OpenChange };

[[nodiscard]] Notification Decode(std::span<const std::byte> payload);

} // namespace mozkey::buttons
