#include "Save.hpp"
#include "../archive/Archive.hpp"

#include <array>
#include <sstream>

namespace mozkey::tray {
void Save(const std::filesystem::path& destination, std::vector<std::string> rows,
	const resident::TrayReport& report)
{
	std::ostringstream json;
	std::ostringstream csv;
	json.exceptions(std::ios::failbit | std::ios::badbit);
	csv.exceptions(std::ios::failbit | std::ios::badbit);
	report.Write(rows, json, csv);
	const std::array entries {
		archive::Entry {"report.json", std::move(json).str()},
		archive::Entry {"timeline.csv", std::move(csv).str()}
	};
	archive::Save(destination, entries);
}
} // namespace mozkey::tray
