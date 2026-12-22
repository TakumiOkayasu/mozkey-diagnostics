#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace resident {

struct DiagnosisOptions {
	std::wstring keyboard;
	std::wstring layout;
	std::wstring target;
	bool encrypt {};
	std::uintptr_t edit_window {};
	std::vector<std::wstring> operations;
};

struct DiagnosisUpdate {
	std::vector<std::wstring> fields;
	std::filesystem::path folder {};
	bool needs_reply {};
};

using DiagnosisExchange = std::function<std::wstring(DiagnosisUpdate)>;

std::filesystem::path FindInstalledPowerShell();
int RunDiagnosticDialog(bool self_test = false);
void RunImmediateGui(const std::filesystem::path &pwsh, const DiagnosisOptions &options,
	const std::atomic_bool &cancelled, const DiagnosisExchange &exchange);

} // namespace resident
