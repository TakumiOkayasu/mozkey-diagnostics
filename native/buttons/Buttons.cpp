#include "Buttons.hpp"
#include "Notification.hpp"

#include <stdexcept>
#include <utility>

#include <nlohmann/json.hpp>

namespace mozkey::buttons {
namespace {

struct Descriptor {
	const char* name;
	const char* positive;
	const char* negative;
};

Descriptor Describe(Operation operation)
{
	switch (operation) {
	case Operation::ObserveX: return {"ObserveX", "Appeared", "Absent"};
	case Operation::ClickLeft: return {"ClickLeft", "Switched", "NoChange"};
	case Operation::Hover: return {"Hover", "Shown", "NotShown"};
	case Operation::ClickRight: return {"ClickRight", "Opened", "NotOpened"};
	}
	std::unreachable();
}

const char* Restoration(observation::Return value)
{
	switch (value) {
	case observation::Return::NoLock: return "NoLock";
	case observation::Return::Automatic: return "Automatic";
	case observation::Return::Manual: return "Manual";
	}
	std::unreachable();
}

} // namespace

void Diagnosis::Add(Operation operation, const observation::Observation& observed, Answer answer)
{
	if (!observed.process_id || !observed.thread_id || observed.before.start > observed.before.finish ||
		observed.before.finish >= observed.after.start || observed.after.start > observed.after.finish ||
		(!trials_.empty() && trials_.back().observed.after.finish >= observed.before.start) || trials_.size() >= 32) {
		throw std::invalid_argument("Invalid button observation");
	}
	trials_.push_back({operation, observed, answer});
}

void Diagnosis::Visit(const trace::Event& event)
{
	if (event.provider != trace::Provider::kMozkey) {
		return;
	}
	for (auto& trial : trials_) {
		const auto& target = trial.observed;
		if (!target.Includes(event) || event.timestamp <= target.before.finish ||
			event.timestamp >= target.after.start) {
			continue;
		}
		switch (Decode(event.mozkey_payload)) {
		case Notification::Left:
			++trial.left;
			trial.click = event.timestamp;
			break;
		case Notification::Right:
			++trial.right;
			trial.click = event.timestamp;
			break;
		case Notification::PopupRequest: trial.popup = event.timestamp; break;
		case Notification::OpenChange: trial.openChange = event.timestamp; break;
		case Notification::Invalid: trial.invalid = true; break;
		case Notification::Other: break;
		}
		return;
	}
}

archive::Entries Diagnosis::Render(bool complete, diagnosis::Hardware hardware) const
{
	using nlohmann::json;
	if (trials_.empty()) {
		throw std::invalid_argument("No observations");
	}
	auto results = json::array();
	for (const auto& trial : trials_) {
		const auto& observed = trial.observed;
		const auto descriptor = Describe(trial.operation);
		const char* answer = trial.answer == Answer::Unknown ? "Unknown" :
			trial.answer == Answer::Yes ? descriptor.positive : descriptor.negative;
		auto facts = json::array();
		const bool both = observed.before.Acknowledged() && observed.after.Acknowledged();
		const bool requested = observed.before.reply != observation::Reply::NotRequested ||
			observed.after.reply != observation::Reply::NotRequested;
		if (both) {
			facts.push_back("BothAnswered");
		}
		// A TIP notification never determines what the operator saw.
		if (!complete || trial.invalid) {
			facts.push_back("IncompleteTrace");
		} else if (trial.left + trial.right > 1) {
			facts.push_back("AmbiguousOperation");
		} else if (trial.operation == Operation::ClickLeft && trial.left) {
			facts.push_back("LeftClickNotified");
			if (trial.openChange > trial.click) {
				facts.push_back("OpenChangeNotified");
			}
		} else if (trial.operation == Operation::ClickRight && trial.right) {
			facts.push_back("RightClickNotified");
			if (trial.popup > trial.click) {
				facts.push_back("PopupRequested");
			}
		}
		results.push_back({
			{"id", results.size() + 1}, {"pairId", nullptr}, {"operation", descriptor.name},
			{"symptom", trial.operation == Operation::ObserveX ? "ImeX" : "ImeButton"},
			{"locked", observed.restoration != observation::Return::NoLock},
			{"status", "Recorded"}, {"answer", answer}, {"method", nullptr}, {"missingReason", nullptr},
			{"win32Available", false}, {"events", nullptr}, {"eventsUnavailableReason", "Win32Unavailable"},
			{"tip", !requested ? "NotRequested" : both ? "Unmatched" : "NoReply"}, {"return", Restoration(observed.restoration)},
			{"facts", std::move(facts)}
		});
	}
	const json capture {
		{"schema", 1}, {"keyboard", Label(hardware.keyboard)}, {"layout", Label(hardware.layout)}, {"target", "External"},
		{"traceComplete", complete}, {"trials", std::move(results)}
	};
	return {{"capture.json", capture.dump(2)}};
}

} // namespace mozkey::buttons
