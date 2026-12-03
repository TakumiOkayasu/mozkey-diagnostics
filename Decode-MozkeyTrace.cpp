// Decodes only the event providers and fields needed by the Mozkey #472
// diagnostic. Windows provider payloads are intentionally never read.
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <ime.h>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <iostream>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

namespace {

constexpr std::size_t kMaxPayloadCharacters = 512;
constexpr std::size_t kUtcTimestampLength = 24;

constexpr GUID kMozkeyProvider = {
	0xfc708a42,
	0x33fe,
	0x4a89,
	{0xa4, 0xb3, 0x89, 0x6a, 0x34, 0xa3, 0x7f, 0xe9}
};
constexpr GUID kWindowsTsfProvider = {
	0x4fba1227,
	0xf606,
	0x4e5f,
	{0xb9, 0xe8, 0xfa, 0xb9, 0xab, 0x57, 0x40, 0xf3}
};
constexpr GUID kWindowsTsfUiProvider = {
	0x4dd778b8,
	0x379c,
	0x4d8c,
	{0xb6, 0x59, 0x51, 0x7a, 0x43, 0xd6, 0xdf, 0x7d}
};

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
	USHORT id;
	std::string_view label;
};

constexpr auto kWindowsTsfEvents = std::to_array<WindowsEvent>({
	{19, "tip.activate.start"}, {20, "tip.activate.stop"},
	{21, "tip.deactivate.start"}, {22, "tip.deactivate.stop"},
	{31, "thread_input_focus.start"}, {32, "thread_input_focus.stop"},
	{33, "global_input_focus.start"}, {34, "global_input_focus.stop"},
	{52, "thread_focus.gain.start"}, {53, "thread_focus.gain.stop"},
	{54, "thread_focus.lose.start"}, {55, "thread_focus.lose.stop"},
	{56, "document_focus.set.start"}, {57, "document_focus.set.stop"},
	{73, "input_profile.activate"}, {74, "input_profile.activate"},
	{75, "input_profile.activate"}, {76, "input_profile.deactivate"},
	{77, "input_profile.deactivate"}, {78, "input_profile.deactivate"},
	{79, "document_focus.change"}, {80, "document_focus.change"},
	{81, "document_focus.change"}, {82, "document_focus.change"},
});

constexpr auto kWindowsTsfUiEvents = std::to_array<WindowsEvent>({
	{213, "context_menu.requested"},
	{214, "context_menu.mode_selected"},
	{215, "context_menu.canceled"},
});

struct Row
{
	std::string_view source;
	std::string_view event;
	std::string details;
};

struct TimestampRange
{
	LARGE_INTEGER first {};
	LARGE_INTEGER last {};

	void Include(LARGE_INTEGER timestamp) {
		const bool is_first_or_earlier = first.QuadPart == 0 || timestamp.QuadPart < first.QuadPart;
		if (is_first_or_earlier) {
			first = timestamp;
		}

		if (timestamp.QuadPart > last.QuadPart) {
			last = timestamp;
		}
	}
};

struct DecodeStats
{
	std::uint64_t mozkey_rows = 0;
	std::uint64_t windows_rows = 0;
	std::uint64_t windows_ui_rows = 0;
	std::uint64_t rejected_mozkey_rows = 0;
	std::uint64_t invalid_timestamps = 0;
	TimestampRange timestamps;
	bool callback_failed = false;
};

enum class DecodeError
{
	kIgnored,
	kInvalidMozkeyPayload
};

using DecodeResult = std::expected<Row, DecodeError>;

bool IsMozkeyField(std::string_view field)
{
	const auto equals = field.find('=');
	if (equals == std::string_view::npos) {
		return false;
	}

	const auto name = field.substr(0, equals);
	const auto text = field.substr(equals + 1);
	const auto text_end = text.data() + text.size();
	std::int32_t value {};
	const auto [end, error] = std::from_chars(text.data(), text_end, value);
	const bool is_integer = error == std::errc{} && end == text_end;

	if (!is_integer) {
		return false;
	}

	if (name == "hr" || name == "session_hr") {
		return true;
	}

	if (name == "schema") {
		return value == 1;
	}

	if (name == "key" || name == "mapped_key") {
		constexpr std::array kToggleKeys {VK_KANJI, VK_OEM_3, VK_DBE_DBCSCHAR, VK_DBE_SBCSCHAR};
		const bool is_unmapped = name == "mapped_key" && value == 0;
		return is_unmapped || std::ranges::contains(kToggleKeys, value);
	}

	return (value == 0 || value == 1) && std::ranges::contains(kMozkeyBooleanFields, name);
}

DecodeResult ReadMozkeyPayload(const EVENT_RECORD& record)
{
	constexpr auto invalid_payload = std::unexpected(DecodeError::kInvalidMozkeyPayload);
	std::array<char16_t, kMaxPayloadCharacters + 1> message {};
	const auto byte_count = record.UserDataLength;
	const bool is_string_only = (record.EventHeader.Flags & EVENT_HEADER_FLAG_STRING_ONLY) != 0;
	const bool has_valid_size = byte_count > sizeof(char16_t) && byte_count <= std::as_bytes(std::span(message)).size() && byte_count % sizeof(char16_t) == 0;

	if (!is_string_only || record.UserData == nullptr || !has_valid_size) {
		return invalid_payload;
	}

	std::memcpy(message.data(), record.UserData, byte_count);
	const auto length = byte_count / sizeof(char16_t) - 1;

	if (message[length] != u'\0') {
		return invalid_payload;
	}

	std::array<char, kMaxPayloadCharacters> payload {};

	for (auto [character, ascii] : std::views::zip(std::span<const char16_t>(message).first(length), payload)) {
		const bool is_printable_ascii = character >= u' ' && character <= u'~';
		if (!is_printable_ascii) {
			return invalid_payload;
		}
		ascii = static_cast<char>(character);
	}

	const std::string_view text(payload.data(), length);
	const auto event_end = text.find(' ');
	const auto event = std::ranges::find(kMozkeyEvents, text.substr(0, event_end));

	if (event == kMozkeyEvents.end()) {
		return invalid_payload;
	}

	const bool has_details = event_end != std::string_view::npos;
	const auto details = has_details ? text.substr(event_end + 1) : std::string_view{};
	const bool has_valid_fields = !details.empty() && std::ranges::all_of(std::views::split(details, ' '), [](auto field) {
		return IsMozkeyField(std::string_view(field));
	});

	if (has_details && !has_valid_fields) {
		return invalid_payload;
	}

	return Row {"mozkey", *event, std::string(details)};
}

DecodeResult ReadWindowsEvent(USHORT id, std::span<const WindowsEvent> events, std::string_view source)
{
	const auto event = std::ranges::find(events, id, &WindowsEvent::id);
	if (event == events.end()) {
		return std::unexpected(DecodeError::kIgnored);
	}
	return Row {source, event->label, {}};
}

DecodeResult DecodeEvent(const EVENT_RECORD& record)
{
	const auto& header = record.EventHeader;
	const auto& provider = header.ProviderId;

	if (IsEqualGUID(provider, kMozkeyProvider)) {
		return ReadMozkeyPayload(record);
	}

	const auto id = header.EventDescriptor.Id;
	if (IsEqualGUID(provider, kWindowsTsfProvider)) {
		return ReadWindowsEvent(id, kWindowsTsfEvents, "windows-tsf-msctf");
	}

	if (IsEqualGUID(provider, kWindowsTsfUiProvider)) {
		return ReadWindowsEvent(id, kWindowsTsfUiEvents, "windows-tsf-ui");
	}
	return std::unexpected(DecodeError::kIgnored);
}

std::optional<UtcTimestampBuffer> ToUtcTimestamp(LARGE_INTEGER timestamp)
{
	if (timestamp.QuadPart <= 0) {
		return {};
	}

	const auto file_time = std::bit_cast<FILETIME>(timestamp.QuadPart);
	SYSTEMTIME time{};
	const bool is_supported_year = FileTimeToSystemTime(&file_time, &time) && time.wYear <= 9999;

	if (!is_supported_year) {
		return {};
	}

	UtcTimestampBuffer utc;
	const auto limit = static_cast<std::ptrdiff_t>(utc.size());
	const auto formatted = std::format_to_n(
		utc.data(), limit, "{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z",
		time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
		time.wSecond, time.wMilliseconds
	);

	if (formatted.size != limit) {
		return {};
	}

	return utc;
}

std::string FormatCsvRow(std::string_view timestamp, const EVENT_HEADER& header, const Row& row)
{
	// All variable strings are either our fixed labels or validated tokens.
	return std::format("{},{},{},{},{},{},{}\n", timestamp, header.ProcessId, header.ThreadId,
		row.source, header.EventDescriptor.Id, row.event, row.details);
}

void PrintEvent(const EVENT_RECORD& record, DecodeStats& stats)
{
	const auto row = DecodeEvent(record);
	if (!row) {
		if (row.error() == DecodeError::kInvalidMozkeyPayload) {
			++stats.rejected_mozkey_rows;
		}
		return;
	}

	const auto& header = record.EventHeader;
	const auto timestamp = ToUtcTimestamp(header.TimeStamp);

	if (!timestamp) {
		++stats.invalid_timestamps;
		return;
	}

	std::cout << FormatCsvRow(std::string_view(*timestamp), header, *row);

	stats.timestamps.Include(header.TimeStamp);

	if (row->source == "mozkey") {
		++stats.mozkey_rows;
	} else {
		++stats.windows_rows;
		if (row->source == "windows-tsf-ui") {
			++stats.windows_ui_rows;
		}
	}
}

void WINAPI OnEvent(EVENT_RECORD* record) noexcept
{
	auto& stats = *static_cast<DecodeStats*>(record->UserContext);

	if (stats.callback_failed) {
		return;
	}
	try {
		PrintEvent(*record, stats);
	} catch (...) {
		// Do not let a C++ exception unwind through the ETW callback boundary.
		stats.callback_failed = true;
	}
}

int DecodeFile(wchar_t* path)
{
	DecodeStats stats {};
	EVENT_TRACE_LOGFILEW logfile {
		.LogFileName = path,
		.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD,
		.EventRecordCallback = OnEvent,
		.Context = &stats,
	};
	const auto handle = OpenTraceW(&logfile);

	if (handle == INVALID_PROCESSTRACE_HANDLE) {
		const auto error = GetLastError();
		std::cerr << std::format("OpenTraceW failed with Windows error {}.\n", error);
		return 1;
	}

	std::cout << "utc,pid,tid,source,event_id,event,details\n";

	std::array handles {handle};
	const ULONG process_error = ProcessTrace(handles.data(), static_cast<ULONG>(handles.size()), nullptr, nullptr);
	const ULONG close_error = CloseTrace(handle);
	const bool trace_read_ok = process_error == ERROR_SUCCESS && close_error == ERROR_SUCCESS;

	if (!trace_read_ok) {
		std::cerr << std::format("ETL read failed (ProcessTrace={}, CloseTrace={}).\n", process_error, close_error);
		return 1;
	}

	if (stats.callback_failed) {
		std::cerr << "An error occurred while decoding or writing an event.\n";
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
		logfile.LogfileHeader.BuffersLost, stats.windows_ui_rows
	);

	const auto end = ToUtcTimestamp(logfile.LogfileHeader.EndTime);
	std::cerr << (end ? std::format("ETL end UTC={}.", std::string_view(*end)) : "ETL end UTC unavailable.") << '\n';

	const auto first = ToUtcTimestamp(stats.timestamps.first);
	const auto last = ToUtcTimestamp(stats.timestamps.last);
	const bool has_timestamp_range = first && last;

	std::cerr << (has_timestamp_range
		? std::format("Decoded UTC range={} to {}.\n", std::string_view(*first), std::string_view(*last))
		: "Decoded UTC range unavailable (no matching rows).")
	<< '\n';

	return 0;
}

template <std::size_t Size>
EVENT_RECORD TestRecord(std::array<char16_t, Size>& message, const GUID& provider = kMozkeyProvider, USHORT id = 0)
{
	return {
		.EventHeader = {.Flags = EVENT_HEADER_FLAG_STRING_ONLY, .ProviderId = provider, .EventDescriptor = {.Id = id}},
		.UserDataLength = static_cast<USHORT>(std::span(message).size_bytes()),
		.UserData = message.data(),
	};
}

int SelfTest()
{
	const auto matches_row = [](const EVENT_RECORD& record, std::string_view source, std::string_view event, std::string_view details = {}) {
		const auto row = DecodeEvent(record);
		return row && row->source == source && row->event == event && row->details == details;
	};
	const auto rejects_payload = [](const EVENT_RECORD& record) {
		const auto row = DecodeEvent(record);
		return !row && row.error() == DecodeError::kInvalidMozkeyPayload;
	};

	auto good = std::to_array(u"tip.keyboard.preserved_result hr=-2147467259 eaten=0 open=1");
	auto no_fields = std::to_array(u"tip.keyboard.down");
	const bool decodes_with_fields = matches_row(TestRecord(good), "mozkey", "tip.keyboard.preserved_result", "hr=-2147467259 eaten=0 open=1");
	const bool decodes_without_fields = matches_row(TestRecord(no_fields), "mozkey", "tip.keyboard.down");

	if (!decodes_with_fields || !decodes_without_fields) {
		std::cerr << "Valid Mozkey payload test failed.\n";
		return 1;
	}

	auto unsafe = std::to_array(u"tip.keyboard.down context=1 untrusted=Alice");
	auto unknown_event = std::to_array(u"UnverifiedText");
	auto unknown_field = std::to_array(u"tip.keyboard.down context=1 untrusted=123");
	auto unfiltered_key = std::to_array(u"tip.keyboard.down key=65");
	auto embedded_null = std::to_array(u"tip.keyboard.down\0 context=1");
	auto empty_details = std::to_array(u"tip.keyboard.down ");
	auto empty_field = std::to_array(u"tip.keyboard.down context=1  open=0");
	auto trailing_space = std::to_array(u"tip.keyboard.down context=1 ");
	auto truncated = TestRecord(good);
	--truncated.UserDataLength;
	auto no_terminator = TestRecord(good);
	no_terminator.UserDataLength -= sizeof(char16_t);

	const std::array malformed {
		TestRecord(unsafe), TestRecord(embedded_null), TestRecord(empty_details),
		TestRecord(empty_field), TestRecord(trailing_space), truncated, no_terminator,
	};

	if (!std::ranges::all_of(malformed, rejects_payload)) {
		std::cerr << "Malformed Mozkey payload test failed.\n";
		return 1;
	}

	const bool unknown_event_rejected = rejects_payload(TestRecord(unknown_event));
	const bool unknown_field_rejected = rejects_payload(TestRecord(unknown_field));
	const bool non_toggle_key_rejected = rejects_payload(TestRecord(unfiltered_key));

	if (!unknown_event_rejected || !unknown_field_rejected || !non_toggle_key_rejected) {
		std::cerr << std::format(
			"Mozkey event/field allowlist test failed (unknown event rejected={}, unknown field rejected={}, non-toggle key rejected={}).\n",
			unknown_event_rejected, unknown_field_rejected, non_toggle_key_rejected
		);

		return 1;
	}

	const auto menu = TestRecord(unsafe, kWindowsTsfUiProvider, 213);
	if (!matches_row(menu, "windows-tsf-ui", "context_menu.requested")) {
		std::cerr << "Windows UI allowlist/metadata-only test failed.\n";
		return 1;
	}

	const auto focus = TestRecord(unsafe, kWindowsTsfProvider, 52);
	if (!matches_row(focus, "windows-tsf-msctf", "thread_focus.gain.start")) {
		std::cerr << "Windows focus allowlist/metadata-only test failed.\n";
		return 1;
	}

	const auto keyboard = TestRecord(unsafe, kWindowsTsfProvider, 89);
	const auto excluded = DecodeEvent(keyboard);
	const bool is_ignored = !excluded && excluded.error() == DecodeError::kIgnored;

	if (!is_ignored) {
		std::cerr << "Windows event exclusion test failed.\n";
		return 1;
	}

	const SYSTEMTIME reference {2026, 12, 0, 2, 1, 2, 3, 4};
	FILETIME file_time {};

	if (!SystemTimeToFileTime(&reference, &file_time)) {
		return 1;
	}

	const LARGE_INTEGER ticks {.QuadPart = std::bit_cast<LONGLONG>(file_time)};
	const auto timestamp = ToUtcTimestamp(ticks);
	const bool utc_matches = timestamp && std::string_view(*timestamp) == "2026-12-02T01:02:03.004Z";
	if (!utc_matches) {
		std::cerr << "UTC timestamp test failed.\n";
		return 1;
	}

	const EVENT_HEADER csv_header {.ThreadId = 34, .ProcessId = 12, .EventDescriptor = {.Id = 213}};
	const auto menu_row = DecodeEvent(menu);
	const bool csv_matches = menu_row && FormatCsvRow(std::string_view(*timestamp), csv_header, *menu_row) == "2026-12-02T01:02:03.004Z,12,34,windows-tsf-ui,213,context_menu.requested,\n";

	if (!csv_matches) {
		std::cerr << "CSV column order or empty details test failed.\n";
		return 1;
	}

	const LARGE_INTEGER later {.QuadPart = ticks.QuadPart + 10000};
	TimestampRange range {};
	range.Include(later);
	range.Include(ticks);

	const bool range_is_ordered = range.first.QuadPart == ticks.QuadPart && range.last.QuadPart == later.QuadPart;

	if (!range_is_ordered) {
		std::cerr << "Out-of-order timestamp range test failed.\n";
		return 1;
	}

	std::cout << "PASS: Mozkey event/field allowlists, malformed payloads, Windows allowlists, UTC timestamps and CSV output.\n";
	return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
	static_assert(sizeof(char16_t) == 2);

	if (argc != 2) {
		std::cerr << "Usage: Decode-MozkeyTrace.exe <trace.etl> | --self-test\n";
		return 2;
	}

	if (std::wstring_view(argv[1]) == L"--self-test") {
		return SelfTest();
	}

	return DecodeFile(argv[1]);
}
