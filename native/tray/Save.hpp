#pragma once

#include "../../resident/TrayReport.hpp"

namespace mozkey::tray {
void Save(const std::filesystem::path& destination, std::vector<std::string> rows,
	const resident::TrayReport& report);
}
