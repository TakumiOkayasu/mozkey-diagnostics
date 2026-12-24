#include "Completion.hpp"
#include <cassert>
#include <nlohmann/json.hpp>

using namespace mozkey;

struct Capture {
	int stops {};
	int copies {};
	int decodes {};
	bool Stop() { ++stops; return true; }
	bool Copy() { return ++copies == 2; }
	bool Decode(diagnosis::Interval &) { ++decodes; return false; }
};

void CheckProbeReport() {
	using namespace observation;
	using trace::Timestamp;
	const Observation observed {31, 52, {Timestamp {10}, Timestamp {20}, Reply::Acknowledged},
		{Timestamp {50}, Timestamp {60}, Reply::Acknowledged}, Return::NoLock, KeyEvidence::AltToggle, {}, {}, 991};
	constexpr std::array<std::uint8_t, 8> payload {1, 223, 3, 0, 0, 1, 1, 1};
	const trace::Event event {trace::Provider::kMozkey, 0, 31, 52, Timestamp {57}, {}, false, payload};
	diagnosis::Interval interval {observed};
	auto tip = [&](bool complete) {
		const auto result = interval.Finish(diagnosis::Answer::Stuck, complete);
		using Hardware = diagnosis::Hardware;
		const auto report = app::Render(observed, result, complete, {Hardware::Keyboard::External, Hardware::Layout::US});
		const auto capture = nlohmann::json::parse(report.front().data);
		assert(capture.at("keyboard") == "External" && capture.at("layout") == "US");
		assert(capture.at("trials").at(0).at("method") == "Unknown");
		return capture.at("trials").at(0).at("tip").get<std::string>();
	};
	assert(tip(true) == "Unmatched");
	interval.Visit(event);
	assert(tip(true) == "Paired");
	assert(tip(false) == "TraceUnavailable");
	interval.Visit(event);
	assert(tip(true) == "Unmatched");
}

int main() {
	CheckProbeReport();
	using namespace observation;
	const Observation observed {883177, 490653, {{}, {}, Reply::Acknowledged},
		{{}, {}, Reply::Acknowledged}, Return::Manual, KeyEvidence::AltToggle, {}, {}};
	Capture capture;
	int saves {};
	std::string first;
	const bool saved = app::Complete(observed, [&] { assert(capture.stops == 1); return std::optional {diagnosis::Answer::Stuck}; }, capture,
		[](app::Retry) { return true; }, [&](const archive::Entries &entries) {
			assert(entries.size() == 1 && entries[0].name == "capture.json");
			const auto &data = entries[0].data;
			if (++saves == 1) {
				first = data;
				return false;
			}
			assert(first == data);
			return true;
		});
	assert(saved && saves == 2 && capture.stops == 1 && capture.copies == 2 && capture.decodes == 1);
	assert(!first.contains("883177") && !first.contains("490653"));
	const auto report = nlohmann::json::parse(first);
	assert(report.at("traceComplete") == false);
	const auto &trial = report.at("trials").at(0);
	assert(trial.at("answer") == "A" && trial.at("locked") == true);
	assert(trial.at("return") == "Manual" && trial.at("keys") == "AltToggle");
	assert(trial.at("facts").back() == "IncompleteTrace");
	Capture cancel;
	assert(!app::Complete(observed, [] { return std::optional {diagnosis::Answer::Unanswered}; }, cancel,
		[](app::Retry) { return false; }, [](const auto &) { return false; }));
	assert(cancel.stops == 1 && cancel.copies == 1 && !cancel.decodes);

	Capture abandoned;
	bool attempted {};
	assert(!app::Complete(observed, [] { return std::optional<diagnosis::Answer> {}; }, abandoned,
		[](app::Retry) { return true; }, [&](const auto &) { attempted = true; return true; }));
	assert(!attempted && abandoned.stops == 1);
}
