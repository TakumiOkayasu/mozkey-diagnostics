#pragma once

#include "../archive/Archive.hpp"
#include "../diagnosis/Interval.hpp"

namespace mozkey::app {

enum class Retry { Stop, Copy, Save };

[[nodiscard]] archive::Entries Render(const observation::Observation &, const diagnosis::Explanation &, bool complete);

// Closing and copying are separate requests to the privileged process.
// A failed read can still produce a useful report with the user's answer.
[[nodiscard]] bool Complete(const observation::Observation &observation, auto ask,
	auto &recording, auto retry, auto save) {
	while (!recording.Stop()) {
		if (!retry(Retry::Stop)) {
			return false;
		}
	}
	diagnosis::Interval interval {observation};
	bool copied {};
	do {
		copied = recording.Copy();
	} while (!copied && retry(Retry::Copy));
	const bool complete = copied && recording.Decode(interval);
	const auto answer = ask();
	if (!answer) {
		return false;
	}
	const auto entries = Render(observation, interval.Finish(*answer, complete), complete);
	do {
		if (save(entries)) {
			return true;
		}
	} while (retry(Retry::Save));
	return false;
}

} // namespace mozkey::app
