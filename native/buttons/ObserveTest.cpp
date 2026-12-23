#include "../observation/RunTrial.hpp"

#include <stdexcept>

namespace {

using namespace mozkey::observation;
using namespace mozkey::observation::detail;
using namespace std::chrono_literals;

// Deliberately has no keyboard registration, listener, or key query method.
struct Desktop {
	const Focus target {10, 11, 12, 13};
	Session session {1, false};
	std::chrono::milliseconds time {};
	bool other {};
	bool stays {};
	unsigned queries {};

	auto Now() const { return time; }
	mozkey::trace::Timestamp Utc() const { return time; }
	void Pause() { time += 20ms; }
	bool AtTaskbar() const { return !other && time >= 2s && (stays || time < 4s); }
	std::expected<Focus, Failure> Read() const {
		if (other && time >= 2s) {
			return Focus {20, 21, 12, 13};
		}
		if (AtTaskbar()) {
			return std::unexpected(Failure::ProtectedInput);
		}
		return target;
	}
	Reply Snapshot(const Focus&) {
		++queries;
		return Reply::Acknowledged;
	}
	template<Interaction mode>
	auto Trial(bool cancel = false) {
		const Prompts prompts {[] {}, [] {}, [] {}};
		return RunTrial<mode>(*this, target.Select(), {}, prompts, [&] { return cancel && time > 3s; });
	}
};

void Check(bool valid, const char* reason)
{
	if (!valid) { throw std::runtime_error(reason); }
}

} // namespace

int main()
{
	Desktop returns;
	const auto observed = returns.Trial<Interaction::Taskbar>();
	Check(observed && returns.queries == 2 && observed->keys == KeyEvidence::NotObserved,
		"Did not resume after returning from the taskbar");
	Desktop visual;
	Check(!visual.Trial<Interaction::Visual>() && visual.queries == 1, "Left the input field during X observation");
	Desktop away;
	away.stays = true;
	Check(!away.Trial<Interaction::Taskbar>() && away.queries == 1, "Completed without returning to target");
	Desktop changed;
	changed.other = true;
	Check(!changed.Trial<Interaction::Taskbar>() && changed.queries == 1, "Accepted another edit on the same thread");
	Desktop cancel;
	const auto cancelled = cancel.Trial<Interaction::Taskbar>(true);
	Check(!cancelled && cancelled.error() == Failure::Cancelled, "Missed cancellation while at taskbar");
}
