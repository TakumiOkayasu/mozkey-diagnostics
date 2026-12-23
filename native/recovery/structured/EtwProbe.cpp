// This probe only writes synthetic observations. It does not register a TIP.
#include "Summary.hpp"
#ifdef MOZKEY_TRAY_ROTATION_TEST
#include "../../tray/RotationTest.hpp"
#endif
#include "../../../interop/EtwTraceReader.hpp"
#include "../../../interop/EtwTraceSession.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <TraceLoggingProvider.h>

#include <filesystem>
#include <iostream>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace mozkey;

TRACELOGGING_DEFINE_PROVIDER(
	provider, "Mozkey.RecoveryProbe",
	(0xfc708a42, 0x33fe, 0x4a89, 0xa4, 0xb3, 0x89, 0x6a, 0x34, 0xa3, 0x7f, 0xe9));

std::vector<diagnosis::Fact> Report(const diagnosis::ToggleTrial& trial) {
	std::vector<diagnosis::Fact> facts;
	trial.Finish(diagnosis::Answer::Stuck).ReportTo([&](auto fact) { facts.push_back(fact); });
	return facts;
}

bool Verify(const fs::path& file) {
	const auto pid = GetCurrentProcessId();
	const auto tid = GetCurrentThreadId();
	diagnosis::ToggleTrial observed, duplicate, missing;
	observed.AcknowledgeBoth();
	duplicate.AcknowledgeBoth();
	missing.AcknowledgeBoth();
	recovery::Summary first {observed, pid, tid, 1234};
	recovery::Summary second {duplicate, pid, tid, 4321};
	recovery::Summary third {missing, pid, tid, 7654};
	unsigned accepted {};
	unsigned rejected {};
	unsigned malformed {};
	bool exposed {};
	const auto result = trace::ReadTrace(file, [] {}, [&](const trace::Event& event) {
		if (event.provider != trace::Provider::kMozkey || event.process_id != pid) {
			return;
		}
		// All fixtures are TraceLogging events, including the text field.
		exposed |= !event.mozkey_payload.empty();
		if (event.recovery_summary.empty()) {
			++rejected;
			malformed += event.malformed_recovery_summary;
			return;
		}
		++accepted;
		for (auto* summary : {&first, &second, &third}) {
			summary->Read(event.process_id, event.thread_id, event.recovery_summary);
		}
	});
	if (!result || result->events_lost || result->buffers_lost || exposed || accepted != 3 || rejected != 9 || malformed != 8) {
		std::cerr << "Unexpected ETL result, accepted=" << accepted << " rejected=" << rejected << " malformed=" << malformed << '\n';
		return false;
	}
	diagnosis::ToggleTrial direct;
	direct.AcknowledgeBoth();
	direct.AcceptProbeSummary();
	direct.RecoveredDuringTest();
	direct.ReusedOnPress();
	using enum diagnosis::Fact;
	return Report(observed) == Report(direct) &&
		Report(duplicate) == std::vector {ReportedStuck, BothAnswered, ConflictingSummaries} &&
		Report(missing) == std::vector {ReportedStuck, BothAnswered, MissingSummary};
}

void WriteToggle(std::uint8_t version, std::uint32_t ticket, std::uint8_t recovered, std::uint8_t reused) {
	TraceLoggingWrite(provider, "MozkeyToggle", TraceLoggingLevel(4), TraceLoggingKeyword(1),
		TraceLoggingUInt8(version, "Version"), TraceLoggingUInt32(ticket, "Trial"),
		TraceLoggingUInt8(1, "RecoveryBuild"), TraceLoggingUInt8(recovered, "RecoveredDuringTest"),
		TraceLoggingUInt8(reused, "ReusedOnPress"));
}

void WriteSamples() {
	WriteToggle(1, 1234, 1, 1);
	WriteToggle(1, 4321, 0, 0);
	WriteToggle(1, 4321, 0, 0);
	WriteToggle(2, 1234, 1, 1);
	WriteToggle(1, 0, 1, 1);
	WriteToggle(1, 1234, 0, 1);

	// A signed trial, different name and transposed flags all have the same bytes.
	TraceLoggingWrite(provider, "MozkeyToggle", TraceLoggingLevel(4), TraceLoggingKeyword(1),
		TraceLoggingUInt8(1, "Version"), TraceLoggingInt32(1234, "Trial"),
		TraceLoggingUInt8(1, "RecoveryBuild"), TraceLoggingUInt8(1, "RecoveredDuringTest"),
		TraceLoggingUInt8(1, "ReusedOnPress"));
	TraceLoggingWrite(provider, "OtherToggle", TraceLoggingLevel(4), TraceLoggingKeyword(1),
		TraceLoggingUInt8(1, "Version"), TraceLoggingUInt32(1234, "Trial"),
		TraceLoggingUInt8(1, "RecoveryBuild"), TraceLoggingUInt8(1, "RecoveredDuringTest"),
		TraceLoggingUInt8(1, "ReusedOnPress"));
	TraceLoggingWrite(provider, "MozkeyToggle", TraceLoggingLevel(4), TraceLoggingKeyword(1),
		TraceLoggingUInt8(1, "Version"), TraceLoggingUInt32(1234, "Trial"),
		TraceLoggingUInt8(1, "RecoveryBuild"), TraceLoggingUInt8(1, "ReusedOnPress"),
		TraceLoggingUInt8(1, "RecoveredDuringTest"));
	TraceLoggingWrite(provider, "MozkeyToggle", TraceLoggingLevel(4), TraceLoggingKeyword(1),
		TraceLoggingUInt8(1, "Version"), TraceLoggingUInt32(1234, "Trial"),
		TraceLoggingUInt8(1, "RecoveryBuild"), TraceLoggingUInt8(1, "RecoveredDuringTest"),
		TraceLoggingUInt8(1, "ReusedOnPress"), TraceLoggingUInt8(0, "Extra"));
	TraceLoggingWrite(provider, "MozkeyToggle", TraceLoggingLevel(4), TraceLoggingKeyword(1),
		TraceLoggingWideString(L"123", "Text"));
	TraceLoggingWrite(provider, "MozkeyToggle", TraceLoggingLevel(4), TraceLoggingKeyword(1));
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
	WriteSamples();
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
	if (FAILED(TraceLoggingRegister(provider))) {
		return 1;
	}
#ifdef MOZKEY_TRAY_ROTATION_TEST
	const auto scratch = fs::temp_directory_path() / name;
	std::error_code error;
	const bool created = fs::create_directory(scratch, error);
	bool verified {};
	if (created) {
		try {
			mozkey::tray::test::Rotate(scratch, WriteSamples, Verify);
			verified = true;
		} catch (const std::exception &failure) {
			std::cerr << failure.what() << '\n';
		}
		fs::remove_all(scratch, error);
	}
	TraceLoggingUnregister(provider);
	return verified && !error ? 0 : 1;
#else
	const auto file = fs::temp_directory_path() / (name + L".etl");
	const bool recorded = Record(name, file);
	TraceLoggingUnregister(provider);
	const bool verified = recorded && Verify(file);
	std::error_code error;
	fs::remove(file, error);
	return verified && !error ? 0 : 1;
#endif
}
