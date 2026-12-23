#pragma once

#include "../observation/Observation.hpp"
#include "ToggleTrial.hpp"

namespace mozkey::diagnosis {

// Existing FocusSnapshot.v2 events have no operation identifier. Only the two
// synchronous requests can delimit a summary. Never infer the recovery path.
class Interval {
public:
	explicit Interval(observation::Observation target) : target_ {target} {
		if (target.before.Acknowledged() && target.after.Acknowledged()) {
			trial_.AcknowledgeBoth();
		}
	}

	void Visit(const trace::Event &event);
	[[nodiscard]] Explanation Finish(Answer answer, bool complete) const {
		auto trial = trial_;
		if (!complete) {
			trial.Interrupt();
		} else if (target_.recovery_ticket) {
			const auto keys = target_.keys;
			if (keys != observation::KeyEvidence::AltToggle && keys != observation::KeyEvidence::SingleToggle) {
				trial.LoseAssociation();
			}
		} else if (!before_.received || !after_.received || before_.build != after_.build) {
			trial.LoseAssociation();
		} else {
			trial.ConfirmContextPair();
			if (before_.build == Inquiry::Build::Missing) {
				trial.UnknownVersion();
			}
		}
		return trial.Finish(answer);
	}

private:
	struct Inquiry {
		enum class Build { Missing, Baseline, Recovery };
		Build build {};
		bool received {};
	};
	observation::Observation target_;
	ToggleTrial trial_;
	Inquiry before_;
	Inquiry after_;
};

} // namespace mozkey::diagnosis
