#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <evntrace.h>
#include <evntprov.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <format>
#include <print>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

namespace {

constexpr GUID kMozkey =
{
	0xfc708a42,
	0x33fe,
	0x4a89,
	{ 0xa4, 0xb3, 0x89, 0x6a, 0x34, 0xa3, 0x7f, 0xe9 }
};
constexpr GUID kTsf = {
	0x4fba1227,
	0xf606,
	0x4e5f,
	{ 0xb9, 0xe8, 0xfa, 0xb9, 0xab, 0x57, 0x40, 0xf3 }
};
constexpr GUID kTsfUi = {
	0x4dd778b8,
	0x379c,
	0x4d8c,
	{ 0xb6, 0x59, 0x51, 0x7a, 0x43, 0xd6, 0xdf, 0x7d }
};
constexpr std::array<USHORT, 24> kTsfEvents =
{
	19, 20, 21, 22, 31, 32, 33, 34, 52, 53, 54, 55,
	56, 57, 73, 74, 75, 76, 77, 78, 79, 80, 81, 82
};
constexpr std::array<USHORT, 3> kTsfUiEvents = { 213, 214, 215 };
constexpr std::string_view kSessionPrefix = "Mozkey472-";
constexpr std::size_t kTracePathCapacity = 1024;

template <typename... Args>
void PrintLine(std::FILE* stream, std::format_string<Args...> format, Args&&... args)
{
	try {
		std::println(stream, format, std::forward<Args>(args)...);
	} catch (const std::system_error&) {
		// An output error must not interrupt trace control.
	}
}

struct TraceProperties
{
	EVENT_TRACE_PROPERTIES properties {};
	// ETW expects inline WCHAR buffers at the byte offsets in the header.
	wchar_t logger_name[64] {};
	wchar_t file_path[kTracePathCapacity] {};

	TraceProperties() {
		properties.Wnode.BufferSize = sizeof(*this);
		properties.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
		properties.Wnode.ClientContext = 2; // UTC system-time clock.
		properties.LoggerNameOffset = offsetof(TraceProperties, logger_name);
		properties.LogFileNameOffset = offsetof(TraceProperties, file_path);
	}
};

static_assert(std::is_standard_layout_v<TraceProperties>);
static_assert(offsetof(TraceProperties, logger_name) == sizeof(EVENT_TRACE_PROPERTIES));
static_assert(offsetof(TraceProperties, file_path) == offsetof(TraceProperties, logger_name) + sizeof(TraceProperties::logger_name));

bool ValidSessionName(std::wstring_view name)
{
	const bool has_session_shape = std::ranges::starts_with(name, kSessionPrefix) && name.size() == kSessionPrefix.size() + 32;

	if (!has_session_shape) {
		return false;
	}

	return std::ranges::all_of(name.substr(kSessionPrefix.size()), [](wchar_t c) {
		const bool is_digit = c >= L'0' && c <= L'9';
		const bool is_lower_hex_letter = c >= L'a' && c <= L'f';
		return is_digit || is_lower_hex_letter;
	});
}

template <std::size_t N>
ULONG EnableFiltered(TRACEHANDLE session, const GUID& provider, const std::array<USHORT, N>& ids, ULONGLONG keywords)
{
	static_assert(N > 0 && N <= MAX_EVENT_FILTER_EVENT_ID_COUNT);

	constexpr auto kHeaderSize = offsetof(EVENT_FILTER_EVENT_ID, Events);
	constexpr BOOLEAN kInclude = TRUE;
	constexpr USHORT kCount = static_cast<USHORT>(N);
	alignas(EVENT_FILTER_EVENT_ID) std::array<std::byte, kHeaderSize + N * sizeof(USHORT)> data {};

	std::memcpy(data.data() + offsetof(EVENT_FILTER_EVENT_ID, FilterIn), &kInclude, sizeof(kInclude));
	std::memcpy(data.data() + offsetof(EVENT_FILTER_EVENT_ID, Count), &kCount, sizeof(kCount));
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

ULONG Start(const wchar_t* name, const wchar_t* path)
{
	TraceProperties trace {};

	if (wcscpy_s(trace.file_path, path) != 0) {
		return ERROR_FILENAME_EXCED_RANGE;
	}

	trace.properties.BufferSize = 32;
	trace.properties.MinimumBuffers = 4;
	trace.properties.MaximumBuffers = 16;
	trace.properties.MaximumFileSize = 16;
	trace.properties.LogFileMode = EVENT_TRACE_FILE_MODE_CIRCULAR;
	trace.properties.FlushTimer = 2;

	TRACEHANDLE session = 0;
	const ULONG start = StartTraceW(&session, name, &trace.properties);

	PrintLine(stdout, "start_status={}", start);

	if (start != ERROR_SUCCESS) {
		return start;
	}

	const ULONG mozkey = EnableTraceEx2(session, &kMozkey, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, 0x1, 0, 2000, nullptr);
	const ULONG tsf = EnableFiltered(session, kTsf, kTsfEvents, 0x03120000);
	const ULONG tsf_ui = EnableFiltered(session, kTsfUi, kTsfUiEvents, 0x00010000);

	PrintLine(stdout, R"(mozkey_enable={}
windows_tsf_enable={}
windows_tsf_ui_enable={})",
		mozkey, tsf, tsf_ui);

	const bool any_provider_enabled = mozkey == ERROR_SUCCESS || tsf == ERROR_SUCCESS || tsf_ui == ERROR_SUCCESS;

	if (!any_provider_enabled) {
		TraceProperties stop_trace {};
		const ULONG stop = ControlTraceW(session, nullptr, &stop_trace.properties, EVENT_TRACE_CONTROL_STOP);
		PrintLine(stdout, "stop_status={}", stop);
		return mozkey;
	}

	return ERROR_SUCCESS;
}

ULONG Control(const wchar_t* name, ULONG command)
{
	TraceProperties trace {};
	const ULONG status = ControlTraceW(0, name, &trace.properties, command);
	PrintLine(stdout, "control_status={}", status);

	if (status == ERROR_SUCCESS) {
		PrintLine(stdout, R"(events_lost={}
log_buffers_lost={})",
			trace.properties.EventsLost, trace.properties.LogBuffersLost);
	}

	return status;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
	const bool has_valid_session = argc >= 3 && ValidSessionName(argv[2]);

	if (has_valid_session) {
		const std::wstring_view command(argv[1]);
		const bool is_start_request = argc == 4 && command == L"start";

		if (is_start_request && std::wstring_view(argv[3]).size() < kTracePathCapacity) {
			return static_cast<int>(Start(argv[2], argv[3]));
		}

		if (argc == 3 && command == L"stop") {
			return static_cast<int>(Control(argv[2], EVENT_TRACE_CONTROL_STOP));
		}

		if (argc == 3 && command == L"query") {
			return static_cast<int>(Control(argv[2], EVENT_TRACE_CONTROL_QUERY));
		}
	}

	const auto executable = std::filesystem::path(argc > 0 ? argv[0] : L"").filename().u8string();
	const auto program = executable.empty() ? std::string_view("MozkeyTraceControl.exe")
		: std::string_view(reinterpret_cast<const char*>(executable.data()), executable.size());
	PrintLine(stderr, R"(usage: {0} start {1}<hex-id> <path.etl>
       {0} stop|query {1}<hex-id>)",
		program, kSessionPrefix);

	return ERROR_INVALID_PARAMETER;
}
