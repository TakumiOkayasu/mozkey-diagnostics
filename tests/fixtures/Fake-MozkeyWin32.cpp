#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <mutex>
#include <optional>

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
	Diagnosis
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

int PeekMessageW(Message*, Window*, std::uint32_t, std::uint32_t, std::uint32_t) {
	return 0;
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

std::uint32_t GetWindowThreadProcessId(Window*, std::uint32_t* process) {
	*process = scenario == Scenario::Diagnosis ? 12 : 0;
	return kThreadId;
}

int GetGUIThreadInfo(std::uint32_t, GuiThreadInfo* info) {
	if (info->size != sizeof(*info)) {
		errno = EINVAL;
		return 0;
	}
	info->focus = &foregroundWindow;
	return 1;
}

int QueryUnbiasedInterruptTime(std::uint64_t* ticks) {
	static std::uint64_t clock {};
	clock += 5000000;
	*ticks = clock;
	return 1;
}

std::int16_t GetAsyncKeyState(int key) {
	return key == 0xA4 || key == 0xC0 ? -32768 : 0;
}

KeyboardLayout* GetKeyboardLayout(std::uint32_t) {
	return nullptr;
}

} // extern "C"
