#pragma once
#include "../interop/EtwTraceReader.hpp"

namespace resident {
[[nodiscard]] std::optional<std::string> DecodeRow(const mozkey::trace::Event &event);
}
