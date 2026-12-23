#include "GuidedCore.hpp"
#include "Win32Keys.hpp"

#include <cassert>

using namespace mozkey::guided;
using namespace mozkey::guided::detail;

int main() {
	Keyboard keys;
	Shortcuts hold {keys};
	// A host with pre-existing registrations cannot run the isolated conflict check.
	const auto initial = hold.Install();
	if (initial == Exit::Conflict) {
		return 77;
	}
	assert(initial == Exit::Success);
	assert(hold.Release() == Exit::Success);
	assert(RegisterHotKey(nullptr, 110, Keyboard::kModifiers, VK_F10));
	assert(hold.Install() == Exit::Conflict);
	assert(UnregisterHotKey(nullptr, 110));
	assert(hold.Install() == Exit::Success);
	assert(hold.Release() == Exit::Success);
}
