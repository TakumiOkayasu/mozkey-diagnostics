#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <time.h>

typedef struct {
  void *window;
  uint32_t id;
  uintptr_t wparam;
  intptr_t lparam;
  uint32_t time;
  int x, y;
  uint32_t reserved;
} Message;

typedef struct {
  uint32_t size, flags;
  void *active, *focus, *capture, *menu_owner, *move_size, *caret;
  int left, top, right, bottom;
} GuiThreadInfo;

enum Scenario { Normal, PostRejected, PostStalled, UnregisterRejected, EtwStopRejected };
enum { WmHotkey = 0x0312, F9 = 9 };

static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static enum Scenario scenario;
static bool pressed, message_ready, stalled;
static uint32_t queued_message;
static _Atomic unsigned registered;
static _Atomic int post_calls, unregister_calls;
static _Thread_local unsigned owned;

void Configure(int mode) {
  pthread_mutex_lock(&gate);
  scenario = mode;
  pressed = false;
  message_ready = false;
  stalled = mode == PostStalled;
  registered = 0;
  post_calls = 0;
  unregister_calls = 0;
  pthread_mutex_unlock(&gate);
}

unsigned Registrations(void) { return registered; }
int PostCalls(void) { return post_calls; }
int UnregisterCalls(void) { return unregister_calls; }

uint32_t GetCurrentThreadId(void) {
  return 1;
}

int RegisterHotKey(void *window, int id, uint32_t modifiers, uint32_t key) {
  if (window || (id != 9 && id != 11)) {
    errno = 87;
    return 0;
  }
  unsigned bit = 1u << id;
  owned |= bit;
  registered |= bit;
  return 1;
}

int UnregisterHotKey(void *window, int id) {
  unsigned bit = 1u << id;
  ++unregister_calls;
  if (window || !(owned & bit) || (scenario == UnregisterRejected && id == F9)) {
    errno = 5;
    return 0;
  }
  owned &= ~bit;
  registered &= ~bit;
  return 1;
}

int PeekMessageW(Message *message, void *window, uint32_t min, uint32_t max, uint32_t flags) {
  return 0;
}

int GetMessageW(Message *message, void *window, uint32_t min, uint32_t max) {
  pthread_mutex_lock(&gate);
  if (!pressed && (registered & (1u << F9))) {
    pressed = true;
    message->id = WmHotkey;
    message->wparam = F9;
  } else {
    // The fixture must return even if a regression makes Dispose wait indefinitely.
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 5;
    while (!message_ready || stalled) {
      if (pthread_cond_timedwait(&changed, &gate, &deadline) != 0) {
        pthread_mutex_unlock(&gate);
        return 0;
      }
    }
    message->id = queued_message;
    message->wparam = 0;
    message_ready = false;
  }
  pthread_mutex_unlock(&gate);
  return 1;
}

int PostThreadMessageW(uint32_t thread_id, uint32_t id, uintptr_t wparam, intptr_t lparam) {
  ++post_calls;
  if (thread_id != 1 || id != 0x8000) {
    errno = 1444;
    return 0;
  }
  if (scenario == PostRejected || scenario == EtwStopRejected) {
    errno = 1816;
    return 0;
  }
  pthread_mutex_lock(&gate);
  queued_message = id;
  message_ready = true;
  pthread_cond_signal(&changed);
  pthread_mutex_unlock(&gate);
  return 1;
}

void ResumeWorker(void) {
  pthread_mutex_lock(&gate);
  if (!message_ready) {
    queued_message = 0;
    message_ready = true;
  }
  stalled = false;
  pthread_cond_signal(&changed);
  pthread_mutex_unlock(&gate);
}

void *GetForegroundWindow(void) {
  return (void *)1;
}

uint32_t GetWindowThreadProcessId(void *window, uint32_t *process) {
  *process = 0;
  return 1;
}

int GetGUIThreadInfo(uint32_t thread_id, GuiThreadInfo *info) {
  if (info->size != sizeof(*info)) {
    errno = EINVAL;
    return 0;
  }
  info->focus = (void *)1;
  return 1;
}

void *GetKeyboardLayout(uint32_t thread_id) {
  return NULL;
}
