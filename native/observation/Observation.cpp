#include "ObservationCore.hpp"

namespace mozkey::observation {

Target::Target(const detail::Focus &focus)
	: window_ {focus.window}, edit_ {focus.edit}, process_ {focus.process}, thread_ {focus.thread} {}

bool Observation::Includes(const trace::Event &event) const {
	return process_id == event.process_id && thread_id == event.thread_id &&
		before.start <= event.timestamp && event.timestamp <= after.finish;
}

bool Observation::DuringReturn(const trace::Event &event) const {
	return unlock && process_id == event.process_id && thread_id == event.thread_id &&
		event.timestamp >= *unlock && event.timestamp < *unlock + std::chrono::seconds {5} &&
		event.timestamp < before.start && (!retry || event.timestamp < *retry);
}

namespace detail {

void Keyboard::Reject() {
	evidence_ = KeyEvidence::Ambiguous;
	done_ = true;
}

void Keyboard::Press(Key key, std::uintptr_t device) {
	if (done_) {
		return;
	}
	const bool started = alt_ || toggle_;
	const bool conflicting = toggle_ && key != *toggle_ && (key != Key::Alt || !alt_);
	const bool invalid = key == Key::Other || (key == Key::Backquote && !alt_);
	if (invalid || conflicting || released_ || (started && (!device || device != device_))) {
		Reject();
		return;
	}
	device_ = device;
	evidence_ = KeyEvidence::Incomplete;
	if (key == Key::Alt) {
		alt_ = true;
	} else {
		toggle_ = key;
	}
}

void Keyboard::Release(Key key, std::uintptr_t device) {
	if (done_ || (!alt_ && !toggle_)) {
		return;
	}
	const bool matches = key == Key::Alt ? alt_ : toggle_ == key;
	if (!matches || device != device_) {
		Reject();
		return;
	}
	if (alt_ && toggle_) {
		released_ = true;
		if (key == Key::Alt) {
			alt_ = false;
		} else {
			toggle_.reset();
		}
		return;
	}
	done_ = true;
	if (released_) {
		evidence_ = KeyEvidence::AltToggle;
	} else {
		evidence_ = alt_ ? KeyEvidence::AltOnly : KeyEvidence::SingleToggle;
	}
}

} // namespace detail
} // namespace mozkey::observation
