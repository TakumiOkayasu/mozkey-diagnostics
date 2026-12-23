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

int main() {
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
