#include "EtwTraceReader.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>

#include "EtwProviderIds.hpp"

#ifdef MOZKEY_STRUCTURED
#include <tdh.h>
#include <cstring>
#include <string_view>
#include "../native/recovery/structured/Payload.hpp"
#endif

#include <bit>
#include <cstddef>
#include <format>

namespace mozkey::trace {
namespace {

std::optional<Provider> IdentifyProvider(const GUID& id)
{
	if (IsEqualGUID(id, kMozkeyProvider)) {
		return Provider::kMozkey;
	}

	if (IsEqualGUID(id, kWindowsTsfProvider)) {
		return Provider::kWindowsTsf;
	}

	if (IsEqualGUID(id, kWindowsTsfUiProvider)) {
		return Provider::kWindowsTsfUi;
	}
	return std::nullopt;
}

#ifdef MOZKEY_STRUCTURED
// Validate the event name, number, order and scalar type of every field before
// using the packed payload. Reject malformed metadata without copying strings.
void ReadRecoverySummary(EVENT_RECORD* record, Event& event) noexcept
{
	alignas(TRACE_EVENT_INFO) std::byte data[4096] {};
	auto* info = reinterpret_cast<TRACE_EVENT_INFO*>(data);
	ULONG size = sizeof(data);
	const auto status = TdhGetEventInformation(record, 0, nullptr, info, &size);
	constexpr std::array<std::wstring_view, 5> fields {
		L"Version", L"Trial", L"RecoveryBuild", L"RecoveredDuringTest", L"ReusedOnPress"
	};
	constexpr auto header = offsetof(TRACE_EVENT_INFO, EventPropertyInfoArray);
	if (status != ERROR_SUCCESS || size > sizeof(data) || size < header || info->DecodingSource != DecodingSourceTlg) {
		return;
	}
	auto matches = [&](ULONG offset, std::wstring_view name) {
		const auto bytes = (name.size() + 1) * sizeof(wchar_t);
		return offset >= header && offset <= size && bytes <= size - offset &&
			std::memcmp(data + offset, name.data(), bytes) == 0;
	};
	if (!matches(info->EventNameOffset, L"MozkeyToggle")) {
		return;
	}
	// A damaged toggle from the target cannot silently confirm another event.
	event.malformed_recovery_summary = true;
	if (size < header + fields.size() * sizeof(EVENT_PROPERTY_INFO) ||
		info->PropertyCount != fields.size() || info->TopLevelPropertyCount != fields.size() ||
		!record->UserData || record->UserDataLength != 8) {
		return;
	}
	for (std::size_t i = 0; i < fields.size(); ++i) {
		const auto& property = info->EventPropertyInfoArray[i];
		const auto type = i == 1 ? TDH_INTYPE_UINT32 : TDH_INTYPE_UINT8;
		if (property.Flags || property.count != 1 || property.nonStructType.InType != type ||
			!matches(property.NameOffset, fields[i])) {
			return;
		}
	}
	const std::span<const std::uint8_t> bytes {
		static_cast<const std::uint8_t*>(record->UserData), record->UserDataLength
	};
	const auto decoded = recovery::detail::Decode(bytes);
	if (decoded && decoded->Valid()) {
		event.recovery_summary = bytes;
		event.malformed_recovery_summary = false;
	}
}
#endif

struct ReadContext
{
	std::move_only_function<void(const Event&)>& visit;
	bool callback_failed {};
};

void WINAPI OnTraceEvent(EVENT_RECORD* record) noexcept
{
	auto& context = *static_cast<ReadContext *>(record->UserContext);

	if (context.callback_failed) {
		return;
	}

	const auto& header = record->EventHeader;
	const auto provider = IdentifyProvider(header.ProviderId);

	if (!provider) {
		return;
	}

	const bool is_string_only = (header.Flags & EVENT_HEADER_FLAG_STRING_ONLY) != 0;
	const auto payload = record->UserData != nullptr
		? std::span<const std::byte> {static_cast<const std::byte*>(record->UserData), record->UserDataLength}
		: std::span<const std::byte> {};

	try {
		Event event {
			.provider = *provider,
			.id = header.EventDescriptor.Id,
			.process_id = header.ProcessId,
			.thread_id = header.ThreadId,
			.timestamp = Timestamp {header.TimeStamp.QuadPart},
		};
		if (*provider == Provider::kMozkey) {
			if (is_string_only) {
				event.mozkey_payload = payload;
			}
#ifdef MOZKEY_STRUCTURED
			else {
				ReadRecoverySummary(record, event);
			}
#endif
		} else if (!is_string_only) {
			event.IdentifyTextService(header.EventDescriptor.Version, payload);
		}
		context.visit(event);
	} catch (...) {
		// An exception cannot cross the ETW callback boundary.
		context.callback_failed = true;
	}
}

} // namespace

std::expected<Summary, std::string> ReadTrace(const std::filesystem::path& path, std::move_only_function<void()> on_open, std::move_only_function<void(const Event&)> visit)
{
	auto filename = path.native();
	ReadContext context {.visit = visit};
	EVENT_TRACE_LOGFILEW logfile {
		.LogFileName = filename.data(),
		.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD,
		.EventRecordCallback = OnTraceEvent,
		.Context = &context,
	};
	auto handle = OpenTraceW(&logfile);

	if (handle == INVALID_PROCESSTRACE_HANDLE) {
		const auto error = GetLastError();
		return std::unexpected {std::format("OpenTraceW failed with Windows error {}.\n", error)};
	}

	try {
		on_open();
	} catch (...) {
		CloseTrace(handle);
		throw;
	}

	const auto process_error = ProcessTrace(&handle, 1, nullptr, nullptr);
	const auto close_error = CloseTrace(handle);
	const bool trace_read_ok = process_error == ERROR_SUCCESS && close_error == ERROR_SUCCESS;

	if (!trace_read_ok) {
		return std::unexpected {std::format(
			"ETL read failed (ProcessTrace={}, CloseTrace={}).\n", process_error, close_error)};
	}
	if (context.callback_failed) {
		return std::unexpected {"An error occurred while decoding or writing an event.\n"};
	}

	return Summary {
		.events_lost = logfile.LogfileHeader.EventsLost,
		.buffers_lost = logfile.LogfileHeader.BuffersLost,
		.end_time = Timestamp {logfile.LogfileHeader.EndTime.QuadPart},
	};
}

std::optional<UtcTimestampBuffer> ToUtcTimestamp(Timestamp timestamp)
{
	if (timestamp.count() <= 0) {
		return {};
	}

	const auto file_time = std::bit_cast<FILETIME>(timestamp.count());
	SYSTEMTIME time {};
	const bool is_supported_year = FileTimeToSystemTime(&file_time, &time) && time.wYear <= 9999;

	if (!is_supported_year) {
		return {};
	}

	UtcTimestampBuffer utc {};
	const auto limit = static_cast<std::ptrdiff_t>(utc.size());
	const auto formatted = std::format_to_n(utc.data(), limit, "{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z", time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond, time.wMilliseconds);

	if (formatted.size != limit) {
		return {};
	}

	return utc;
}

} // namespace mozkey::trace
