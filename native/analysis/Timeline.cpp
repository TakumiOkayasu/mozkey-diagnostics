#include "Immediate.hpp"

#include <algorithm>
#include <array>
#include <ranges>

namespace mozkey::analysis {
namespace {

using Text = std::string_view;

// Export-Csv quotes all six columns. The first five are scalar identifiers.
// The last is never emitted, and can itself contain a comma.
std::array<Text, 6> Columns(Text line)
{
	std::array<Text, 6> result;
	for (auto& column : result) {
		const bool final = &column == &result.back();
		const auto comma = final ? line.size() : line.find(',');
		Require(comma != Text::npos);
		column = line.substr(0, comma);
		if (column.starts_with('"')) {
			Require(column.size() >= 2 && column.ends_with('"'));
			column.remove_prefix(1);
			column.remove_suffix(1);
		}
		if (!final) {
			Require(!column.contains('"'));
			line.remove_prefix(comma + 1);
		}
	}
	return result;
}

bool Positive(Text value)
{
	return !value.empty() && value.size() <= 10 && value.front() != '0' &&
		value.find_first_not_of("0123456789") == Text::npos;
}

bool Has(Text details, Text value)
{
	return std::ranges::any_of(details | std::views::split(' '), [&](const auto token) {
		return Text {token} == value;
	});
}

bool Error(Text details)
{
	for (const auto token : details | std::views::split(' ')) {
		Text field {token};
		if (field.starts_with("session_")) {
			field.remove_prefix(8);
		}
		if (field.starts_with("hr=-") && Positive(field.substr(4))) {
			return true;
		}
	}
	return false;
}

enum class Signal { Other, Key, Mode, Recovered };

struct Stage {
	const char* label {};
	Signal signal {};
};

Stage Identify(Text source, Text event, Text details)
{
	if (source == "win32") {
		if (event == "toggle.down") { return {"RawDown"}; }
		if (event == "toggle.up") { return {"RawUp"}; }
	}
	if (source != "mozkey") {
		return {};
	}
	if (event == "tip.focus.thread_return") {
		return {Error(details) ? "FocusQueryFailed" : "ThreadReturn"};
	}
	if (event == "tip.focus.document_top") { return {"DocumentTop"}; }
	if (event == "tip.context.registered") {
		if (details == "source=1 edit=1 layout=1") { return {"Registered"}; }
		if (Has(details, "source=0") || Has(details, "edit=0") || Has(details, "layout=0")) {
			return {"MissingSink"};
		}
	}
	if (event == "tip.context.recovery") {
		if (details == "document=1 managed=1") { return {"Recovered", Signal::Recovered}; }
		if (details == "document=1 managed=0") { return {"RecoveryFailed"}; }
		if (details == "document=0 managed=0") { return {"DocumentUnconfirmed"}; }
	}
	if (event == "tip.keyboard.down" || event == "tip.keyboard.test_down" || event == "tip.keyboard.preserved") {
		const bool missing = Has(details, "context=1") && Has(details, "managed=0") &&
			!Has(details, "context=0") && !Has(details, "managed=1");
		if (event == "tip.keyboard.test_down") {
			return missing ? Stage {"UnmanagedTest", Signal::Key} : Stage {"TestCallback"};
		}
		if (event == "tip.keyboard.preserved") {
			return missing ? Stage {"UnmanagedPreserved", Signal::Key} : Stage {"PreservedCallback"};
		}
		return missing ? Stage {"UnmanagedKey", Signal::Key} : Stage {"KeyCallback"};
	}
	if (event == "tip.keyboard.observation") {
		if (details == "tested=0 down=0 preserved=0 toggle=0") { return {"NoCallbackObserved"}; }
		if (Has(details, "toggle=0")) { return {"OtherCallback"}; }
		if (Has(details, "toggle=1")) { return {"ToggleObserved"}; }
	}
	const bool test = event == "tip.keyboard.test_down_result";
	if (test || event == "tip.keyboard.down_result" || event == "tip.keyboard.preserved_result") {
		if (Error(details)) { return {test ? "TestKeyError" : "KeyError"}; }
		if (Has(details, "eaten=0")) { return {test ? "TestDeclined" : "NotConsumed"}; }
		if (Has(details, "eaten=1")) { return {test ? "TestAccepted" : "Consumed"}; }
	}
	if (event == "tip.keyboard.process_result") {
		if (Has(details, "succeeded=0")) { return {"KeyProcessingFailed"}; }
		if (Has(details, "server_requested=1")) { return {"ServerRequested"}; }
	}
	if (event == "tip.button.left") { return {"LeftClick"}; }
	if (event == "tip.button.right") { return {"RightClick"}; }
	if (event == "tip.button.popup_call") { return {"PopupRequested"}; }
	if (event == "tip.mode.context") {
		if (Error(details)) { return {"ContextQueryFailed"}; }
		if (details == "hr=0 context=1 managed=0") { return {"UnmanagedMode", Signal::Mode}; }
		if (details != "hr=0 context=1 managed=1") { return {"ContextUnconfirmed"}; }
	}
	if (event == "tip.mode.edit_result" && Error(details)) { return {"EditFailed"}; }
	if (event == "tip.mode.edit_request" && Error(details)) { return {"EditRequestFailed"}; }
	if (event == "tip.mode.server_command") {
		if (Has(details, "sent=0")) { return {"SendFailed"}; }
		if (Has(details, "sent=1")) { return {"Sent"}; }
	}
	if (event == "tip.mode.open_change") {
		if (Has(details, "open=1")) { return {"Open"}; }
		if (Has(details, "open=0")) { return {"Closed"}; }
	}
	return {};
}

std::optional<bool> Managed(Text details)
{
	if (std::ranges::count(details, ' ') != 4 || !Has(details, "hr=0") || !Has(details, "top_hr=0") ||
		!Has(details, "document=1") || !Has(details, "context=1")) {
		return {};
	}
	if (Has(details, "managed=1")) { return true; }
	if (Has(details, "managed=0")) { return false; }
	return {};
}

struct Sample {
	Instant time;
	Text details;
};

struct Inquiry {
	std::vector<Text> bounds;
	std::vector<Instant> edges;
	std::vector<Sample> snapshots;
	std::vector<Sample> builds;
	std::vector<Instant> missing;
	std::vector<Instant> recovered;

	std::optional<Focus> Pair(bool locked) const
	{
		static constexpr Text sequence[] {
			"session.lock", "session.unlock", "before", "tip.reply", "after", "tip.reply"};
		const auto expected = std::span {sequence}.subspan(locked ? 0 : 2);
		if (!std::ranges::equal(bounds, expected) || edges.size() != 4 || edges[1] >= edges[2] ||
			builds.size() != 2 || snapshots.size() != 2 || builds[0].details != builds[1].details) {
			return {};
		}
		const bool patched = builds[0].details == "version=10400 recovery=1";
		if (!patched && builds[0].details != "version=10400 recovery=0") {
			return {};
		}
		std::array<bool, 2> managed {};
		for (std::size_t i = 0; i < managed.size(); ++i) {
			const auto state = Managed(snapshots[i].details);
			if (!state || builds[i].time < edges[2 * i] || builds[i].time > snapshots[i].time ||
				snapshots[i].time > edges[2 * i + 1]) {
				return {};
			}
			managed[i] = *state;
		}
		// A row number identifies evidence. It does not order simultaneous events.
		const bool unmanaged = missing.size() == 1 && edges[1] < missing[0] && missing[0] < edges[2];
		const bool observed = unmanaged && recovered.size() == 1 &&
			missing[0] < recovered[0] && recovered[0] < edges[2];
		return Focus {patched, managed[0], managed[1], unmanaged, observed};
	}
};

} // namespace

Timeline Inspect(const std::string& csv, Operation operation, bool locked, bool paired)
{
	Require(csv.size() <= 4 * 1024 * 1024);
	Timeline result;
	Inquiry inquiry;
	Text process, thread;
	std::size_t number {};
	Instant previous = Instant::min();
	for (const auto line : csv | std::views::split('\n')) {
		Text row {line};
		if (row.ends_with('\r')) { row.remove_suffix(1); }
		if (row.empty() && line.end() == csv.end()) { break; }
		Require(++number <= 20'001);
		const auto fields = Columns(row);
		if (number == 1) {
			Require(fields == std::array<Text, 6> {"utc", "pid", "tid", "source", "event", "details"});
			continue;
		}
		const auto& [utc, pid, tid, source, event, details] = fields;
		const auto time = Timestamp(utc);
		Require(time >= previous);
		previous = time;
		if (number == 2) {
			Require(source == "win32" && event == "baseline" && Positive(pid) && Positive(tid) &&
				Has(details, "stable=True") && !Has(details, "stable=False"));
			process = pid;
			thread = tid;
		}
		if (source == "win32" && event == "target.retry") { result.manual = true; }
		if (source == "win32" && (event == "session.lock" || event == "session.unlock")) {
			inquiry.bounds.push_back(event);
			continue;
		}
		if (pid != process || tid != thread) { continue; }
		if (source == "win32" && (event == "before" || event == "after" || event == "tip.reply")) {
			inquiry.bounds.push_back(event);
			if (event != "tip.reply" || details == "Acknowledged") {
				inquiry.edges.push_back(time);
			}
		}
		if (source == "mozkey" && event == "tip.focus.snapshot") { inquiry.snapshots.push_back({time, details}); }
		if (source == "mozkey" && event == "tip.diagnostic.build") { inquiry.builds.push_back({time, details}); }
		const auto stage = Identify(source, event, details);
		if (stage.label) {
			result.evidence.push_back({{"row", number}, {"stage", stage.label}});
		}
		if ((stage.signal == Signal::Key && operation == Operation::Toggle) ||
			(stage.signal == Signal::Mode && operation == Operation::ClickLeft)) {
			inquiry.missing.push_back(time);
		}
		if (stage.signal == Signal::Recovered) { inquiry.recovered.push_back(time); }
	}
	Require(number >= 2);
	if (paired) { result.focus = inquiry.Pair(locked); }
	return result;
}

} // namespace mozkey::analysis
