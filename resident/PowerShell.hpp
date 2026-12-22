#pragma once

#include <filesystem>
#include <string>

namespace resident {

struct PackageLocation {
	std::wstring fullName;
	std::filesystem::path installed;
};

inline std::filesystem::path FindPowerShell(const std::filesystem::path& programs, auto findPackage) {
	// Do not search the working directory, PATH or user aliases for an elevated interpreter.
	const auto classic = programs / L"PowerShell" / L"7" / L"pwsh.exe";
	std::error_code error;
	if (std::filesystem::exists(classic, error) || error) {
		return classic;
	}

	const auto [fullName, installed] = findPackage(L"Microsoft.PowerShell_8wekyb3d8bbwe");
	// Package registration is per user. Only run from the matching protected install directory.
	if (!fullName.starts_with(L"Microsoft.PowerShell_") || !fullName.ends_with(L"_x64__8wekyb3d8bbwe") ||
		installed.parent_path() != programs / L"WindowsApps" || installed.filename().wstring() != fullName) {
		return {};
	}
	return installed / L"pwsh.exe";
}

} // namespace resident
