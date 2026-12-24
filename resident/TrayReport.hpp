#pragma once

#include "../interop/EtwTraceReader.hpp"
#include "../interop/EtwTraceSession.hpp"
#include "Evidence.hpp"

#include <ostream>

namespace resident {

struct DeclaredInput {
	std::string_view keyboard {"Unknown"};
	std::string_view layout {"Unknown"};
};

struct TrayReport {
	mozkey::trace::Summary read {};
	mozkey::trace::TraceControlResult stop {};
	unsigned rejected {};
	bool truncated {};
	DeclaredInput declared {};

	void Write(std::vector<std::string>& lines, std::ostream& report, std::ostream& timeline) const
	{
		std::ranges::stable_sort(lines, {}, [](const std::string &line) {
			return std::string_view(line).substr(0, mozkey::trace::UtcTimestampBuffer {}.size());
		});
		const auto [tip, tsf] = resident::LimitToMarkedTargets(lines);
		unsigned tsfUi {};
		timeline << "utc,pid,tid,source,event_id,event,details\r\n";
		for (const auto &line : lines) {
			timeline << line << "\r\n";
			std::string_view row = line;
			resident::NextField(row); // UTC
			resident::NextField(row); // PID
			resident::NextField(row); // TID
			tsfUi += resident::NextField(row) == "windows-tsf-ui";
		}
		const auto evidence = resident::CollectEvidence(lines);
		constexpr auto reportPattern =
			R"({{"schema":1,"markers":{},"tsfRows":{},"tipRows":{},"rejected":{},)"
			R"("eventsLost":{},"buffersLost":{},"traceLossKnown":{},"historyTruncated":{},)"
			R"("keyboard":"{}","layout":"{}","events":{{"mozkey":{},"windowsTsf":{},"windowsTsfUi":{}}},)"
			R"("tipObserved":{},"evidence":{}}})";
		report << std::format(
			reportPattern,
			evidence.size(),
			tsf,
			tip,
			rejected,
			std::max<std::uint64_t>(read.events_lost, stop.events_lost),
			std::max<std::uint64_t>(read.buffers_lost, stop.log_buffers_lost),
			stop.status == 0,
			truncated,
			declared.keyboard,
			declared.layout,
			tip,
			tsf - tsfUi,
			tsfUi,
			tip > 0,
			resident::EvidenceJson(evidence)
		);
	}
};
} // namespace resident
