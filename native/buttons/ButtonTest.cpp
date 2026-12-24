#include "Buttons.hpp"
#include "../analysis/Analysis.hpp"

#include <array>
#include <iostream>
#include <sstream>

#include <stdexcept>

#include <nlohmann/json.hpp>

namespace {

using namespace mozkey;
using namespace mozkey::buttons;
using trace::Timestamp;
using Json = nlohmann::json;

void Check(bool valid, const char* reason)
{
	if (!valid) { throw std::runtime_error(reason); }
}

observation::Observation Sample(int start)
{
	using observation::Reply;
	return {92173, 54912, {Timestamp {start}, Timestamp {start + 1}, Reply::Acknowledged},
		{Timestamp {start + 9}, Timestamp {start + 10}, Reply::Acknowledged}, observation::Return::NoLock,
		observation::KeyEvidence::NotObserved, {}, {}};
}

void Send(Diagnosis& diagnosis, const char16_t* text, int at, unsigned process = 92173, unsigned thread = 54912)
{
	const auto length = std::char_traits<char16_t>::length(text) + 1;
	diagnosis.Visit({trace::Provider::kMozkey, 0, process, thread, Timestamp {at},
		std::as_bytes(std::span {text, length})});
}

Json Read(const Diagnosis& diagnosis, bool complete = true)
{
	const auto entries = diagnosis.Render(complete);
	Check(entries.size() == 1 && entries.front().name == "capture.json", "Missing schema 1 report");
	const auto& data = entries.front().data;
	Check(!data.contains("92173") && !data.contains("54912") && !data.contains("menu_enabled"),
		"Leaked identity or raw event");
	const auto report = Json::parse(data);
	Check(report.at("schema") == 1 && report.at("traceComplete") == complete, "Wrong report metadata");
	return report.at("trials");
}

void RoundTrip(const Diagnosis& diagnosis)
{
	namespace fs = std::filesystem;
	const auto path = fs::temp_directory_path() /
		("button-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".zip");
	using Hardware = mozkey::diagnosis::Hardware;
	archive::Save(path, diagnosis.Render(true, {Hardware::Keyboard::Internal, Hardware::Layout::JIS}));
	const auto file = path.wstring();
	const std::array<std::wstring_view, 2> args {L"-AnalyzeZip", file};
	std::ostringstream summary;
	auto* output = std::cout.rdbuf(summary.rdbuf());
	const auto status = analysis::Run(args);
	std::cout.rdbuf(output);
	fs::remove(path);
	Check(status == 0, "Cannot read the button report");
	const auto result = Json::parse(summary.str());
	Check(result.at("keyboard") == "Internal" && result.at("layout") == "JIS", "Lost hardware declarations");
	const auto trials = result.at("trials");
	Check(trials[1].at("facts") == Read(diagnosis)[1].at("facts") &&
		trials[3].at("facts") == Read(diagnosis)[3].at("facts"), "Lost notifications on reread");
}

} // namespace

int main()
{
	using enum Operation;
	Diagnosis diagnosis;
	diagnosis.Add(ObserveX, Sample(10), Answer::Yes);
	diagnosis.Add(ClickLeft, Sample(30), Answer::No);
	diagnosis.Add(Hover, Sample(50), Answer::Unknown);
	diagnosis.Add(ClickRight, Sample(70), Answer::Yes);
	const auto left = u"tip.button.left full_context_menu_enabled=1";
	const auto right = u"tip.button.right full_context_menu_enabled=1";
	Send(diagnosis, left, 12);
	Send(diagnosis, left, 31);
	Send(diagnosis, left, 39);
	Send(diagnosis, left, 33, 1212);
	Send(diagnosis, left, 33, 92173, 3131);
	Send(diagnosis, right, 53);
	Send(diagnosis, u"tip.button.popup_call owner=1 menu=1", 73);
	const auto original = Read(diagnosis);
	Check(original.size() == 4 && original[0].at("operation") == "ObserveX" &&
		original[0].at("answer") == "Appeared" && original[1].at("answer") == "NoChange" &&
		original[2].at("answer") == "Unknown" && original[3].at("answer") == "Opened",
		"Lost separate operator answers");
	for (const auto& trial : original) {
		Check(!trial.contains("keys") && trial.at("facts") == Json::array({"BothAnswered"}),
			"Attributed unrelated events or inferred a click from an answer");
	}
	Send(diagnosis, left, 33);
	Send(diagnosis, u"tip.mode.open_change scheduled=1 open=1", 34);
	Send(diagnosis, right, 72);
	auto trials = Read(diagnosis);
	Check(trials[1].at("answer") == "NoChange" &&
		trials[1].at("facts") == Json::array({"BothAnswered", "LeftClickNotified", "OpenChangeNotified"}),
		"Replaced the answer with the TIP notification");
	Check(trials[3].at("facts") == Json::array({"BothAnswered", "RightClickNotified", "PopupRequested"}),
		"Lost popup request");
	RoundTrip(diagnosis);
	Send(diagnosis, right, 75);
	Check(Read(diagnosis)[3].at("facts").back() == "AmbiguousOperation", "Counted multiple clicks as one");
	Check(Read(diagnosis, false)[1].at("facts").back() == "IncompleteTrace", "Ignored trace loss");
	Diagnosis early;
	early.Add(ClickRight, Sample(20), Answer::No);
	Send(early, u"tip.button.popup_call owner=1 menu=1", 22);
	Send(early, right, 23);
	Check(Read(early)[0].at("facts").back() == "RightClickNotified", "Borrowed an earlier popup request");
	bool rejected {};
	try {
		diagnosis.Add(Hover, Sample(71), Answer::Unknown);
	} catch (const std::invalid_argument&) {
		rejected = true;
	}
	Check(rejected, "Allowed overlapping observations");
}
