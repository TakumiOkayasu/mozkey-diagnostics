#pragma once

#include "../diagnosis/Hardware.hpp"

#include "../archive/Archive.hpp"
#include "../diagnosis/Interval.hpp"

namespace mozkey::app {

enum class Retry { Stop, Copy, Save };

[[nodiscard]] archive::Entries Render(const observation::Observation &, const diagnosis::Explanation &, bool complete,
	diagnosis::Hardware hardware = {});

// Closing and copying are separate requests to the privileged process.
// A failed read can still produce a useful report with the user's answer.
[[nodiscard]] bool Publish(auto &recording, auto retry, auto save, auto prepare) {
	while (!recording.Stop()) {
		if (!retry(Retry::Stop)) {
			return false;
		}
	}
	bool copied {};
	do {
		copied = recording.Copy();
	} while (!copied && retry(Retry::Copy));
	const auto entries = prepare(copied);
	if (!entries) {
		return false;
	}
	do {
		if (save(*entries)) {
			return true;
		}
	} while (retry(Retry::Save));
	return false;
}

[[nodiscard]] bool Complete(const observation::Observation &observation, auto ask,
	auto &recording, auto retry, auto save, diagnosis::Hardware hardware = {}) {
	return Publish(recording, retry, save, [&](bool copied) -> std::optional<archive::Entries> {
		diagnosis::Interval interval {observation};
		const bool complete = copied && recording.Decode(interval);
		const auto answer = ask();
		if (!answer) {
			return {};
		}
		return Render(observation, interval.Finish(*answer, complete), complete, hardware);
	});
}

} // namespace mozkey::app
