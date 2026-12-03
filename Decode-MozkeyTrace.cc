// Decodes only the event providers and fields needed by the Mozkey #472
// diagnostic. Windows provider payloads are intentionally never read.
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <ime.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>

namespace {

constexpr GUID kMozkeyProvider = {
    0xfc708a42,
    0x33fe,
    0x4a89,
    {0xa4, 0xb3, 0x89, 0x6a, 0x34, 0xa3, 0x7f, 0xe9}};
constexpr GUID kWindowsTsfProvider = {
    0x4fba1227,
    0xf606,
    0x4e5f,
    {0xb9, 0xe8, 0xfa, 0xb9, 0xab, 0x57, 0x40, 0xf3}};
constexpr GUID kWindowsTsfUiProvider = {
    0x4dd778b8,
    0x379c,
    0x4d8c,
    {0xb6, 0x59, 0x51, 0x7a, 0x43, 0xd6, 0xdf, 0x7d}};
constexpr std::size_t kMaxPayloadCharacters = 512;
constexpr std::size_t kUtcTimestampLength = 24;
using UtcTimestampBuffer = std::array<char, kUtcTimestampLength>;

constexpr auto kMozkeyEvents = std::to_array<std::string_view>({
    "tip.lifecycle.activate", "tip.lifecycle.activated",
    "tip.lifecycle.deactivate", "tip.lifecycle.key_sink",
    "tip.lifecycle.langbar", "tip.lifecycle.preserved_key",
    "tip.focus.document", "tip.focus.document_top", "tip.focus.key_sink",
    "tip.focus.thread_lost", "tip.focus.thread_return",
    "tip.keyboard.down", "tip.keyboard.down_result", "tip.keyboard.up",
    "tip.keyboard.up_result", "tip.keyboard.test_down",
    "tip.keyboard.test_down_result", "tip.keyboard.test_up",
    "tip.keyboard.test_up_result", "tip.keyboard.preserved",
    "tip.keyboard.preserved_result", "tip.keyboard.process_result",
    "tip.button.left", "tip.button.right", "tip.button.popup_call",
    "tip.button.popup_return", "tip.mode.context", "tip.mode.focus",
    "tip.mode.edit_request", "tip.mode.edit_session", "tip.mode.edit_result",
    "tip.mode.left_click", "tip.mode.left_click_result", "tip.mode.open_change",
    "tip.mode.server_command",
});
constexpr auto kMozkeyBooleanFields = std::to_array<std::string_view>({
    "closed", "context", "document", "eaten", "foreground", "item_selected",
    "managed", "menu", "open", "owner", "popup_enabled", "scheduled", "sent",
    "server_requested", "succeeded",
});

struct WindowsEvent {
  unsigned id;
  std::string_view label;
};

constexpr auto kWindowsTsfEvents = std::to_array<WindowsEvent>({
    {19, "tip.activate.start"},       {20, "tip.activate.stop"},
    {21, "tip.deactivate.start"},     {22, "tip.deactivate.stop"},
    {31, "thread_input_focus.start"}, {32, "thread_input_focus.stop"},
    {33, "global_input_focus.start"}, {34, "global_input_focus.stop"},
    {52, "thread_focus.gain.start"},  {53, "thread_focus.gain.stop"},
    {54, "thread_focus.lose.start"},  {55, "thread_focus.lose.stop"},
    {56, "document_focus.set.start"}, {57, "document_focus.set.stop"},
    {73, "input_profile.activate"},   {74, "input_profile.activate"},
    {75, "input_profile.activate"},   {76, "input_profile.deactivate"},
    {77, "input_profile.deactivate"}, {78, "input_profile.deactivate"},
    {79, "document_focus.change"},    {80, "document_focus.change"},
    {81, "document_focus.change"},    {82, "document_focus.change"},
});

constexpr auto kWindowsTsfUiEvents = std::to_array<WindowsEvent>({
    {213, "context_menu.requested"},
    {214, "context_menu.mode_selected"},
    {215, "context_menu.canceled"},
});

struct Row {
  std::string_view source;
  std::string event;
  std::string details;
};

struct TimestampRange {
  LARGE_INTEGER first{};
  LARGE_INTEGER last{};

  void Include(LARGE_INTEGER timestamp) {
    if (first.QuadPart == 0 || timestamp.QuadPart < first.QuadPart) {
      first = timestamp;
    }
    if (timestamp.QuadPart > last.QuadPart) {
      last = timestamp;
    }
  }
};

struct DecodeStats {
  unsigned long long mozkey_rows = 0;
  unsigned long long windows_rows = 0;
  unsigned long long windows_ui_rows = 0;
  unsigned long long rejected_mozkey_rows = 0;
  unsigned long long invalid_timestamps = 0;
  TimestampRange timestamps;
};

enum class DecodeResult { kIgnored, kDecoded, kInvalidMozkeyPayload };

bool IsMozkeyField(std::string_view field) {
  const auto equals = field.find('=');
  if (equals == std::string_view::npos) {
    return false;
  }
  const auto name = field.substr(0, equals);
  const auto text = field.substr(equals + 1);
  std::int32_t value;
  const auto [end, error] =
      std::from_chars(text.data(), text.data() + text.size(), value, 10);
  if (error != std::errc{} || end != text.data() + text.size()) {
    return false;
  }
  if (name == "hr" || name == "session_hr") {
    return true;
  }
  if (name == "schema") {
    return value == 1;
  }
  if (name == "key" || name == "mapped_key") {
    return value == VK_KANJI || value == VK_OEM_3 ||
           value == VK_DBE_DBCSCHAR || value == VK_DBE_SBCSCHAR ||
           (name == "mapped_key" && value == 0);
  }
  return (value == 0 || value == 1) &&
         std::ranges::find(kMozkeyBooleanFields, name) !=
             kMozkeyBooleanFields.end();
}

bool ReadMozkeyPayload(const EVENT_RECORD& record, Row& row) {
  static_assert(sizeof(char16_t) == 2);
  std::array<char16_t, kMaxPayloadCharacters + 1> message{};
  if (!(record.EventHeader.Flags & EVENT_HEADER_FLAG_STRING_ONLY) ||
      record.UserData == nullptr || record.UserDataLength <= sizeof(char16_t) ||
      record.UserDataLength > sizeof(message) ||
      record.UserDataLength % sizeof(char16_t) != 0) {
    return false;
  }
  std::memcpy(message.data(), record.UserData, record.UserDataLength);
  const std::size_t length = record.UserDataLength / sizeof(char16_t) - 1;
  if (message[length] != u'\0') {
    return false;
  }
  std::string payload;
  payload.reserve(length);
  for (std::size_t i = 0; i < length; ++i) {
    if (message[i] < u' ' || message[i] > u'~') {
      return false;
    }
    payload.push_back(static_cast<char>(message[i]));
  }

  const std::size_t event_end = payload.find(' ');
  const std::string_view event = std::string_view(payload).substr(0, event_end);
  if (std::ranges::find(kMozkeyEvents, event) == kMozkeyEvents.end()) {
    return false;
  }

  std::string_view details;
  if (event_end != std::string::npos) {
    details = std::string_view(payload).substr(event_end + 1);
    if (details.empty()) {
      return false;
    }
    std::string_view remaining = details;
    while (!remaining.empty()) {
      const std::size_t field_end = remaining.find(' ');
      const std::string_view field = remaining.substr(0, field_end);
      if (!IsMozkeyField(field)) {
        return false;
      }
      if (field_end == std::string_view::npos) {
        break;
      }
      remaining.remove_prefix(field_end + 1);
      if (remaining.empty()) {
        return false;
      }
    }
  }

  row.source = "mozkey";
  row.event = event;
  row.details = details;
  return true;
}

template <std::size_t Size>
bool ReadWindowsEvent(const EVENT_RECORD& record,
                      const std::array<WindowsEvent, Size>& events,
                      std::string_view source, Row& row) {
  for (const WindowsEvent& event : events) {
    if (record.EventHeader.EventDescriptor.Id == event.id) {
      row.source = source;
      row.event = event.label;
      return true;
    }
  }
  return false;
}

DecodeResult DecodeEvent(const EVENT_RECORD& record, Row& row) {
  const GUID& provider = record.EventHeader.ProviderId;
  if (IsEqualGUID(provider, kMozkeyProvider)) {
    return ReadMozkeyPayload(record, row) ? DecodeResult::kDecoded
                                          : DecodeResult::kInvalidMozkeyPayload;
  }
  if (IsEqualGUID(provider, kWindowsTsfProvider) &&
      ReadWindowsEvent(record, kWindowsTsfEvents, "windows-tsf-msctf", row)) {
    return DecodeResult::kDecoded;
  }
  if (IsEqualGUID(provider, kWindowsTsfUiProvider) &&
      ReadWindowsEvent(record, kWindowsTsfUiEvents, "windows-tsf-ui", row)) {
    return DecodeResult::kDecoded;
  }
  return DecodeResult::kIgnored;
}

std::string_view ToUtcTimestamp(LARGE_INTEGER timestamp, UtcTimestampBuffer& utc) {
  if (timestamp.QuadPart <= 0) {
    return {};
  }
  ULARGE_INTEGER ticks;
  ticks.QuadPart = static_cast<ULONGLONG>(timestamp.QuadPart);
  const FILETIME file_time{ticks.LowPart, ticks.HighPart};
  SYSTEMTIME time{};
  if (!FileTimeToSystemTime(&file_time, &time) || time.wYear > 9999) {
    return {};
  }
  const auto limit = static_cast<std::ptrdiff_t>(utc.size());
  const auto formatted = std::format_to_n(
      utc.data(), limit, "{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z",
      time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
      time.wSecond, time.wMilliseconds);
  if (formatted.size != limit) {
    return {};
  }
  return {utc.data(), utc.size()};
}

void WINAPI PrintEvent(EVENT_RECORD* record) {
  auto& stats = *static_cast<DecodeStats*>(record->UserContext);
  Row row;
  const DecodeResult result = DecodeEvent(*record, row);
  if (result == DecodeResult::kIgnored) {
    return;
  }
  if (result == DecodeResult::kInvalidMozkeyPayload) {
    ++stats.rejected_mozkey_rows;
    return;
  }

  UtcTimestampBuffer utc;
  const auto timestamp = ToUtcTimestamp(record->EventHeader.TimeStamp, utc);
  if (timestamp.empty()) {
    ++stats.invalid_timestamps;
    return;
  }

  // All variable strings are either our fixed labels or validated tokens.
  std::cout << timestamp << ',' << record->EventHeader.ProcessId << ','
            << record->EventHeader.ThreadId << ',' << row.source << ','
            << record->EventHeader.EventDescriptor.Id << ',' << row.event
            << ',' << row.details << '\n';
  stats.timestamps.Include(record->EventHeader.TimeStamp);
  if (row.source == "mozkey") {
    ++stats.mozkey_rows;
  } else {
    ++stats.windows_rows;
    if (row.source == "windows-tsf-ui") {
      ++stats.windows_ui_rows;
    }
  }
}

int DecodeFile(wchar_t* path) {
  DecodeStats stats;
  EVENT_TRACE_LOGFILEW logfile{};
  logfile.LogFileName = path;
  logfile.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD;
  logfile.EventRecordCallback = PrintEvent;
  logfile.Context = &stats;
  TRACEHANDLE handle = OpenTraceW(&logfile);
  if (handle == INVALID_PROCESSTRACE_HANDLE) {
    const auto error = GetLastError();
    std::cerr << std::format("OpenTraceW failed with Windows error {}.\n", error);
    return 1;
  }
  std::cout << "utc,pid,tid,source,event_id,event,details\n";
  const ULONG process_error = ProcessTrace(&handle, 1, nullptr, nullptr);
  const ULONG close_error = CloseTrace(handle);
  if (process_error != ERROR_SUCCESS || close_error != ERROR_SUCCESS) {
    std::cerr << std::format(
        "ETL read failed (ProcessTrace={}, CloseTrace={}).\n",
        process_error, close_error);
    return 1;
  }
  if (!std::cout.flush()) {
    std::cerr << "CSV output could not be written.\n";
    return 1;
  }
  std::cerr << std::format(
      "Mozkey rows={}, Windows TSF rows={}, malformed Mozkey rows={}, "
      "invalid timestamps={}, ETW events lost={}, ETW buffers lost={}.\n"
      "Windows TSF UI rows={}.\n",
      stats.mozkey_rows, stats.windows_rows, stats.rejected_mozkey_rows,
      stats.invalid_timestamps, logfile.LogfileHeader.EventsLost,
      logfile.LogfileHeader.BuffersLost, stats.windows_ui_rows);
  UtcTimestampBuffer end_buffer;
  const auto end = ToUtcTimestamp(logfile.LogfileHeader.EndTime, end_buffer);
  if (!end.empty()) {
    std::cerr << std::format("ETL end UTC={}.\n", end);
  } else {
    std::cerr << "ETL end UTC unavailable.\n";
  }
  UtcTimestampBuffer first_buffer;
  UtcTimestampBuffer last_buffer;
  const auto first = ToUtcTimestamp(stats.timestamps.first, first_buffer);
  const auto last = ToUtcTimestamp(stats.timestamps.last, last_buffer);
  if (!first.empty() && !last.empty()) {
    std::cerr << std::format("Decoded UTC range={} to {}.\n", first, last);
  } else {
    std::cerr << "Decoded UTC range unavailable (no matching rows).\n";
  }
  return 0;
}

template <std::size_t Size>
EVENT_RECORD MozkeyRecord(char16_t (&message)[Size]) {
  EVENT_RECORD record{};
  record.EventHeader.ProviderId = kMozkeyProvider;
  record.EventHeader.Flags = EVENT_HEADER_FLAG_STRING_ONLY;
  record.UserDataLength = static_cast<USHORT>(sizeof(message));
  record.UserData = message;
  return record;
}

int SelfTest() {
  Row valid;
  char16_t good[] = u"tip.keyboard.preserved_result hr=-2147467259 eaten=0 open=1";
  if (DecodeEvent(MozkeyRecord(good), valid) != DecodeResult::kDecoded ||
      valid.source != "mozkey" ||
      valid.event != "tip.keyboard.preserved_result" ||
      valid.details != "hr=-2147467259 eaten=0 open=1") {
    std::cerr << "Valid Mozkey payload test failed.\n";
    return 1;
  }

  Row malformed;
  char16_t unsafe[] = u"tip.keyboard.down context=1 untrusted=Alice";
  char16_t unknown_event[] = u"UnverifiedText";
  char16_t unknown_field[] = u"tip.keyboard.down context=1 untrusted=123";
  char16_t unfiltered_key[] = u"tip.keyboard.down key=65";
  char16_t embedded_null[] = u"tip.keyboard.enter\0 context=1";
  auto truncated = MozkeyRecord(good);
  --truncated.UserDataLength;
  auto no_terminator = MozkeyRecord(good);
  no_terminator.UserDataLength -= sizeof(char16_t);
  if (DecodeEvent(MozkeyRecord(unsafe), malformed) !=
          DecodeResult::kInvalidMozkeyPayload ||
      DecodeEvent(MozkeyRecord(embedded_null), malformed) !=
          DecodeResult::kInvalidMozkeyPayload ||
      DecodeEvent(truncated, malformed) !=
          DecodeResult::kInvalidMozkeyPayload ||
      DecodeEvent(no_terminator, malformed) !=
          DecodeResult::kInvalidMozkeyPayload) {
    std::cerr << "Malformed Mozkey payload test failed.\n";
    return 1;
  }
  const bool unknown_event_rejected =
      DecodeEvent(MozkeyRecord(unknown_event), malformed) ==
      DecodeResult::kInvalidMozkeyPayload;
  const bool unknown_field_rejected =
      DecodeEvent(MozkeyRecord(unknown_field), malformed) ==
      DecodeResult::kInvalidMozkeyPayload;
  const bool non_toggle_key_rejected =
      DecodeEvent(MozkeyRecord(unfiltered_key), malformed) ==
      DecodeResult::kInvalidMozkeyPayload;
  if (!unknown_event_rejected || !unknown_field_rejected ||
      !non_toggle_key_rejected) {
    std::cerr << std::format(
        "Mozkey event/field allowlist test failed "
        "(unknown event rejected={}, unknown field rejected={}, "
        "non-toggle key rejected={}).\n",
        unknown_event_rejected, unknown_field_rejected, non_toggle_key_rejected);
    return 1;
  }

  EVENT_RECORD windows{};
  windows.EventHeader.ProviderId = kWindowsTsfUiProvider;
  windows.EventHeader.EventDescriptor.Id = 213;
  windows.UserData = unsafe;
  windows.UserDataLength = sizeof(unsafe);
  Row menu;
  if (DecodeEvent(windows, menu) != DecodeResult::kDecoded ||
      menu.source != "windows-tsf-ui" ||
      menu.event != "context_menu.requested" || !menu.details.empty()) {
    std::cerr << "Windows UI allowlist/metadata-only test failed.\n";
    return 1;
  }
  windows.EventHeader.ProviderId = kWindowsTsfProvider;
  windows.EventHeader.EventDescriptor.Id = 52;
  Row focus;
  if (DecodeEvent(windows, focus) != DecodeResult::kDecoded ||
      focus.source != "windows-tsf-msctf" ||
      focus.event != "thread_focus.gain.start" || !focus.details.empty()) {
    std::cerr << "Windows focus allowlist/metadata-only test failed.\n";
    return 1;
  }
  windows.EventHeader.EventDescriptor.Id = 89;  // Keyboard event details.
  Row excluded;
  if (DecodeEvent(windows, excluded) != DecodeResult::kIgnored ||
      !excluded.details.empty()) {
    std::cerr << "Windows event exclusion test failed.\n";
    return 1;
  }

  const SYSTEMTIME reference{2026, 12, 0, 2, 1, 2, 3, 4};
  FILETIME file_time{};
  if (!SystemTimeToFileTime(&reference, &file_time)) {
    return 1;
  }
  LARGE_INTEGER ticks;
  ticks.LowPart = file_time.dwLowDateTime;
  ticks.HighPart = static_cast<LONG>(file_time.dwHighDateTime);
  UtcTimestampBuffer timestamp;
  if (ToUtcTimestamp(ticks, timestamp) != "2026-12-02T01:02:03.004Z") {
    std::cerr << "UTC timestamp test failed.\n";
    return 1;
  }
  TimestampRange range;
  LARGE_INTEGER later{};
  later.QuadPart = ticks.QuadPart + 10000;
  range.Include(later);
  range.Include(ticks);
  if (range.first.QuadPart != ticks.QuadPart ||
      range.last.QuadPart != later.QuadPart) {
    std::cerr << "Out-of-order timestamp range test failed.\n";
    return 1;
  }
  std::cout
      << R"(PASS: Mozkey event/field allowlists, malformed payloads, Windows allowlists and UTC timestamps.)"
      << '\n';
  return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc != 2) {
    std::cerr << "Usage: Decode-MozkeyTrace.exe <trace.etl> | --self-test\n";
    return 2;
  }
  if (std::wstring_view(argv[1]) == L"--self-test") {
    return SelfTest();
  }
  return DecodeFile(argv[1]);
}
