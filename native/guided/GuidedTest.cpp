#include "GuidedCore.hpp"

#include <cassert>
#include <set>
#include <stdexcept>
#include <vector>

using namespace mozkey::guided;
using namespace mozkey::guided::detail;

struct Script {
	std::wstring keys;
	std::vector<Answer> answers {};
	bool active = true;
	bool missing {};
	unsigned waits {};
	bool saving = true;

	wchar_t Ask(Question question) {
		assert(question == Question::Select || question == Question::Alt ||
			question == Question::Left || question == Question::Right);
		assert(!keys.empty());
		const auto key = keys.front();
		keys.erase(0, 1);
		return key;
	}
	int Hotkey() { return static_cast<int>(Ask(Question::Select)); }
	bool Save(Answer answer) {
		if (saving) {
			answers.push_back(answer);
		}
		return saving;
	}
	bool Wait() {
		++waits;
		return active;
	}
	void MissingResult() { missing = true; }
};

struct Keyboard {
	std::set<int> active {};
	int failRelease {};
	std::vector<int> released {};
	bool Register(int key) { return active.insert(key).second; }
	bool Unregister(int key) {
		released.push_back(key);
		return active.erase(key) && key != failRelease;
	}
};

int main() {
	Script guided {L"?bYnYSuuNnyuUq"};
	Interview(guided);
	assert(guided.waits == 3 && guided.keys.empty());
	assert((guided.answers == std::vector<Answer> {
		{Scene::Baseline, Question::Alt, OperatorResult::Works},
		{Scene::Baseline, Question::Left, OperatorResult::Fails},
		{Scene::Baseline, Question::Right, OperatorResult::MenuOpens},
		{Scene::Baseline, Question::After},
		{Scene::Stuck, Question::Right, OperatorResult::NoMenu},
		{Scene::Stuck, Question::After},
		{Scene::Notepad, Question::Alt, OperatorResult::Works},
		{Scene::Notepad, Question::After}
	}));
	Script quit {L"BYQ"};
	Interview(quit);
	assert(quit.answers.size() == 1 && !quit.answers.front().SnapshotRequested() && !quit.waits);
	Script expired {L"SUUU"};
	expired.active = false;
	Interview(expired);
	assert(expired.answers.empty() && expired.waits == 1);

	Script focus {{7, 8, 9, 10, 11, 9}};
	FocusSafe(focus);
	assert((focus.answers == std::vector<Answer> {
		{Scene::Baseline, Question::After}, {Scene::Unlock, Question::Symptom}, {Scene::Unlock, Question::NoSymptom}
	}));
	assert(!focus.missing && focus.keys.size() == 1);
	Script partial {{8, 11}};
	FocusSafe(partial);
	assert(partial.missing && partial.answers.size() == 1);
	Script cancelled {{9, 11}};
	cancelled.saving = false;
	FocusSafe(cancelled);
	assert(cancelled.missing && cancelled.answers.empty());

	for (int conflict = 8; conflict <= 11; ++conflict) {
		Keyboard keys;
		keys.active.insert(conflict);
		Shortcuts hold {keys};
		assert(hold.Install() == Exit::Conflict);
		assert(keys.active == std::set {conflict});
	}
	Keyboard keys;
	try {
		Shortcuts hold {keys};
		assert(hold.Install() == Exit::Success);
		assert((keys.active == std::set {8, 9, 10, 11}));
		throw std::runtime_error("cancel");
	} catch (const std::runtime_error &) {
		assert(keys.active.empty());
	}
	keys.failRelease = 10;
	keys.released.clear();
	Shortcuts hold {keys};
	assert(hold.Install() == Exit::Success);
	assert(hold.Release() == Exit::ReleaseFailed);
	assert(keys.released.size() == 4 && keys.active.empty());
}
