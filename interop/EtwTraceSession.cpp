#include "EtwTraceSession.hpp"
#include "EtwEventCatalog.hpp"
#include "../PrintLine.hpp"
#include <string>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <evntrace.h>
#include <evntprov.h>

#include "EtwProviderIds.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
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

int ControlTraceSession(const std::wstring& name, ULONG command)
{
	TraceProperties trace {};
	const ULONG status = ControlTraceW(0, name.c_str(), &trace.properties, command);

	PrintLine(stdout, "control_status={}", status);

	if (status == ERROR_SUCCESS) {
		PrintLine(stdout, "events_lost={}\tlog_buffers_lost={}", trace.properties.EventsLost, trace.properties.LogBuffersLost);
	}

	return static_cast<int>(status);
}

} // namespace

int StartTraceSession(const std::wstring& name, const std::filesystem::path& path, bool require_all)
{
	const auto& file_name = path.native();

	if (!(file_name.size() <= kMaxTracePathLength)) {
		return ERROR_FILENAME_EXCED_RANGE;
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
	const ULONG start = StartTraceW(&session, name.c_str(), &trace.properties);

	PrintLine(stdout, "start_status={}", start);

	if (start != ERROR_SUCCESS) {
		return static_cast<int>(start);
	}

	const ULONG mozkey = EnableTraceEx2(session, &kMozkeyProvider, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, 0x1, 0, 2000, nullptr);
	const ULONG tsf = EnableFiltered(session, kWindowsTsfProvider, kTsfEventIds, 0x03120000);
	const ULONG tsf_ui = EnableFiltered(session, kWindowsTsfUiProvider, kTsfUiEventIds, 0x00010000);

	PrintLine(stdout, "mozkey_enable={}\nwindows_tsf_enable={}\nwindows_tsf_ui_enable={}", mozkey, tsf, tsf_ui);

	const std::array provider_statuses {mozkey, tsf, tsf_ui};
	const bool any_provider_enabled = std::ranges::contains(provider_statuses, static_cast<ULONG>(ERROR_SUCCESS));

	const auto first_error = std::ranges::find_if(provider_statuses, [](ULONG status) {
		return status != ERROR_SUCCESS;
	});
	if (first_error != provider_statuses.end() && (require_all || !any_provider_enabled)) {
		TraceProperties stop_trace {};
		const ULONG stop = ControlTraceW(session, nullptr, &stop_trace.properties, EVENT_TRACE_CONTROL_STOP);

		PrintLine(stdout, "stop_status={}", stop);

		return static_cast<int>(*first_error);
	}

	return ERROR_SUCCESS;
}

int StopTraceSession(const std::wstring& name)
{
	return ControlTraceSession(name, EVENT_TRACE_CONTROL_STOP);
}

int QueryTraceSession(const std::wstring& name)
{
	return ControlTraceSession(name, EVENT_TRACE_CONTROL_QUERY);
}

} // namespace mozkey::trace
