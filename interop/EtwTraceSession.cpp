#include "EtwTraceSession.hpp"
#include "EtwEventCatalog.hpp"
#include <string>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <evntrace.h>
#include <evntprov.h>

#include "EtwProviderIds.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <type_traits>

namespace mozkey::trace {
namespace {

static_assert(kInvalidTraceCommandExitStatus == ERROR_INVALID_PARAMETER);

constexpr std::size_t kTracePathCapacity {kMaxTracePathLength + 1};

constexpr auto kTsfEventIds = EventIds(kWindowsTsfEvents);
constexpr auto kTsfUiEventIds = EventIds(kWindowsTsfUiEvents);

struct TraceProperties
{
	EVENT_TRACE_PROPERTIES properties;
	// ETW expects inline WCHAR buffers at the byte offsets in the header.
	wchar_t logger_name[64] {};
	wchar_t file_path[kTracePathCapacity] {};

	TraceProperties() : properties {
		.Wnode = {
			.BufferSize = sizeof(TraceProperties),
			.ClientContext = 2, // UTC system-time clock.
			.Flags = WNODE_FLAG_TRACED_GUID,
		},
		.LogFileNameOffset = offsetof(TraceProperties, file_path),
		.LoggerNameOffset = offsetof(TraceProperties, logger_name),
	} {}
};

static_assert(std::is_standard_layout_v<TraceProperties>);
static_assert(offsetof(TraceProperties, logger_name) == sizeof(EVENT_TRACE_PROPERTIES));
static_assert(offsetof(TraceProperties, file_path) == offsetof(TraceProperties, logger_name) + sizeof(TraceProperties::logger_name));

template <std::size_t N>
ULONG EnableFiltered(TRACEHANDLE session, const GUID& provider, const std::array<USHORT, N>& ids, ULONGLONG keywords)
{
	static_assert(N > 0 && N <= MAX_EVENT_FILTER_EVENT_ID_COUNT);

	constexpr auto kHeaderSize = offsetof(EVENT_FILTER_EVENT_ID, Events);
	constexpr EVENT_FILTER_EVENT_ID filter {
		.FilterIn = TRUE,
		.Count = static_cast<USHORT>(N),
	};

	alignas(EVENT_FILTER_EVENT_ID) std::array<std::byte, kHeaderSize + N * sizeof(USHORT)> data {};

	std::memcpy(data.data(), &filter, kHeaderSize);
	std::memcpy(data.data() + kHeaderSize, ids.data(), N * sizeof(USHORT));

	EVENT_FILTER_DESCRIPTOR descriptor {
		.Ptr = reinterpret_cast<ULONGLONG>(data.data()),
		.Size = static_cast<ULONG>(data.size()),
		.Type = EVENT_FILTER_TYPE_EVENT_ID,
	};
	ENABLE_TRACE_PARAMETERS parameters {
		.Version = ENABLE_TRACE_PARAMETERS_VERSION_2,
		.EnableFilterDesc = &descriptor,
		.FilterDescCount = 1,
	};

	return EnableTraceEx2(session, &provider, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_VERBOSE, keywords, 0, 2000, &parameters);
}

TraceControlResult ControlTraceSession(TraceSessionHandle handle, const wchar_t* name, ULONG command)
{
	TraceProperties trace {};
	const ULONG status = ControlTraceW(handle, name, &trace.properties, command);
	return {status, trace.properties.EventsLost, trace.properties.LogBuffersLost};
}

} // namespace

std::uint32_t TraceStartResult::ExitStatus() const
{
	const std::array statuses {start_status, mozkey_enable, windows_tsf_enable, windows_tsf_ui_enable};
	const auto failed = std::ranges::find_if(statuses, [](auto status) {
		return status != ERROR_SUCCESS;
	});
	return failed == statuses.end() ? ERROR_SUCCESS : *failed;
}

bool TraceControlResult::Stopped() const
{
	return status == ERROR_SUCCESS || status == ERROR_MORE_DATA || status == ERROR_WMI_INSTANCE_NOT_FOUND;
}

TraceStartResult StartTraceSession(const std::wstring& name, const std::filesystem::path& path)
{
	const auto& file_name = path.native();
	if (!(file_name.size() <= kMaxTracePathLength)) {
		return {.start_status = ERROR_FILENAME_EXCED_RANGE};
	}

	TraceProperties trace {};
	std::ranges::copy(file_name, trace.file_path);

	trace.properties.BufferSize = 32;
	trace.properties.MinimumBuffers = 4;
	trace.properties.MaximumBuffers = 16;
	trace.properties.MaximumFileSize = 16;
	trace.properties.LogFileMode = EVENT_TRACE_FILE_MODE_CIRCULAR;
	trace.properties.FlushTimer = 2;

	TRACEHANDLE session {};
	TraceStartResult result {.start_status = StartTraceW(&session, name.c_str(), &trace.properties)};
	if (result.start_status != ERROR_SUCCESS) {
		return result;
	}

	result.handle = session;
	result.mozkey_enable = EnableTraceEx2(session, &kMozkeyProvider, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, 0x1, 0, 2000, nullptr);
	result.windows_tsf_enable = EnableFiltered(session, kWindowsTsfProvider, kTsfEventIds, 0x03120000);
	result.windows_tsf_ui_enable = EnableFiltered(session, kWindowsTsfUiProvider, kTsfUiEventIds, 0x00010000);
	if (result.ExitStatus() != ERROR_SUCCESS) {
		const auto rollback = StopTraceSession(session);
		result.rollback_status = rollback.status;
		if (rollback.Stopped()) {
			result.handle = 0;
		}
	}
	return result;
}

TraceControlResult StopTraceSession(TraceSessionHandle handle)
{
	return ControlTraceSession(handle, nullptr, EVENT_TRACE_CONTROL_STOP);
}

TraceControlResult StopTraceSession(const std::wstring& name)
{
	return ControlTraceSession(0, name.c_str(), EVENT_TRACE_CONTROL_STOP);
}

TraceControlResult StopMatchingTrace(const std::wstring& name, const std::filesystem::path& path)
{
	TraceProperties trace {};
	const auto status = ControlTraceW(0, name.c_str(), &trace.properties, EVENT_TRACE_CONTROL_QUERY);
	if (status != ERROR_SUCCESS) {
		// ERROR_MORE_DATA is conclusive only for STOP, never for QUERY.
		return {status == ERROR_MORE_DATA ? static_cast<ULONG>(ERROR_INVALID_DATA) : status};
	}
	const auto handle = trace.properties.Wnode.HistoricalContext;
	const auto offset = trace.properties.LogFileNameOffset;
	const auto& expected = path.native();
	if (!handle || !path.is_absolute() || expected.size() > kMaxTracePathLength ||
		offset < sizeof(EVENT_TRACE_PROPERTIES) || offset >= sizeof(trace) || offset % sizeof(wchar_t)) {
		return {ERROR_INVALID_DATA};
	}
	const auto size = (expected.size() + 1) * sizeof(wchar_t);
	const auto bytes = reinterpret_cast<const std::byte*>(&trace);
	if (size > sizeof(trace) - offset || std::memcmp(bytes + offset, expected.c_str(), size) != 0) {
		return {ERROR_INVALID_DATA};
	}
	return StopTraceSession(handle);
}

TraceControlResult QueryTraceSession(const std::wstring& name)
{
	return ControlTraceSession(0, name.c_str(), EVENT_TRACE_CONTROL_QUERY);
}

} // namespace mozkey::trace
