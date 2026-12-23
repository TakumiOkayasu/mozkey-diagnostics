#include "ObservationCore.hpp"

#include <cstdio>
#include <stdexcept>

namespace {
using namespace mozkey::observation;
using namespace mozkey::observation::detail;
using namespace std::chrono_literals;

void Require(bool condition, const char *message) {
	if (!condition) {
		throw std::runtime_error(message);
	}
}

void TestTarget() {
	Focus original {11, 12, 13, 14};
	const auto target = original.Select();
	Require(original.Matches(target), "the selected target should match");
	for (const Focus other : {Focus {11, 15, 13, 14}, Focus {16, 12, 13, 14},
		Focus {11, 12, 17, 14}, Focus {11, 12, 13, 18}}) {
		Require(!other.Matches(target), "another window, field, process or thread must be excluded");
	}
}

void TestSession() {
	Session noLock {7, false};
	noLock.Lock(7);
	Require(noLock.Interrupted(), "a lock during a no-lock trial must abort");
	Session session {7};
	session.Unlock(7);
	session.Lock(8);
	session.Unlock(8);
	Require(!session.Restored(), "foreign lock or unordered unlock");
	session.Lock(7);
	session.Lock(7);
	session.Unlock(8);
	Require(!session.Restored(), "other session's unlock");
	session.Unlock(7);
	session.Unlock(7);
	Require(session.Restored() && !session.Interrupted(), "duplicate notifications should be harmless");
	session.Lock(7);
	Require(session.Interrupted(), "second lock must interrupt the current trial");
}

void TestKeyboard() {
	Keyboard chord;
	chord.Press(Key::Alt, 1);
	chord.Press(Key::Alt, 1);
	chord.Press(Key::Backquote, 1);
	chord.Release(Key::Backquote, 1);
	Require(!chord.Done(), "modifier still held");
	chord.Release(Key::Alt, 1);
	Require(chord.Done() && chord.Evidence() == KeyEvidence::AltToggle, "US chord");
	chord.Press(Key::Other, 1);
	Require(chord.Evidence() == KeyEvidence::AltToggle, "only the first operation counts");

	Keyboard jis;
	jis.Release(Key::Ime, 1);
	jis.Press(Key::Ime, 1);
	jis.Release(Key::Ime, 1);
	Require(jis.Done() && jis.Evidence() == KeyEvidence::SingleToggle, "JIS key on its own");

	Keyboard alt;
	alt.Press(Key::Alt, 1);
	alt.Release(Key::Alt, 1);
	Require(alt.Evidence() == KeyEvidence::AltOnly, "Alt alone is not a toggle");

	Keyboard mixed;
	mixed.Press(Key::Alt, 1);
	mixed.Press(Key::Backquote, 2);
	Require(mixed.Done() && mixed.Evidence() == KeyEvidence::Ambiguous, "different devices");

	Keyboard extra;
	extra.Press(Key::Alt, 1);
	extra.Press(Key::Backquote, 1);
	extra.Press(Key::Ime, 1);
	Require(extra.Done() && extra.Evidence() == KeyEvidence::Ambiguous, "third distinct key");

	Keyboard unused;
	Require(unused.Evidence() == KeyEvidence::NotObserved, "no operation");
	unused.Press(Key::Backquote, 1);
	Require(unused.Done() && unused.Evidence() == KeyEvidence::Ambiguous, "bare backquote");

	Keyboard incomplete;
	incomplete.Press(Key::Ime, 1);
	Require(incomplete.Evidence() == KeyEvidence::Incomplete, "missing release");
	incomplete.Release(Key::Ime, 2);
	Require(incomplete.Evidence() == KeyEvidence::Ambiguous, "wrong release device");

	Keyboard unrelated;
	unrelated.Press(Key::Other, 1);
	unrelated.Press(Key::Ime, 1);
	Require(unrelated.Done() && unrelated.Evidence() == KeyEvidence::Ambiguous, "unrelated first action");
	Require(!AfterPrompt(1, 0xffff'ffffu) && AfterPrompt(0xffff'ffffu, 1), "message clock wraps");
}

void TestIntervals() {
	Observation result {13, 14, {10s, 11s, Reply::Acknowledged}, {20s, 21s, Reply::NoReply},
		Return::Automatic, KeyEvidence::NotObserved, 2s, {}};
	mozkey::trace::Event event {mozkey::trace::Provider::kMozkey, 0, 13, 14, 2s};
	Require(result.DuringReturn(event) && !result.Includes(event), "return must stay outside the operation");
	event.timestamp = 7s;
	Require(!result.DuringReturn(event), "return interval limited to five seconds");
	result.retry = 3s;
	event.timestamp = 3s;
	Require(!result.DuringReturn(event), "exclude manual restoration");
	result.unlock = 9s;
	result.retry.reset();
	event.timestamp = 10s;
	Require(!result.DuringReturn(event) && result.Includes(event), "operation starts at first request");
	event.thread_id = 99;
	Require(!result.Includes(event), "wrong thread");
	event.timestamp = 9s;
	Require(!result.DuringReturn(event), "different return target");
	event.thread_id = 14;
	event.process_id = 99;
	event.timestamp = 12s;
	Require(!result.Includes(event), "wrong process");
	Require(result.before.Includes(11s) && !result.after.Includes(20s), "only acknowledged requests");
}

} // namespace

int main() {
	try {
		TestTarget();
		TestSession();
		TestKeyboard();
		TestIntervals();
	} catch (const std::exception &failure) {
		std::fprintf(stderr, "%s\n", failure.what());
		return 1;
	}
}
