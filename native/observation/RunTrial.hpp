#pragma once

#include "ObservationCore.hpp"

namespace mozkey::observation::detail {

template<class Desktop>
std::expected<Focus, Failure> ConfirmTarget(Desktop &desktop, const Target &target) {
	auto focus = desktop.Read();
	if (focus && !focus->Matches(target)) {
		return std::unexpected(Failure::FocusChanged);
	}
	return focus;
}

template<class Desktop>
std::expected<void, Failure> AwaitReturn(Desktop &desktop, const Target &target, const Options &options,
	const Prompts &prompt, const Cancelled &cancelled, Observation &result) {
	using namespace std::chrono_literals;
	const auto deadline = desktop.Now() + options.lock_timeout;
	prompt.lock();
	while (!desktop.session.Restored()) {
		if (cancelled()) {
			return std::unexpected(Failure::Cancelled);
		}
		if (desktop.Now() >= deadline) {
			return std::unexpected(Failure::LockNotObserved);
		}
		desktop.Pause();
	}

	result.unlock = desktop.Utc();
	result.restoration = Return::Automatic;
	auto limit = desktop.Now() + 5s;
	while (!cancelled()) {
		if (desktop.session.Interrupted()) {
			return std::unexpected(Failure::ObservationInterrupted);
		}
		if (desktop.Now() >= limit) {
			if (result.retry) {
				return std::unexpected(Failure::TargetNotRestored);
			}
			result.retry = desktop.Utc();
			result.restoration = Return::Manual;
			prompt.retry();
			limit = desktop.Now() + 10s;
		}
		const auto focus = ConfirmTarget(desktop, target);
		if (focus) {
			return {};
		}
		desktop.Pause();
	}
	return std::unexpected(Failure::Cancelled);
}

enum class Interaction { Toggle, Visual, Taskbar };

template<Interaction mode = Interaction::Toggle, class Desktop>
std::expected<Observation, Failure> RunTrial(Desktop &desktop, const Target &target, const Options &options,
	const Prompts &prompt, const Cancelled &cancelled) {
	using namespace std::chrono_literals;
	if (cancelled()) {
		return std::unexpected(Failure::Cancelled);
	}
	const auto initial = ConfirmTarget(desktop, target);
	if (!initial) {
		return std::unexpected(initial.error());
	}
	Observation result {initial->process, initial->thread, {}, {}, Return::NoLock, KeyEvidence::NotObserved, {}, {}};
	if (options.locked) {
		if (auto restored = AwaitReturn(desktop, target, options, prompt, cancelled, result); !restored) {
			return std::unexpected(restored.error());
		}
	}
	const auto verify = [&]() -> std::expected<Focus, Failure> {
		if (cancelled()) {
			return std::unexpected(Failure::Cancelled);
		}
		if (desktop.session.Interrupted()) {
			return std::unexpected(Failure::ObservationInterrupted);
		}
		return ConfirmTarget(desktop, target);
	};
	struct Probe {
		Desktop &desktop;
		const Target &target;
		bool pending {};
		~Probe() {
			if constexpr (mode == Interaction::Toggle) {
				if (pending) {
					desktop.CancelProbe(target);
				}
			}
		}
	} probe {desktop, target};
	const auto inquire = [&](Inquiry &query, bool begin) -> std::expected<void, Failure> {
		auto focus = verify();
		if (!focus) {
			return std::unexpected(focus.error());
		}
		query.start = desktop.Utc();
		if (options.tip != TipRequest::Disabled) {
			if constexpr (mode == Interaction::Toggle) {
				query.reply = desktop.Request(*focus, begin);
				if (options.tip == TipRequest::Recovery) {
					// A timed-out begin may still reach the TIP.
					probe.pending = begin ? query.Acknowledged() || query.reply == Reply::NoReply
						: !query.Acknowledged();
				}
			} else {
				query.reply = desktop.Snapshot(*focus);
			}
		}
		query.finish = desktop.Utc();
		if (query.finish < query.start) {
			return std::unexpected(Failure::ObservationInterrupted);
		}
		if (auto checked = verify(); !checked) {
			return std::unexpected(checked.error());
		}
		return {};
	};

	if (auto begin = inquire(result.before, true); !begin) {
		return std::unexpected(begin.error());
	}
	const bool required = options.tip == TipRequest::Required || options.tip == TipRequest::Recovery;
	if (required && !result.before.Acknowledged()) {
		return std::unexpected(Failure::TipNoReply);
	}
	if constexpr (mode == Interaction::Toggle) {
		if (auto acquired = desktop.Listen(); !acquired) {
			return std::unexpected(acquired.error());
		}
		struct Listener {
			Desktop &desktop;
			~Listener() { desktop.StopListening(); }
		} listener {desktop};

		if (auto ready = verify(); !ready) {
			return std::unexpected(ready.error());
		}
		prompt.operate();
		desktop.Arm();
		const auto deadline = desktop.Now() + 10s;
		do {
			if (auto checked = verify(); !checked) {
				return std::unexpected(checked.error());
			}
			desktop.Pause();
			if (desktop.keyboard.Done()) {
				desktop.StopListening();
			}
		} while (desktop.Now() < deadline);
		desktop.StopListening();
		result.keys = desktop.keyboard.Evidence();
	} else {
		prompt.operate();
		const auto deadline = desktop.Now() + 10s;
		do {
			if (cancelled()) {
				return std::unexpected(Failure::Cancelled);
			}
			if (desktop.session.Interrupted()) {
				return std::unexpected(Failure::ObservationInterrupted);
			}
			if constexpr (mode == Interaction::Taskbar) {
				if (desktop.AtTaskbar()) {
					desktop.Pause();
					continue;
				}
			}
			if (const auto current = ConfirmTarget(desktop, target); !current) {
				return std::unexpected(current.error());
			}
			desktop.Pause();
		} while (desktop.Now() < deadline);
	}

	if (auto end = inquire(result.after, false); !end) {
		return std::unexpected(end.error());
	}
	if (result.after.start <= result.before.finish) {
		return std::unexpected(Failure::ObservationInterrupted);
	}
	return result;
}

} // namespace mozkey::observation::detail
