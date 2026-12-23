#pragma once

#include "Guided.hpp"
#include "../manual/ManualCore.hpp"

namespace mozkey::guided::detail {

enum class Scene { Baseline, Stuck, Notepad, Unlock };
enum class Question { Select, Alt, Left, Right, After, Symptom, NoSymptom };
using manual::detail::OperatorResult;

struct Answer {
	Scene scene;
	Question check;
	OperatorResult result = OperatorResult::Observed;
	[[nodiscard]] bool SnapshotRequested() const { return check == Question::After || scene == Scene::Unlock; }
	bool operator==(const Answer &) const = default;
};

template<class Dialog>
wchar_t Choose(Dialog &dialog, Question question) {
	const auto accepted = question == Question::Select ? std::wstring_view {L"BSNQ"} : std::wstring_view {L"YNUQ"};
	for (;;) {
		auto key = dialog.Ask(question);
		if (!key) {
			return L'Q';
		}
		if (key >= L'a' && key <= L'z') {
			key = static_cast<wchar_t>(key - L'a' + L'A');
		}
		if (accepted.contains(key)) {
			return key;
		}
	}
}

template<class Dialog>
void Interview(Dialog &dialog) {
	for (;;) {
		Scene scene;
		switch (Choose(dialog, Question::Select)) {
		case L'B': scene = Scene::Baseline; break;
		case L'S': scene = Scene::Stuck; break;
		case L'N': scene = Scene::Notepad; break;
		default: return;
		}
		for (const auto check : {Question::Alt, Question::Left, Question::Right}) {
			const auto choice = Choose(dialog, check);
			if (choice == L'Q') {
				return;
			}
			if (choice == L'U') {
				continue;
			}
			const bool yes = choice == L'Y';
			const auto result = check == Question::Right
				? (yes ? OperatorResult::MenuOpens : OperatorResult::NoMenu)
				: (yes ? OperatorResult::Works : OperatorResult::Fails);
			if (!dialog.Save({scene, check, result})) {
				return;
			}
		}
		if (!dialog.Wait() || !dialog.Save({scene, Question::After})) {
			return;
		}
	}
}

template<class Dialog>
void FocusSafe(Dialog &dialog) {
	bool answered = false;
	while (const int key = dialog.Hotkey()) {
		if (key == 11) {
			break;
		}
		if (key == 8) {
			if (!dialog.Save({Scene::Baseline, Question::After})) {
				break;
			}
		} else if (key == 9 || key == 10) {
			if (!dialog.Save({Scene::Unlock, key == 9 ? Question::Symptom : Question::NoSymptom})) {
				break;
			}
			answered = true;
		}
	}
	if (!answered) {
		dialog.MissingResult();
	}
}

template<class System>
class Shortcuts {
public:
	explicit Shortcuts(System &system) : system_ {system} {}
	Shortcuts(const Shortcuts &) = delete;
	Shortcuts &operator=(const Shortcuts &) = delete;
	~Shortcuts() { Release(); }

	Exit Install() {
		if (next_ != 8) {
			return Exit::Conflict;
		}
		while (next_ < 12) {
			if (!system_.Register(next_)) {
				return Release() == Exit::Success ? Exit::Conflict : Exit::ReleaseFailed;
			}
			++next_;
		}
		return Exit::Success;
	}

	Exit Release() {
		while (next_ > 8) {
			if (!system_.Unregister(--next_)) {
				status_ = Exit::ReleaseFailed;
			}
		}
		return status_;
	}

private:
	System &system_;
	int next_ = 8;
	Exit status_ = Exit::Success;
};

} // namespace mozkey::guided::detail
