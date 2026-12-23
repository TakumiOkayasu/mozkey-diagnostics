#include "ManualCore.hpp"

#include <algorithm>
#include <format>
#include <set>
#include <stdexcept>

namespace mozkey::manual::detail {

namespace {
struct Label {
	OperatorResult result;
	std::string_view text;
};
constexpr std::array kResults {
	Label {OperatorResult::Observed, "Observed"}, Label {OperatorResult::Works, "Works"},
	Label {OperatorResult::Fails, "Fails"}, Label {OperatorResult::MenuOpens, "MenuOpens"},
	Label {OperatorResult::NoMenu, "NoMenu"}
};
} // namespace

std::string_view Name(OperatorResult result) {
	if (result == OperatorResult::SymptomConfirmed) {
		return "SymptomConfirmed";
	}
	if (result == OperatorResult::SymptomNotObserved) {
		return "SymptomNotObserved";
	}
	const auto found = std::ranges::find(kResults, result, &Label::result);
	if (found == kResults.end()) {
		throw std::invalid_argument("Invalid operator result");
	}
	return found->text;
}

std::optional<Request> Parse(std::span<const std::wstring_view> args) {
	const auto ascii = [](std::wstring_view value) {
		std::string text;
		for (const auto c : value) {
			text += static_cast<char>(c);
		}
		return text;
	};
	Request request;
	if (args.size() < 2 || args[0] != L"-Action") {
		return std::nullopt;
	}
	if (args[1] == L"Watch") {
		request.action = Action::Watch;
	} else if (args[1] == L"WatchImeX") {
		request.action = Action::WatchImeX;
	} else if (args[1] == L"Record") {
		request.action = Action::Record;
		request.minutes = std::chrono::minutes {20};
	} else if (args[1] == L"Mark") {
		request.action = Action::Mark;
	} else if (args[1] == L"Stop" && args.size() == 2) {
		request.action = Action::Stop;
		return request;
	} else if (args[1] == L"Status" && args.size() == 2) {
		request.action = Action::Status;
		return request;
	} else if (args[1] != L"Snapshot") {
		return std::nullopt;
	}
	const bool watching = request.action != Action::Snapshot && request.action != Action::Mark;
	bool snapshotsOnly = false;
	std::set<std::wstring_view> seen;
	for (std::size_t i = 2; i < args.size();) {
		const auto name = args[i++];
		if (!seen.insert(name).second) {
			return std::nullopt;
		}
		if (name == L"-Encrypt" && request.action != Action::Mark) {
			request.encrypt = true;
			continue;
		}
		if (name == L"-RequireEtw" && watching) {
			request.require_etw = true;
			continue;
		}
		if (name == L"-SnapshotsOnly" && watching) {
			snapshotsOnly = true;
			continue;
		}
		if (i >= args.size()) {
			return std::nullopt;
		}
		const auto value = args[i++];
		if (name == L"-Step" && !watching) {
			if (value.empty() || value.size() > 32 || value.front() == L'-' ||
				value.find_first_not_of(L"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-") != value.npos) {
				return std::nullopt;
			}
			request.step = ascii(value);
		} else if (name == L"-Result" && !watching) {
			const auto outcome = std::ranges::find_if(kResults, [&](const Label &label) {
				return std::ranges::equal(value, label.text);
			});
			if (outcome == kResults.end()) {
				return std::nullopt;
			}
			request.result = outcome->result;
		} else if ((name == L"-DelaySeconds" && !watching) || (name == L"-Minutes" && watching)) {
			if (value.empty() || value.size() > 3 || value.find_first_not_of(L"0123456789") != value.npos) {
				return std::nullopt;
			}
			int number = 0;
			for (auto digit : value) {
				number = number * 10 + digit - L'0';
			}
			if (watching) {
				if (number < 1 || number > 240) {
					return std::nullopt;
				}
				request.minutes = std::chrono::minutes {number};
			} else {
				if (number > 30) {
					return std::nullopt;
				}
				request.delay = std::chrono::seconds {number};
			}
		} else {
			return std::nullopt;
		}
	}
	if (watching && snapshotsOnly == request.require_etw) {
		return std::nullopt;
	}
	return request;
}

std::string Time(Clock::time_point instant, bool jst) {
	using namespace std::chrono;
	const auto time = floor<milliseconds>(instant) + hours {jst ? 9 : 0};
	const auto second = floor<seconds>(time);
	return std::format("{:%FT%T}.{:03}{}", second, (time - second).count(), jst ? "+09:00" : "Z");
}

std::string FileTime(Clock::time_point instant) {
	using namespace std::chrono;
	const auto second = floor<seconds>(instant);
	return std::format("{:%Y%m%d-%H%M%S}{:03}", second, (floor<milliseconds>(instant) - second).count());
}

} // namespace mozkey::manual::detail
