#pragma once

#include "../buttons/Operation.hpp"
#include <set>
#include <span>
#include <string_view>

namespace mozkey::app {
struct Options {
	bool interactive {};
	bool encrypt {};
	std::optional<buttons::Operation> button;
	observation::Options observation;
	observation::Selection selection;
};

inline std::optional<Options> Parse(std::span<const std::wstring_view> args) {
	Options result;
	result.observation.locked = true;
	if (args.empty()) {
		result.interactive = true;
		return result;
	}
	result.observation.tip = observation::TipRequest::Disabled;
	std::set<std::wstring_view> seen;
	for (std::size_t i = 0; i < args.size(); ++i) {
		const auto flag = args[i];
		if (!seen.insert(flag).second) {
			return {};
		}
		if (flag == L"-NoLock") {
			result.observation.locked = false;
		} else if (flag == L"-RequireEtw") {
			continue; // ETW is mandatory in the native diagnosis.
		} else if (flag == L"-Encrypt") {
			result.encrypt = true;
		} else if (flag == L"-RecoveryProbe") {
			result.observation.tip = observation::TipRequest::Recovery;
		} else if (flag == L"-TipSnapshot") {
			result.observation.tip = observation::TipRequest::Required;
		} else if (++i == args.size() || args[i].empty() || args[i].starts_with(L"-")) {
			return {};
		} else if (flag == L"-TargetProcess") {
			result.selection.process_name = args[i];
		} else if (flag == L"-Symptom" && args[i] == L"X") {
			result.button = buttons::Operation::ObserveX;
		} else if (!(flag == L"-Action" && args[i] == L"Diagnose") &&
			!(flag == L"-Symptom" && args[i] == L"A")) {
			return {};
		}
	}
	if (seen.contains(L"-RecoveryProbe") && (seen.contains(L"-TipSnapshot") || result.button)) {
		return {};
	}
	if (!seen.contains(L"-Action") || !seen.contains(L"-Symptom")) {
		return {};
	}
	return result;
}
} // namespace mozkey::app
