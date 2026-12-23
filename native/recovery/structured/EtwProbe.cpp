// This probe only writes synthetic observations. It does not register a TIP.
#include "Summary.hpp"
#include "../../../interop/EtwTraceSession.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <evntrace.h>
#include <evntcons.h>
#include <tdh.h>
#include <TraceLoggingProvider.h>

#include "../../../interop/EtwProviderIds.hpp"

#include <array>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string_view>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace mozkey;

TRACELOGGING_DEFINE_PROVIDER(
	provider, "Mozkey.RecoveryProbe",
	(0xfc708a42, 0x33fe, 0x4a89, 0xa4, 0xb3, 0x89, 0x6a, 0x34, 0xa3, 0x7f, 0xe9));

// Validate the event name, number, order and scalar type of every field before
// using the packed payload. Reject malformed metadata without copying strings.
bool HasSchema(EVENT_RECORD* record) {
	alignas(TRACE_EVENT_INFO) std::byte data[4096] {};
	auto* info = reinterpret_cast<TRACE_EVENT_INFO*>(data);
	ULONG size = sizeof(data);
	const auto status = TdhGetEventInformation(record, 0, nullptr, info, &size);
	constexpr std::array<std::wstring_view, 5> fields {
		L"Version", L"Trial", L"RecoveryBuild", L"RecoveredDuringTest", L"ReusedOnPress"
	};
	constexpr auto header = offsetof(TRACE_EVENT_INFO, EventPropertyInfoArray) + fields.size() * sizeof(EVENT_PROPERTY_INFO);
	if (status != ERROR_SUCCESS || size > sizeof(data) || size < header ||
		info->DecodingSource != DecodingSourceTlg ||
		info->PropertyCount != fields.size() || info->TopLevelPropertyCount != fields.size()) {
		return false;
	}
	auto matches = [&](ULONG offset, std::wstring_view name) {
		const auto bytes = (name.size() + 1) * sizeof(wchar_t);
		return offset >= header && offset <= size && bytes <= size - offset &&
			std::memcmp(data + offset, name.data(), bytes) == 0;
	};
	if (!matches(info->EventNameOffset, L"MozkeyToggle")) {
		return false;
	}
	for (std::size_t i = 0; i < fields.size(); ++i) {
		const auto& property = info->EventPropertyInfoArray[i];
		const auto type = i == 1 ? TDH_INTYPE_UINT32 : TDH_INTYPE_UINT8;
		if (property.Flags || property.count != 1 || property.nonStructType.InType != type ||
			!matches(property.NameOffset, fields[i])) {
			return false;
		}
	}
	return true;
}

struct Capture {
	diagnosis::ToggleTrial trial;
	recovery::Summary summary {trial, GetCurrentProcessId(), GetCurrentThreadId(), 1234};
	unsigned accepted {};
	unsigned rejected {};
};

void WINAPI Read(EVENT_RECORD* record) noexcept {
	const auto& header = record->EventHeader;
	if (!IsEqualGUID(header.ProviderId, trace::kMozkeyProvider) ||
		header.ProcessId != GetCurrentProcessId() || (header.Flags & EVENT_HEADER_FLAG_STRING_ONLY)) {
		return;
	}
	auto& capture = *static_cast<Capture*>(record->UserContext);
	if (!record->UserData || !HasSchema(record)) {
		++capture.rejected;
		return;
	}
	++capture.accepted;
	capture.summary.Read(header.ProcessId, header.ThreadId,
		{static_cast<const std::uint8_t*>(record->UserData), record->UserDataLength});
}

bool Verify(const fs::path& file) {
	Capture capture;
	capture.trial.AcknowledgeBoth();
	auto name = file.native();
	EVENT_TRACE_LOGFILEW input {};
	input.LogFileName = name.data();
	input.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD;
	input.EventRecordCallback = Read;
	input.Context = &capture;
	auto handle = OpenTraceW(&input);
	if (handle == INVALID_PROCESSTRACE_HANDLE) {
		return false;
	}
	const auto processed = ProcessTrace(&handle, 1, nullptr, nullptr);
	const auto closed = CloseTrace(handle);
	if (processed || closed || input.LogfileHeader.EventsLost || input.LogfileHeader.BuffersLost ||
		capture.accepted != 1 || capture.rejected != 1) {
		std::cerr << "Unexpected ETL result, accepted=" << capture.accepted
			<< " rejected=" << capture.rejected << '\n';
		return false;
	}

	diagnosis::ToggleTrial direct;
	direct.AcknowledgeBoth();
	direct.ConfirmRecoveryBuild();
	direct.ToggleInInterval();
	direct.RecoveredDuringTest();
	direct.ReusedOnPress();
	auto report = [](const diagnosis::ToggleTrial& trial) {
		std::vector<diagnosis::Fact> facts;
		trial.Finish(diagnosis::Answer::Stuck).ReportTo([&](auto fact) { facts.push_back(fact); });
		return facts;
	};
	return report(capture.trial) == report(direct);
}

bool Record(const std::wstring& name, const fs::path& file) {
	const auto start = trace::StartTraceSession(name, file);
	if (start.ExitStatus()) {
		if (start.handle) {
			(void)trace::StopTraceSession(start.handle);
		}
		std::cerr << "ETW startup failed: " << start.ExitStatus() << '\n';
		return false;
	}
	TraceLoggingWrite(provider, "MozkeyToggle", TraceLoggingLevel(4), TraceLoggingKeyword(1),
		TraceLoggingUInt8(1, "Version"), TraceLoggingUInt32(1234, "Trial"),
		TraceLoggingUInt8(1, "RecoveryBuild"), TraceLoggingUInt8(1, "RecoveredDuringTest"),
		TraceLoggingUInt8(1, "ReusedOnPress"));
	// A same-size field with the wrong type must not become evidence.
	TraceLoggingWrite(provider, "MozkeyToggle", TraceLoggingLevel(4), TraceLoggingKeyword(1),
		TraceLoggingUInt8(1, "Version"), TraceLoggingInt32(1234, "Trial"),
		TraceLoggingUInt8(1, "RecoveryBuild"), TraceLoggingUInt8(1, "RecoveredDuringTest"),
		TraceLoggingUInt8(1, "ReusedOnPress"));
	const auto stopped = trace::StopTraceSession(start.handle);
	return !stopped.status && !stopped.events_lost && !stopped.log_buffers_lost;
}
} // namespace

int main() {
	GUID id {};
	wchar_t suffix[40] {};
	if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, suffix, 40)) {
		return 1;
	}
	const auto name = std::wstring {L"MozkeyProbe"} + suffix;
	const auto file = fs::temp_directory_path() / (name + L".etl");
	if (FAILED(TraceLoggingRegister(provider))) {
		return 1;
	}
	const bool recorded = Record(name, file);
	TraceLoggingUnregister(provider);
	const bool verified = recorded && Verify(file);
	std::error_code error;
	fs::remove(file, error);
	return verified && !error ? 0 : 1;
}
