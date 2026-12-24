#pragma once

#include "Observation.hpp"

namespace mozkey::observation::detail {

struct Focus {
	std::uintptr_t window;
	std::uintptr_t edit;
	std::uint32_t process;
	std::uint32_t thread;

	[[nodiscard]] Target Select() const { return Target {*this}; }
	[[nodiscard]] bool Matches(const Target &target) const {
		return window == target.window_ && edit == target.edit_ &&
			process == target.process_ && thread == target.thread_;
	}
};

class Session {
public:
	explicit Session(std::uint32_t id, bool expectLock = true) : id_ {id}, expectLock_ {expectLock} {}

	void Lock(std::uint32_t id) {
		if (id == id_) {
			if (restored_ || !expectLock_) {
				interrupted_ = true;
			}
			locked_ = true;
		}
	}
	void Unlock(std::uint32_t id) {
		if (id == id_ && locked_) {
			restored_ = true;
		}
	}
	void Interrupt() { interrupted_ = true; }
	[[nodiscard]] bool Restored() const { return restored_; }
	[[nodiscard]] bool Interrupted() const { return interrupted_; }

private:
	std::uint32_t id_;
	bool expectLock_;
	bool locked_ {};
	bool restored_ {};
	bool interrupted_ {};
};

enum class Key { Alt, Backquote, Ime, Other };

class Keyboard {
public:
	void Press(Key key, std::uintptr_t device);
	void Release(Key key, std::uintptr_t device);
	[[nodiscard]] bool Done() const { return done_; }
	[[nodiscard]] KeyEvidence Evidence() const { return evidence_; }

private:
	void Reject();
	std::uintptr_t device_ {};
	bool done_ {};
	bool alt_ {};
	bool released_ {};
	std::optional<Key> toggle_;
	KeyEvidence evidence_ = KeyEvidence::NotObserved;
};

constexpr bool AfterPrompt(std::uint32_t prompt, std::uint32_t received) {
	return static_cast<std::int32_t>(received - prompt) >= 0;
}

} // namespace mozkey::observation::detail
