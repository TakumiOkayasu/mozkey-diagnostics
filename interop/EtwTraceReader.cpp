#include "EtwTraceReader.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>

#include "EtwProviderIds.hpp"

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
		if (*provider == Provider::kMozkey && is_string_only) {
			event.mozkey_payload = payload;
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
