// Decodes only the event providers and fields needed by the Mozkey #472
// diagnostic. Windows events expose only labels and a fixed service match.
#include "interop/EtwTraceReader.hpp"
#include "interop/EtwEventCatalog.hpp"

#include <algorithm>
#include <array>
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

namespace
{

using mozkey::trace::Event;
using mozkey::trace::kWindowsTsfEvents;
using mozkey::trace::kWindowsTsfUiEvents;
using mozkey::trace::Provider;
using mozkey::trace::Timestamp;
using mozkey::trace::ToUtcTimestamp;
using mozkey::trace::WindowsEvent;

constexpr std::size_t kMaxPayloadCharacters = 512;
constexpr auto sizeof_c16_t = sizeof(char16_t);

enum class PayloadKind
{
	kFields,
	kFocusSnapshot,
	kFocusLangbar,
	kBuild,
	kContextRegistration,
	kContextRecovery,
	kKeyboardObservation
};

struct MozkeyEvent
{
	std::string_view label;
	PayloadKind kind = PayloadKind::kFields;
};

constexpr auto kMozkeyEvents = std::to_array<MozkeyEvent>({
	{"tip.lifecycle.activate"},
	{"tip.lifecycle.activated"},
	{"tip.lifecycle.deactivate"},
	{"tip.lifecycle.key_sink"},
	{"tip.lifecycle.langbar"},
	{"tip.lifecycle.preserved_key"},
	{"tip.context.registered", PayloadKind::kContextRegistration},
	{"tip.context.recovery", PayloadKind::kContextRecovery},
	{"tip.focus.document"},
	{"tip.focus.document_top"},
	{"tip.focus.key_sink"},
	{"tip.focus.langbar", PayloadKind::kFocusLangbar},
	{"tip.focus.snapshot", PayloadKind::kFocusSnapshot},
	{"tip.diagnostic.build", PayloadKind::kBuild},
	{"tip.focus.thread_lost"},
	{"tip.focus.thread_return"},
	{"tip.langbar.icon"},
	{"tip.langbar.update"},
	{"tip.keyboard.down"},
	{"tip.keyboard.down_result"},
	{"tip.keyboard.up"},
	{"tip.keyboard.up_result"},
	{"tip.keyboard.test_down"},
	{"tip.keyboard.test_down_result"},
	{"tip.keyboard.test_up"},
	{"tip.keyboard.test_up_result"},
	{"tip.keyboard.preserved"},
	{"tip.keyboard.preserved_result"},
	{"tip.keyboard.process_result"},
	{"tip.keyboard.observation", PayloadKind::kKeyboardObservation},
	{"tip.button.left"},
	{"tip.button.right"},
	{"tip.button.popup_call"},
	{"tip.button.popup_return"},
	{"tip.mode.context"},
	{"tip.mode.focus"},
	{"tip.mode.edit_request"},
	{"tip.mode.edit_session"},
	{"tip.mode.edit_result"},
	{"tip.mode.left_click"},
	{"tip.mode.left_click_result"},
	{"tip.mode.open_change"},
	{"tip.mode.server_command"},
});

constexpr auto kMozkeyBooleanFields = std::to_array<std::string_view>({
	"closed",
	"context",
	"disabled",
	"document",
	"eaten",
	"enabled",
	"foreground",
	"full_context_menu_enabled",
	"item_selected",
	"managed",
	"menu",
	"open",
	"owner",
	"popup_enabled",
	"scheduled",
	"sent",
	"server_requested",
	"succeeded",
});

struct Row
{
	std::string_view source;
	std::string_view event;
	std::string details;
};

struct TimestampRange
{
	Timestamp first {};
	Timestamp last {};

	void Include(Timestamp timestamp)
	{
		first = first == Timestamp {} ? timestamp : std::min(first, timestamp);
		last = std::max(last, timestamp);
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
};

enum class DecodeError
{
	kIgnored,
	kInvalidMozkeyPayload
};

using DecodeResult = std::expected<Row, DecodeError>;

bool IsMozkeyField(PayloadKind kind, std::string_view field)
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
	const bool is_integer = error == std::errc {} && end == text_end;

	if (!is_integer) {
		return false;
	}

	if (name == "hr" || name == "session_hr") {
		return true;
	}

	if (kind == PayloadKind::kFocusSnapshot && name == "top_hr") {
		return true;
	}

	if (kind == PayloadKind::kFocusLangbar && (name == "compartment_hr" || name == "disabled_value")) {
		return true;
	}

	if (name == "schema") {
		return value == 1;
	}

	if (name == "variant_type") {
		return value >= 0 && value <= UINT16_MAX;
	}

	if (name == "mode") {
		// Mozkey's CompositionMode runs from DIRECT (0) to HALF_KATAKANA (5).
		return value >= 0 && value <= 5;
	}

	if (name == "key" || name == "mapped_key") {
		// The trace schema records Windows virtual-key codes.
		constexpr int kKanjiKey {0x19};
		constexpr int kBacktickKey {0xC0};
		constexpr int kDoubleByteKey {0xF4};
		constexpr int kSingleByteKey {0xF3};
		static constexpr std::array kToggleKeys {kKanjiKey, kBacktickKey, kDoubleByteKey, kSingleByteKey};
		const bool is_unmapped = name == "mapped_key" && value == 0;

		return is_unmapped || std::ranges::contains(kToggleKeys, value);
	}

	return (value == 0 || value == 1) && std::ranges::contains(kMozkeyBooleanFields, name);
}

// Fixed payloads require exactly one bit per field, in the producer's order.
template <std::size_t Size>
std::optional<std::array<bool, Size>> ReadFlags(std::string_view details, const std::string_view (&prefixes)[Size])
{
	std::array<bool, Size> flags {};
	for (auto [prefix, flag] : std::views::zip(prefixes, flags)) {
		if (!details.starts_with(prefix)) {
			return std::nullopt;
		}
		details.remove_prefix(prefix.size());
		if (!details.starts_with('0') && !details.starts_with('1')) {
			return std::nullopt;
		}
		flag = details.front() == '1';
		details.remove_prefix(1);
	}
	if (!details.empty()) {
		return std::nullopt;
	}
	return flags;
}

bool IsValidPayload(PayloadKind kind, std::string_view details)
{
	switch (kind) {
	case PayloadKind::kBuild:
		return ReadFlags(details, {"version=10400 recovery="}).has_value();
	case PayloadKind::kContextRegistration: {
		const auto flags = ReadFlags(details, {"source=", " edit=", " layout="});
		if (!flags) {
			return false;
		}
		const auto [source, edit, layout] = *flags;
		return source || (!edit && !layout);
	}
	case PayloadKind::kContextRecovery: {
		const auto flags = ReadFlags(details, {"document=", " managed="});
		if (!flags) {
			return false;
		}
		const auto [document, managed] = *flags;
		return document || !managed;
	}
	case PayloadKind::kKeyboardObservation: {
		const auto flags = ReadFlags(details, {"tested=", " down=", " preserved=", " toggle="});
		if (!flags) {
			return false;
		}
		const auto [tested, down, preserved, toggle] = *flags;
		return !toggle || tested || down || preserved;
	}
	case PayloadKind::kFields:
	case PayloadKind::kFocusSnapshot:
	case PayloadKind::kFocusLangbar:
		return std::ranges::all_of(std::views::split(details, ' '), [kind](auto field) {
			return IsMozkeyField(kind, std::string_view(field));
		});
	}
	return false;
}

DecodeResult ReadMozkeyPayload(std::span<const std::byte> bytes)
{
	constexpr auto invalid_payload = std::unexpected {DecodeError::kInvalidMozkeyPayload};
	std::array<char16_t, kMaxPayloadCharacters + 1> message {};
	const auto byte_count = bytes.size();
	const bool has_valid_size = byte_count > sizeof_c16_t && byte_count <= std::span {message}.size_bytes() && byte_count % sizeof_c16_t == 0;

	if (!has_valid_size) {
		return invalid_payload;
	}

	std::memcpy(message.data(), bytes.data(), byte_count);
	const auto length = byte_count / sizeof_c16_t - 1;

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
	const auto event = std::ranges::find(kMozkeyEvents, text.substr(0, event_end), &MozkeyEvent::label);

	if (event == kMozkeyEvents.end()) {
		return invalid_payload;
	}

	const bool has_details = event_end != std::string_view::npos;
	const auto details = has_details ? text.substr(event_end + 1) : std::string_view {};

	const bool trailing_separator = has_details && details.empty();
	if (trailing_separator || !IsValidPayload(event->kind, details)) {
		return invalid_payload;
	}

	return Row {"mozkey", event->label, std::string(details)};
}

DecodeResult ReadWindowsEvent(std::uint16_t id, std::span<const WindowsEvent> events, std::string_view source)
{
	const auto event = std::ranges::find(events, id, &WindowsEvent::id);

	if (event == events.end()) {
		return std::unexpected {DecodeError::kIgnored};
	}

	return Row {source, event->label, {}};
}

DecodeResult DecodeEvent(const Event& record)
{
	switch (record.provider) {
	case Provider::kMozkey: return ReadMozkeyPayload(record.mozkey_payload);
	case Provider::kWindowsTsf: {
		auto row = ReadWindowsEvent(record.id, kWindowsTsfEvents, "windows-tsf-msctf");
		if (row && record.mozc_service) {
			row->details = "service=MozcCompatible";
		}
		return row;
	}
	case Provider::kWindowsTsfUi: return ReadWindowsEvent(record.id, kWindowsTsfUiEvents, "windows-tsf-ui");
	}

	return std::unexpected {DecodeError::kIgnored};
}

std::string FormatCsvRow(std::string_view timestamp, const Event& event, const Row& row)
{
	// All variable strings are either our fixed labels or validated tokens.
	return std::format(
		"{},{},{},{},{},{},{}\n",
		timestamp, event.process_id, event.thread_id,
		row.source, event.id, row.event, row.details
	);
}

void PrintEvent(const Event& record, DecodeStats& stats)
{
	const auto row = DecodeEvent(record);

	if (!row) {
		if (row.error() == DecodeError::kInvalidMozkeyPayload) {
			++stats.rejected_mozkey_rows;
		}
		return;
	}

	const auto timestamp = ToUtcTimestamp(record.timestamp);

	if (!timestamp) {
		++stats.invalid_timestamps;
		return;
	}

	std::cout << FormatCsvRow(std::string_view {*timestamp}, record, *row);

	stats.timestamps.Include(record.timestamp);

	if (record.provider == Provider::kMozkey) {
		++stats.mozkey_rows;
	} else {
		++stats.windows_rows;
		if (record.provider == Provider::kWindowsTsfUi) {
			++stats.windows_ui_rows;
		}
	}
}

int DecodeFile(const std::filesystem::path& path)
{
	DecodeStats stats {};
	const auto summary = mozkey::trace::ReadTrace(
		path,
		[] { std::cout << "utc,pid,tid,source,event_id,event,details\n"; },
		[&stats](const Event &event) { PrintEvent(event, stats); }
	);

	if (!summary) {
		std::cerr << summary.error();
		return 1;
	}

	if (!std::cout.flush()) {
		std::cerr << "CSV output could not be written.\n";
		return 1;
	}

	std::cerr << std::format(
		"Mozkey rows={}, Windows TSF rows={}, malformed Mozkey rows={}, invalid timestamps={}, ETW events lost={}, ETW buffers lost={}. Windows TSF UI rows={}.\n",
		stats.mozkey_rows, stats.windows_rows, stats.rejected_mozkey_rows, stats.invalid_timestamps, summary->events_lost, summary->buffers_lost, stats.windows_ui_rows
	);

	const auto end = ToUtcTimestamp(summary->end_time);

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
Event TestRecord(const std::array<char16_t, Size>& message, Provider provider = Provider::kMozkey, std::uint16_t id = 0)
{
	return Event {
		.provider = provider,
		.id = id,
		.mozkey_payload = std::as_bytes(std::span {message}),
	};
}

int SelfTest()
{
	const auto matches_row = [](const Event& record, std::string_view source, std::string_view event, std::string_view details = {}) {
		const auto row = DecodeEvent(record);
		return row && row->source == source && row->event == event && row->details == details;
	};
	const auto rejects_payload = [](const Event& record) {
		const auto row = DecodeEvent(record);
		return !row && row.error() == DecodeError::kInvalidMozkeyPayload;
	};

	// Registering without sinks still creates a context. Recovery also requires an attached document.
	const auto matches_outcome = [&](std::string_view event, std::string_view details) {
		const auto text = std::format("{} {}", event, details);
		const std::u16string message(text.begin(), text.end());
		const Event record {
			.provider = Provider::kMozkey,
			.id = 0,
			.mozkey_payload = std::as_bytes(std::span {message.c_str(), message.size() + 1}),
		};
		return matches_row(record, "mozkey", event, details);
	};
	constexpr std::string_view registered {"tip.context.registered"};
	constexpr std::string_view recovery_event {"tip.context.recovery"};
	if (!matches_outcome(registered, "source=0 edit=0 layout=0") ||
		!matches_outcome(registered, "source=1 edit=0 layout=0") ||
		!matches_outcome(registered, "source=1 edit=0 layout=1") ||
		!matches_outcome(registered, "source=1 edit=1 layout=0") ||
		!matches_outcome(registered, "source=1 edit=1 layout=1") ||
		!matches_outcome(recovery_event, "document=0 managed=0") ||
		!matches_outcome(recovery_event, "document=1 managed=0") ||
		!matches_outcome(recovery_event, "document=1 managed=1")) {
		std::cerr << "Context outcome lost or changed.\n";
		return 1;
	}

	auto good = std::to_array(u"tip.keyboard.preserved_result hr=-2147467259 eaten=0 open=1");
	auto no_fields = std::to_array(u"tip.keyboard.down");
	const bool decodes_with_fields = matches_row(TestRecord(good), "mozkey", "tip.keyboard.preserved_result", "hr=-2147467259 eaten=0 open=1");
	const bool decodes_without_fields = matches_row(TestRecord(no_fields), "mozkey", "tip.keyboard.down");

	if (!decodes_with_fields || !decodes_without_fields) {
		std::cerr << "Valid Mozkey payload test failed.\n";
		return 1;
	}

	// Distinguish a completed observation with no callback from an unrecognized
	// press or a toggle delivered exclusively through OnPreservedKey.
	constexpr std::string_view observation {"tip.keyboard.observation"};
	const auto silent = std::to_array(u"tip.keyboard.observation tested=0 down=0 preserved=0 toggle=0");
	const auto other = std::to_array(u"tip.keyboard.observation tested=1 down=1 preserved=0 toggle=0");
	const auto preserved = std::to_array(u"tip.keyboard.observation tested=0 down=0 preserved=1 toggle=1");
	if (!matches_row(TestRecord(silent), "mozkey", observation, "tested=0 down=0 preserved=0 toggle=0") ||
		!matches_row(TestRecord(other), "mozkey", observation, "tested=1 down=1 preserved=0 toggle=0") ||
		!matches_row(TestRecord(preserved), "mozkey", observation, "tested=0 down=0 preserved=1 toggle=1")) {
		std::cerr << "Keyboard observation lost or changed.\n";
		return 1;
	}

	// Fixed payloads must not leak extra fields, even those allowed in legacy events.
	static constexpr auto invalid_payloads = std::to_array<std::u16string_view>({
		u"tip.context.registered source=0 edit=1 layout=0",
		u"tip.context.registered source=0 edit=0 layout=1",
		u"tip.context.registered source=0 edit=1 layout=1",
		u"tip.context.registered source=1 layout=0 edit=1",
		u"tip.context.registered source=1 edit=1 edit=1",
		u"tip.context.registered source=1 edit=1",
		u"tip.context.registered source=1 edit=2 layout=1",
		u"tip.context.recovery document=0 managed=1",
		u"tip.context.recovery document=1 managed=01",
		u"tip.context.recovery document=1 managed=1 key=25",
		u"tip.context.registered",
		u"tip.context.recovery document=1 managed=",
		u"tip.context.recovery document=1 managed=0 ",
		u"tip.context.recovery",
		u"tip.keyboard.observation",
		u"tip.keyboard.observation tested=0 down=0 preserved=0",
		u"tip.keyboard.observation tested=0 down=0 preserved=0 toggle=1",
		u"tip.keyboard.observation tested=1 down=1 down=0 toggle=1",
		u"tip.keyboard.observation down=1 tested=1 preserved=0 toggle=0",
		u"tip.keyboard.observation tested=1 down=2 preserved=0 toggle=1",
		u"tip.keyboard.observation tested=01 down=0 preserved=0 toggle=0",
		u"tip.keyboard.observation tested=1 down=1 preserved=0 toggle=1 key=25",
		u"tip.keyboard.observation tested=1 down=1 preserved=0 toggle=1 text=Alice",
		u"tip.keyboard.down tested=1",
	});
	for (const auto payload : invalid_payloads) {
		const Event record {
			.provider = Provider::kMozkey,
			.id = 0,
			.mozkey_payload = std::as_bytes(std::span {payload.data(), payload.size() + 1}),
		};
		if (!rejects_payload(record)) {
			std::cerr << "Invalid Mozkey payload accepted.\n";
			return 1;
		}
	}

	auto update_icon = std::to_array(u"tip.langbar.update enabled=0 mode=1");
	auto read_icon = std::to_array(u"tip.langbar.icon disabled=1 hr=0");
	auto focus_decision = std::to_array(
		u"tip.focus.langbar hr=0 document=1 context=1 managed=0 "
		u"compartment_hr=0 variant_type=3 disabled_value=-1 disabled=1"
	);
	const bool decodes_focus_decision = matches_row(
		TestRecord(focus_decision),
		"mozkey",
		"tip.focus.langbar",
		"hr=0 document=1 context=1 managed=0 compartment_hr=0 variant_type=3 disabled_value=-1 disabled=1"
	);
	const bool decodes_update_icon = matches_row(
		TestRecord(update_icon),
		"mozkey",
		"tip.langbar.update",
		"enabled=0 mode=1"
	);
	const bool decodes_read_icon = matches_row(
		TestRecord(read_icon),
		"mozkey",
		"tip.langbar.icon",
		"disabled=1 hr=0"
	);

	if (!decodes_focus_decision || !decodes_update_icon || !decodes_read_icon) {
		std::cerr << "Language bar diagnostic payload test failed.\n";
		return 1;
	}

	/*
	 * Context-menu availability payload test.
	 * Expected: preserve full-menu availability and legacy popup fields verbatim.
	 * The result is checked through the same decoder used for captured events.
	 */
	auto full_menu = std::to_array(u"tip.button.right full_context_menu_enabled=1");
	auto restricted_menu = std::to_array(u"tip.button.right full_context_menu_enabled=0");
	auto legacy_menu = std::to_array(u"tip.button.right popup_enabled=0");
	const bool decodes_menu =
		matches_row(TestRecord(full_menu), "mozkey", "tip.button.right", "full_context_menu_enabled=1") &&
		matches_row(TestRecord(restricted_menu), "mozkey", "tip.button.right", "full_context_menu_enabled=0") &&
		matches_row(TestRecord(legacy_menu), "mozkey", "tip.button.right", "popup_enabled=0");

	if (!decodes_menu) {
		std::cerr << "Context-menu availability payload test failed.\n";
		return 1;
	}

	// Only pinned builds can identify themselves. Do not pass arbitrary version strings through.
	const auto stock = std::to_array(u"tip.diagnostic.build version=10400 recovery=0");
	const auto recovery = std::to_array(u"tip.diagnostic.build version=10400 recovery=1");
	const auto unsupported = std::to_array(u"tip.diagnostic.build version=10400 recovery=2");
	const auto extra = std::to_array(u"tip.diagnostic.build version=10400 recovery=1 hr=0");
	if (!matches_row(TestRecord(stock), "mozkey", "tip.diagnostic.build", "version=10400 recovery=0") ||
		!matches_row(TestRecord(recovery), "mozkey", "tip.diagnostic.build", "version=10400 recovery=1") ||
		!rejects_payload(TestRecord(unsupported)) || !rejects_payload(TestRecord(extra))) {
		std::cerr << "Diagnostic build identity test failed.\n";
		return 1;
	}

	auto focus_snapshot = std::to_array(
		u"tip.focus.snapshot hr=0 document=1 top_hr=0 context=1 managed=0"
	);

	if (
		!matches_row(
			TestRecord(focus_snapshot),
			"mozkey", "tip.focus.snapshot",
			"hr=0 document=1 top_hr=0 context=1 managed=0"
	)) {
		std::cerr << "On-demand focus snapshot payload test failed.\n";
		return 1;
	}

	auto failed_top = std::to_array(u"tip.focus.snapshot hr=0 document=1 top_hr=-2147467259 context=0 managed=0");
	if (!matches_row(TestRecord(failed_top), "mozkey", "tip.focus.snapshot",
		"hr=0 document=1 top_hr=-2147467259 context=0 managed=0")) {
		std::cerr << "GetTop failure was dropped.\n";
		return 1;
	}

	auto unsafe = std::to_array(u"tip.keyboard.down context=1 untrusted=Alice");
	auto misplaced_status = std::to_array(u"tip.keyboard.down top_hr=0");
	auto invalid_status = std::to_array(u"tip.focus.snapshot top_hr=2147483648");
	auto unknown_event = std::to_array(u"UnverifiedText");
	auto unknown_field = std::to_array(u"tip.keyboard.down context=1 untrusted=123");
	auto unfiltered_key = std::to_array(u"tip.keyboard.down key=65");
	auto invalid_variant_type = std::to_array(u"tip.focus.langbar variant_type=65536");
	auto invalid_mode = std::to_array(u"tip.langbar.update mode=6");
	auto invalid_menu = std::to_array(u"tip.button.right full_context_menu_enabled=2");
	auto embedded_null = std::to_array(u"tip.keyboard.down\0 context=1");
	auto empty_details = std::to_array(u"tip.keyboard.down ");
	auto empty_field = std::to_array(u"tip.keyboard.down context=1  open=0");
	auto trailing_space = std::to_array(u"tip.keyboard.down context=1 ");
	auto truncated = TestRecord(good);
	auto no_terminator = TestRecord(good);

	truncated.mozkey_payload = truncated.mozkey_payload.first(truncated.mozkey_payload.size() - 1);
	no_terminator.mozkey_payload = no_terminator.mozkey_payload.first(no_terminator.mozkey_payload.size() - sizeof_c16_t);

	const std::array malformed {
		TestRecord(unsafe),
		TestRecord(misplaced_status),
		TestRecord(invalid_status),
		TestRecord(invalid_variant_type),
		TestRecord(invalid_mode),
		TestRecord(invalid_menu),
		TestRecord(embedded_null),
		TestRecord(empty_details),
		TestRecord(empty_field),
		TestRecord(trailing_space),
		truncated,
		no_terminator,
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

	const auto menu = TestRecord(unsafe, Provider::kWindowsTsfUi, 213);

	if (!matches_row(menu, "windows-tsf-ui", "context_menu.requested")) {
		std::cerr << "Windows UI allowlist/metadata-only test failed.\n";
		return 1;
	}

	// Only a complete v0 MSCTF service GUID can classify a TIP. Neither an
	// unrelated event nor a different service may expose its payload in CSV.
	static constexpr std::array<std::uint8_t, 16> service {
		0xc8, 0x7b, 0xa6, 0x10, 0xfa, 0x22, 0x59, 0x4a,
		0x90, 0xdc, 0x25, 0x46, 0x65, 0x2c, 0x56, 0xbf
	};
	const auto guid = std::as_bytes(std::span {service});
	for (const auto& [id, label] : kWindowsTsfEvents) {
		Event record {.provider = Provider::kWindowsTsf, .id = id};
		record.IdentifyTextService(0, guid);
		const bool lifecycle = label.starts_with("tip.activate.") || label.starts_with("tip.deactivate.");
		if (!matches_row(record, "windows-tsf-msctf", label, lifecycle ? "service=MozcCompatible" : "")) {
			std::cerr << "Unexpected service classification for " << label << '\n';
			return 1;
		}
	}
	const auto classified = [](Provider provider, std::uint8_t version, std::span<const std::byte> payload) {
		Event record {.provider = provider, .id = 19};
		record.IdentifyTextService(version, payload);
		return record.mozc_service;
	};
	std::array<std::byte, service.size() + 1> oversized {};
	std::ranges::copy(guid, oversized.begin());
	const auto truncated_guid = guid.first(guid.size() - 1);
	if (classified(Provider::kWindowsTsfUi, 0, guid) ||
		classified(Provider::kWindowsTsf, 1, guid) ||
		classified(Provider::kWindowsTsf, 0, oversized) ||
		classified(Provider::kWindowsTsf, 0, truncated_guid)) {
		std::cerr << "Accepted an unknown service event schema.\n";
		return 1;
	}
	auto unrelated = service;
	unrelated.back() ^= 1;
	Event other_service {.provider = Provider::kWindowsTsf, .id = 19};
	other_service.IdentifyTextService(0, std::as_bytes(std::span {unrelated}));
	if (!matches_row(other_service, "windows-tsf-msctf", "tip.activate.start")) {
		std::cerr << "Leaked or misclassified an unrelated service.\n";
		return 1;
	}

	const auto focus = TestRecord(unsafe, Provider::kWindowsTsf, 52);

	if (!matches_row(focus, "windows-tsf-msctf", "thread_focus.gain.start")) {
		std::cerr << "Windows focus allowlist/metadata-only test failed.\n";
		return 1;
	}

	const auto keyboard = TestRecord(unsafe, Provider::kWindowsTsf, 89);
	const auto excluded = DecodeEvent(keyboard);
	const bool is_ignored = !excluded && excluded.error() == DecodeError::kIgnored;

	if (!is_ignored) {
		std::cerr << "Windows event exclusion test failed.\n";
		return 1;
	}

	const Timestamp ticks {134406469230040000};
	const auto timestamp = ToUtcTimestamp(ticks);
	const bool utc_matches = timestamp && std::string_view(*timestamp) == "2026-12-02T01:02:03.004Z";

	if (!utc_matches) {
		std::cerr << "UTC timestamp test failed.\n";
		return 1;
	}

	const Event csv_event {
		.provider = Provider::kWindowsTsfUi, .id = 213, .process_id = 12, .thread_id = 34,
	};
	const auto menu_row = DecodeEvent(menu);
	const bool csv_matches = menu_row && FormatCsvRow(std::string_view(*timestamp), csv_event, *menu_row) == "2026-12-02T01:02:03.004Z,12,34,windows-tsf-ui,213,context_menu.requested,\n";

	if (!csv_matches) {
		std::cerr << "CSV column order or empty details test failed.\n";
		return 1;
	}

	const auto later = ticks + std::chrono::milliseconds {1};
	TimestampRange range {};

	range.Include(later);
	range.Include(ticks);

	const bool range_is_ordered = range.first == ticks && range.last == later;

	if (!range_is_ordered) {
		std::cerr << "Out-of-order timestamp range test failed.\n";
		return 1;
	}

	std::cout << "PASS: Mozkey event/field allowlists, malformed payloads, Windows allowlists, UTC timestamps and CSV output.\n";
	return 0;
}

} // namespace

#ifdef MOZKEY_RESIDENT
#include "resident/Decode.hpp"

std::optional<std::string> resident::DecodeRow(const mozkey::trace::Event& event)
{
	const auto row = DecodeEvent(event);
	const auto stamp = ToUtcTimestamp(event.timestamp);
	if (!row || !stamp) {
		return {};
	}
	auto line = FormatCsvRow(std::string_view {*stamp}, event, *row);
	line.pop_back();
	return line;
}

int RunDecoder(const wchar_t* path)
{
	return DecodeFile(path);
}
#else
int wmain(int argc, wchar_t** argv)
{
	static_assert(sizeof_c16_t == 2);

	if (argc != 2) {
		std::cerr << "Usage: Decode-MozkeyTrace.exe <trace.etl> | --self-test\n";
		return 2;
	}

	if (std::wstring_view(argv[1]) == L"--self-test") {
		return SelfTest();
	}

	return DecodeFile(argv[1]);
}
#endif
