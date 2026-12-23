#pragma once

#include <filesystem>
#include <span>
#include <stop_token>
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
void Save(const std::filesystem::path& destination, std::span<const Entry> entries,
	std::stop_token stop = {});
// Both encrypted operations require a confirmed UTF-8 password. Never fall back to Save.
void SaveEncrypted(const std::filesystem::path& destination, std::span<const Entry> entries,
	const std::string& password, std::stop_token stop = {});
void Protect(const std::filesystem::path& source, const std::string& password, std::stop_token stop = {});
[[nodiscard]] Entries Read(const std::filesystem::path& archive);

} // namespace mozkey::archive
