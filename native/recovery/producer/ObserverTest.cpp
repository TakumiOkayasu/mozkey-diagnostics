// Only the insertion in OnTestKey followed by reuse in OnKey is conclusive.
// A v2 request, thread focus alone, or a callback on another context cannot bind it.
#include <cassert>
#include <cstdint>
#include <optional>

using LPARAM = std::intptr_t;
using WPARAM = std::uintptr_t;
using ULONGLONG = std::uint64_t;
#include "Observer.inc"

int main() {
	TipRecoveryWindow window;
	constexpr auto target = 1;
	constexpr auto instance = 2;
	constexpr auto token = 3;
	constexpr auto key = 0x19;
	const auto begin = [&] { assert(window.Begin(token, target, 100)); };
	const auto test = [&] {
		window.Test(target, key);
		window.Inserted(target, instance);
		window.Return();
	};
	const auto press = [&] {
		window.Press(target, key);
		window.Found(target, instance);
		window.Return();
	};
	const auto finish = [&] { return window.Finish(token, target, 101); };

	begin();
	test();
	window.Cancel(token + 1);
	press();
	assert(finish());
	begin();
	test();
	window.Cancel(token);
	press();
	assert(!finish());
	begin();
	test();
	press();
	assert(finish());
	assert(!finish());
	begin();
	press();
	assert(!finish());
	begin();
	test();
	assert(!finish());
	begin();
	test();
	press();
	assert(!window.Finish(token + 1, target, 101));
	assert(!finish());
	begin();
	test();
	press();
	assert(!window.Finish(token, target + 1, 101));
	begin();
	test();
	press();
	assert(!window.Finish(token, target, 15100));
	begin();
	test();
	window.Press(target, key);
	window.Found(target, instance + 1);
	window.Return();
	assert(!finish());
	begin();
	test();
	window.Press(target + 1, key);
	window.Found(target + 1, instance);
	window.Return();
	assert(!finish());
	begin();
	test();
	window.Press(target, key + 1);
	window.Found(target, instance);
	window.Return();
	assert(!finish());
	begin();
	window.Test(target, key);
	test();
	press();
	assert(!finish());
	begin();
	test();
	press();
	test();
	press();
	assert(!finish());
	begin();
	test();
	window.Cancel();
	press();
	assert(!finish());
	begin();
	assert(!window.Begin(token + 1, target, 110));
	test();
	press();
	assert(!finish());
	begin();
	window.Test(target, key);
	window.Found(target, instance);
	window.Return();
	press();
	assert(!finish());
}
