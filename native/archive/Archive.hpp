#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace mozkey::archive {

struct Entry {
	std::string name;
	std::string data;

	bool operator==(const Entry&) const = default;
};

using Entries = std::vector<Entry>;

// Call only after filtering observations for the intended recipient.
void Save(const std::filesystem::path& destination, std::span<const Entry> entries);
[[nodiscard]] Entries Read(const std::filesystem::path& archive);

} // namespace mozkey::archive
