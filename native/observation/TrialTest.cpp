#include "RunTrial.hpp"

#include <cstdio>
#include <stdexcept>

namespace {
using namespace mozkey::observation;
using namespace mozkey::observation::detail;
using namespace std::chrono_literals;

void Check(bool accepted, const char *why) {
	if (!accepted) {
		throw std::runtime_error(why);
	}
}

struct Desktop {
	const Focus field {1, 2, 3, 4};
	Session session {1};
	Keyboard keyboard;
	std::chrono::milliseconds elapsed {};
	std::chrono::milliseconds restored_at {};
	std::optional<std::chrono::milliseconds> protected_at;
	Reply response = Reply::Acknowledged;
	bool locked {};
	bool registered {};
	bool conflict {};
	bool requested {};
	bool no_unlock {};
	int retries {};
	int prompts {};
	int cleanup {};
	int queries {};
	int cancels {};
	std::optional<Reply> end;

	auto Now() const { return elapsed; }
	mozkey::trace::Timestamp Utc() const { return elapsed + 1s; }
	std::expected<Focus, Failure> Read() const {
		if (protected_at && elapsed >= *protected_at) {
			return std::unexpected(Failure::ProtectedInput);
		}
		if (locked && elapsed < restored_at) {
			return std::unexpected(Failure::TargetUnavailable);
		}
		return field;
	}
	void Arm() {}
	void Pause() {
		elapsed += 20ms;
		if (requested && !no_unlock) {
			session.Lock(1);
			session.Unlock(1);
			locked = true;
			requested = false;
		}
		if (registered && prompts) {
			keyboard.Press(Key::Ime, 7);
			keyboard.Release(Key::Ime, 7);
		}
	}
	std::expected<void, Failure> Listen() {
		if (conflict || registered) {
			return std::unexpected(Failure::RegistrationConflict);
		}
		registered = true;
		return {};
	}
	void StopListening() {
		if (registered) {
			++cleanup;
			registered = false;
		}
	}
	void CancelProbe(const Target &) { ++cancels; }
	Reply Request(const Focus &, bool begin) {
		++queries;
		elapsed += 1ms;
		return begin ? response : end.value_or(response);
	}
	Prompts Instructions() {
		return {[this] { requested = true; }, [this] { ++retries; }, [this] {
			Check(registered, "missing keyboard registration");
			++prompts;
		}};
	}
	auto Run(Options options = {}, Cancelled cancelled = [] { return false; }) {
		return RunTrial(*this, field.Select(), options, Instructions(), cancelled);
	}
};

void TestReturn() {
	Desktop automatic;
	automatic.restored_at = 2s;
	const auto clear = automatic.Run({true});
	Check(clear && clear->restoration == Return::Automatic && clear->unlock && !clear->retry, "automatic return");
	Check(clear->keys == KeyEvidence::SingleToggle && automatic.cleanup == 1, "keyboard released");
	Check(automatic.queries == 2 && clear->before.Acknowledged() && clear->after.Acknowledged(), "TIP responses");

	Desktop manual;
	manual.restored_at = 8s;
	const auto clicked = manual.Run({true});
	Check(clicked && clicked->restoration == Return::Manual && clicked->retry && manual.retries == 1, "manual retry");

	Desktop away;
	away.restored_at = 16s;
	Check(away.Run({true}) == std::unexpected(Failure::TargetNotRestored), "no target after manual deadline");
	Check(away.prompts == 0 && !away.registered && !away.queries, "no observation on wrong target");
	Desktop locked;
	locked.no_unlock = true;
	Check(locked.Run({true, TipRequest::Disabled, 1s}) == std::unexpected(Failure::LockNotObserved), "lock deadline");
}

void TestInterruption() {
	Desktop cancelled;
	const auto stopped = cancelled.Run({}, [&] { return cancelled.prompts > 0; });
	Check(stopped == std::unexpected(Failure::Cancelled) && !cancelled.registered, "cancel cleans up");
	Check(cancelled.Run().has_value() && cancelled.cleanup == 2, "can start a new trial after cancellation");
	Desktop unsafe;
	unsafe.protected_at = 500ms;
	Check(unsafe.Run() == std::unexpected(Failure::ProtectedInput) && !unsafe.registered, "discard sensitive trial");
	Check(unsafe.queries == 1, "never query a sensitive field");
	Desktop owner;
	owner.conflict = true;
	Check(owner.Run() == std::unexpected(Failure::RegistrationConflict) && owner.cleanup == 0, "leave foreign listener alone");
	Desktop cli;
	cli.response = Reply::NoReply;
	Check(cli.Run({false, TipRequest::Required}) == std::unexpected(Failure::TipNoReply), "required snapshot failed");
	Check(!cli.prompts && !cli.registered, "no prompt after prerequisite failed");
	Desktop probe;
	probe.response = Reply::Rejected;
	Check(probe.Run({false, TipRequest::Recovery}) == std::unexpected(Failure::TipNoReply),
		"unsupported recovery protocol must stop the trial");
	Check(!probe.prompts && !probe.registered && probe.queries == 1, "no v2 retry after rejected v3");
	const Options recovery {false, TipRequest::Recovery};
	Check(!probe.cancels, "rejected begin must not cancel a different trial");
	Desktop notStarted;
	Check(!notStarted.Run(recovery, [] { return true; }) && !notStarted.cancels, "cancel before begin");
	Desktop timeout;
	timeout.response = Reply::NoReply;
	Check(!timeout.Run(recovery) && timeout.cancels == 1, "timed-out begin may have been delivered");
	Desktop interrupted;
	interrupted.conflict = true;
	Check(!interrupted.Run(recovery) && interrupted.cancels == 1, "release acknowledged begin on conflict");
	Desktop noEnd;
	noEnd.end = Reply::NoReply;
	Check(noEnd.Run(recovery) && noEnd.cancels == 1, "unconfirmed end requires cleanup");
	Desktop finished;
	Check(finished.Run(recovery) && !finished.cancels, "do not send cancel after acknowledged end");
	Desktop gui;
	gui.response = Reply::Unavailable;
	const auto result = gui.Run();
	Check(result && !result->before.Acknowledged() && gui.prompts == 1, "optional snapshot failure retains trial");
	Desktop plain;
	Check(plain.Run({false, TipRequest::Disabled}) && !plain.queries, "no TIP request unless enabled");
}
} // namespace

int main() {
	try {
		TestReturn();
		TestInterruption();
	} catch (const std::exception &error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
