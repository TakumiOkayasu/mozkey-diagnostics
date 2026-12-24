#pragma once

#include "../archive/Archive.hpp"
#include "../observation/Observation.hpp"

#include <array>
#include <chrono>
#include <optional>
#include <span>
#include <string_view>

namespace mozkey::manual::detail {

using Clock = std::chrono::system_clock;
enum class Action { Snapshot, Watch, WatchImeX, Record, Mark, Status, Stop, FocusSafe };

enum class OperatorResult { Observed, Works, Fails, MenuOpens, NoMenu, SymptomConfirmed, SymptomNotObserved };
std::string_view Name(OperatorResult result);

struct Request {
	Action action = Action::Snapshot;
	std::chrono::seconds delay {5};
	std::chrono::minutes minutes {};
	bool encrypt {};
	std::string step = "snapshot";
	OperatorResult result = OperatorResult::Observed;
	bool require_etw {};
};

std::string Time(Clock::time_point instant, bool jst);
std::string FileTime(Clock::time_point instant);
std::optional<Request> Parse(std::span<const std::wstring_view> args);
archive::Entry Mark(const Request &request, Clock::time_point marked, Clock::time_point read,
	const std::optional<observation::Snapshot> &snapshot, std::uint32_t suffix, bool resultOnly = false);

template<class System>
class Hotkeys {
public:
	explicit Hotkeys(System &keys) : keys_ {keys} {}
	Hotkeys(const Hotkeys &) = delete;
	Hotkeys &operator=(const Hotkeys &) = delete;
	~Hotkeys() { Release(); }

	bool Register(Action action) {
		if (count_ || (action != Action::Watch && action != Action::WatchImeX)) {
			return false;
		}
		for (int number : {8, 9, 11}) {
			if (number == 8 && action == Action::Watch) {
				continue;
			}
			if (!keys_.Register(number)) {
				return false;
			}
			active_[count_++] = number;
		}
		return true;
	}

	bool Release() {
		bool ok = true;
		while (count_) {
			if (!keys_.Unregister(active_[--count_])) {
				ok = false;
			}
		}
		return ok;
	}

private:
	System &keys_;
	std::array<int, 3> active_ {};
	std::size_t count_ {};
};

} // namespace mozkey::manual::detail
