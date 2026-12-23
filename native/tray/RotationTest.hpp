#pragma once

#include <filesystem>

// Test-only driver for two consecutive ETW recordings without a desktop hook.
namespace mozkey::tray::test {
void Rotate(const std::filesystem::path &root, void (*emit)(),
	bool (*verify)(const std::filesystem::path &));
}
