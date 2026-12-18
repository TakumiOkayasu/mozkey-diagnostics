#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <mutex>
#include <optional>
#include <string_view>

namespace {
struct Window {};
struct KeyboardLayout;

struct Message {
	Window* window;
	std::uint32_t id;
	std::uintptr_t wParam;
	std::intptr_t lParam;
	std::uint32_t time;
	int x;
	int y;
	std::uint32_t reserved;
};

struct GuiThreadInfo {
	std::uint32_t size;
	std::uint32_t flags;
	Window* active;
	Window* focus;
	Window* capture;
	Window* menuOwner;
	Window* moveSize;
	Window* caret;
	int left;
	int top;
	int right;
	int bottom;
};

enum class Scenario : int {
	Normal,
	PostRejected,
	PostStalled,
	UnregisterRejected,
	EtwStopRejected,
	StartupRollbackRejected,
	Diagnosis,
	Occupied,
	ReadFailure,
	Tip,
	SplitBurst
};

constexpr std::uint32_t kThreadId = 1;
constexpr std::uint32_t kWmHotkey = 0x0312;
constexpr std::uint32_t kWmStop = 0x8000;
constexpr int kF9 = 9;
constexpr int kF11 = 11;
constexpr unsigned int kF9Mask = 1u << kF9;

std::mutex gate;
std::condition_variable changed;
std::optional<std::uint32_t> queuedMessage;
Scenario scenario = Scenario::Normal;
bool pressed = false;
bool stalled = false;
bool closing = false;
bool waiting = false;
std::atomic_uint registered {0};
std::atomic_int postCalls {0};
std::atomic_int unregisterCalls {0};
thread_local unsigned int owned = 0;
std::uint64_t postTimeMs = 0;
Window foregroundWindow;
Window otherProcess, otherThread, tip;
unsigned int requests = 0;
Window receiver;
bool windowOpen = false;
bool listening = false;
unsigned int registrationAttempts = 0;
struct Device {
	std::uint16_t page, usage;
	std::uint32_t flags;
	Window* target;
};
struct Header {
	std::uint32_t type, size;
	std::uintptr_t device, param;
};
struct Keyboard {
	std::uint16_t scan, flags, reserved, key;
	std::uint32_t message, extra;
};
struct Packet {
	Header header;
	Keyboard keyboard;
};
// Neither key has its expected codes. Include a repeat, both releases,
// then a normal Alt+backquote that must not leak into the first operation.
constexpr Keyboard kBurst[] {
	{0x1c, 1, 0, 0x0d}, // Enter released before the instruction.
	{0x5b, 2, 0, 0x5b}, {0x1a, 0, 0, 0x19}, {0x1a, 0, 0, 0x19},
	{0x1a, 1, 0, 0x19}, {0x5b, 3, 0, 0x5b},
	{0x38, 0, 0, 0x12}, {0x29, 0, 0, 0xc0},
	{0x29, 1, 0, 0xc0}, {0x38, 1, 0, 0x12}
};
unsigned int nextPacket = 0;
// The post-registration focus check crosses a tick. A stray release
// precedes the prompt, then the first make arrives on the prompt tick.
std::uint32_t PromptTick() {
	return scenario == Scenario::SplitBurst ? 0u : ~0u;
}
unsigned focusChecks = 0;
} // namespace

// Match the names and parameter layouts used by the production P/Invoke declarations.
extern "C" {

void Configure(int mode) {
	std::lock_guard lock(gate);
	scenario = static_cast<Scenario>(mode);
	stalled = scenario == Scenario::PostStalled;
}

unsigned int Registrations() {
	return registered.load();
}

int PostCalls() {
	return postCalls.load();
}

int UnregisterCalls() {
	return unregisterCalls.load();
}

std::uint64_t PostTimeMilliseconds() {
	return postTimeMs;
}

std::uint32_t GetCurrentThreadId() {
	return kThreadId;
}

int RegisterHotKey(Window* window, int id, std::uint32_t, std::uint32_t) {
	if (window || (id != kF9 && id != kF11)) {
		errno = 87;
		return 0;
	}
	if (scenario == Scenario::StartupRollbackRejected && id == kF11) {
		errno = 1409;
		return 0;
	}
	const unsigned int bit = 1u << id;
	owned |= bit;
	registered.fetch_or(bit);
	return 1;
}

int UnregisterHotKey(Window* window, int id) {
	++unregisterCalls;
	if (id != kF9 && id != kF11) {
		errno = 87;
		return 0;
	}
	const unsigned int bit = 1u << id;
	const bool rejectsF9 = scenario == Scenario::UnregisterRejected ||
		scenario == Scenario::StartupRollbackRejected;
	if (window || (owned & bit) == 0 || (id == kF9 && rejectsF9)) {
		errno = 5;
		return 0;
	}
	owned &= ~bit;
	registered.fetch_and(~bit);
	return 1;
}

int PeekMessageW(Message* msg, Window* window, std::uint32_t first, std::uint32_t last, std::uint32_t remove) {
	if (!listening || window != &receiver || first != 0xff || last != first || remove != 1 ||
		nextPacket >= std::size(kBurst)) {
		return 0;
	}
	// Separate the first key from the following packets without changing the input.
	static bool paused = false;
	if (scenario == Scenario::SplitBurst && nextPacket == 2 && !paused) {
		paused = true;
		return 0;
	}
	++nextPacket;
	*msg = {window, first, 1, nextPacket, PromptTick() + nextPacket - 2, 0, 0, 0};
	return 1;
}

int GetMessageW(Message* message, Window*, std::uint32_t, std::uint32_t) {
	std::unique_lock lock(gate);
	if (closing) {
		return 0;
	}
	if (!pressed && (registered.load() & kF9Mask) != 0) {
		pressed = true;
		message->id = kWmHotkey;
		message->wParam = kF9;
	} else {
		waiting = true;
		changed.wait(lock, [] { return closing || (queuedMessage.has_value() && !stalled); });
		waiting = false;
		if (closing) {
			changed.notify_all();
			return 0;
		}
		message->id = *queuedMessage;
		message->wParam = 0;
		queuedMessage.reset();
	}
	return 1;
}

int PostThreadMessageW(std::uint32_t threadId, std::uint32_t id, std::uintptr_t, std::intptr_t) {
	// The ETW fixture reads the same boot-relative clock from /proc/uptime.
	timespec timestamp {};
	if (clock_gettime(CLOCK_BOOTTIME, &timestamp) == 0) {
		postTimeMs = static_cast<std::uint64_t>(timestamp.tv_sec) * 1000 +
			static_cast<std::uint64_t>(timestamp.tv_nsec) / 1000000;
	}
	++postCalls;
	if (threadId != kThreadId || id != kWmStop) {
		errno = 1444;
		return 0;
	}
	if (scenario == Scenario::PostRejected || scenario == Scenario::EtwStopRejected) {
		errno = 1816;
		return 0;
	}
	{
		std::lock_guard lock(gate);
		queuedMessage = id;
	}
	changed.notify_one();
	return 1;
}

void ResumeWorker() {
	{
		std::lock_guard lock(gate);
		if (!queuedMessage) {
			queuedMessage = 0;
		}
		stalled = false;
	}
	changed.notify_one();
}

void FinishFixture() {
	std::unique_lock lock(gate);
	closing = true;
	changed.notify_all();
	changed.wait(lock, [] { return !waiting; });
}

Window* GetForegroundWindow() {
	return &foregroundWindow;
}

std::uint32_t GetWindowThreadProcessId(Window* window, std::uint32_t* process) {
	*process = scenario >= Scenario::Diagnosis ? 12 : 0;
	if (window == &otherProcess) {
		*process = 13;
	}
	return window == &otherThread ? 2 : kThreadId;
}

// Present two unrelated message windows before the one owned by the focused thread.
unsigned RegisterWindowMessageW(const char16_t* name) {
	const bool snapshot = std::u16string_view(name) ==
		u"Mozkey.472.FocusSnapshot.v2.{D6229DFA-F7EE-4D79-A935-73E69D63799B}";
	return snapshot ? 0xc472 : 0;
}

Window* FindWindowExW(std::intptr_t parent, Window* after, const char16_t* name, void*) {
	if (parent != -3 || std::u16string_view(name) != u"Mozc Immersive Task Message Window") {
		return nullptr;
	}
	if (!after) {
		return &otherProcess;
	}
	if (after == &otherProcess) {
		return &otherThread;
	}
	return after == &otherThread ? &tip : nullptr;
}

std::intptr_t SendMessageTimeoutW(Window* window, unsigned message, std::uintptr_t phase, std::intptr_t token,
	unsigned, unsigned timeout, std::uintptr_t* response) {
	if (window != &tip || message != 0xc472 || timeout != 250) {
		return 0;
	}
	if (scenario == Scenario::SplitBurst) {
		static std::intptr_t activeToken = 0;
		const bool before = ++requests == 1 && phase == 1 && nextPacket == 0;
		if (before && token > 0 && token <= INT32_MAX) {
			activeToken = token;
		} else if (requests != 2 || phase != 2 || !activeToken || token != activeToken || !nextPacket) {
			return 0;
		}
		*response = 0x472;
		return 1;
	}
	if (phase != 0 || token != 0) {
		return 0;
	}
	// A delivered message with a different response is not an acknowledgement.
	*response = ++requests == 1 ? 0x472 : 0x473;
	return 1;
}

int GetGUIThreadInfo(std::uint32_t, GuiThreadInfo* info) {
	if (info->size != sizeof(*info)) {
		errno = EINVAL;
		return 0;
	}
	if (listening) {
		++focusChecks;
	}
	info->focus = scenario == Scenario::Diagnosis ? &otherThread : &foregroundWindow;
	return 1;
}

int QueryUnbiasedInterruptTime(std::uint64_t* ticks) {
	static std::uint64_t clock {};
	clock += 5000000;
	*ticks = clock;
	return 1;
}

Window* CreateWindowExW(unsigned, const char16_t*, const char16_t*, unsigned,
	int, int, int, int, std::intptr_t parent, void*, void*, void*) {
	windowOpen = parent == -3;
	return windowOpen ? &receiver : nullptr;
}

int DestroyWindow(Window* handle) {
	windowOpen = handle != &receiver;
	return !windowOpen;
}

unsigned GetRegisteredRawInputDevices(Device* devices, unsigned* count, unsigned size) {
	if (size != sizeof(Device)) {
		return ~0u;
	}
	*count = scenario == Scenario::Occupied ? 1 : 0;
	if (devices && *count) {
		devices[0] = {1, 6, 0, &foregroundWindow};
		return 1;
	}
	return 0;
}

int RegisterRawInputDevices(Device* device, unsigned count, unsigned size) {
	++registrationAttempts;
	if (count != 1 || size != sizeof(Device) || device->page != 1 || device->usage != 6) {
		return 0;
	}
	if (device->flags == 1 && !device->target) {
		listening = false;
		return 1;
	}
	listening = device->flags == 0x100 && device->target == &receiver && windowOpen;
	return listening;
}

unsigned GetRawInputDeviceInfoW(std::uintptr_t device, unsigned command, char16_t* buffer, unsigned* count) {
	static constexpr char16_t path[] {u"HID#VID_1234&PID_5678#private-instance"};
	if (device != 42 || command != 0x20000007) {
		return ~0u;
	}
	if (!buffer) {
		*count = std::size(path);
		return 0;
	}
	if (*count < std::size(path)) {
		return ~0u;
	}
	for (unsigned i = 0; i < std::size(path); ++i) {
		buffer[i] = path[i];
	}
	return std::size(path) - 1;
}

unsigned GetRawInputData(std::uintptr_t id, unsigned command, Packet* data, unsigned* size, unsigned header) {
	if (scenario == Scenario::ReadFailure || !id || id > std::size(kBurst) ||
		command != 0x10000003 || header != sizeof(Header) || *size < sizeof(Packet)) {
		return ~0u;
	}
	// Allow both keyboard-only and full RAWINPUT union sizes.
	const unsigned bytes = sizeof(Packet) + (id == 2 ? 8u : 0u);
	if (*size < bytes) {
		return ~0u;
	}
	*data = {{1, bytes, 42u, 1}, kBurst[id - 1]};
	return bytes;
}

unsigned GetTickCount() {
	if (!focusChecks) {
		return PromptTick() - 1;
	}
	return focusChecks == 1 ? PromptTick() : 16u;
}

int RawInputReleased() {
	return !listening && !windowOpen;
}

unsigned RawRegistrationAttempts() {
	return registrationAttempts;
}

KeyboardLayout* GetKeyboardLayout(std::uint32_t thread) {
	return reinterpret_cast<KeyboardLayout*>(thread == 2 ? 0x04110411u : 0x04090409u);
}

} // extern "C"
