#include "Recording.hpp"
#include "../../interop/EtwEventCatalog.hpp"

#include <nlohmann/json.hpp>

#include <charconv>
#include <format>
#include <regex>
#include <set>
#include <sstream>

namespace mozkey::manual::detail {
namespace {
using Json = nlohmann::json;

void Require(bool valid) {
	if (!valid) {
		throw std::runtime_error("Invalid recording metadata");
	}
}

Json Document(const std::string &text) {
	std::set<std::string> fields;
	auto document = Json::parse(text, [&](int depth, Json::parse_event_t event, const Json &value) {
		Require(depth < 16);
		if (depth == 1 && event == Json::parse_event_t::key) {
			Require(fields.insert(value.get<std::string>()).second);
		}
		return true;
	});
	Require(document.is_object());
	return document;
}

std::string_view Trim(std::string_view text) {
	const auto first = text.find_first_not_of(" \r\n\t");
	if (first == text.npos) {
		return {};
	}
	return text.substr(first, text.find_last_not_of(" \r\n\t") - first + 1);
}

std::optional<std::uint32_t> Status(std::string_view log, std::string_view prefix) {
	std::optional<std::uint32_t> code;
	std::istringstream input {std::string {log}};
	for (std::string field; input >> field;) {
		if (!field.starts_with(prefix)) {
			continue;
		}
		const auto end = field.data() + field.size();
		std::uint32_t value {};
		const auto parsed = std::from_chars(field.data() + prefix.size(), end, value);
		if (code || parsed.ec != std::errc {} || parsed.ptr != end) {
			return {};
		}
		code = value;
	}
	return code;
}

bool Stopped(std::optional<std::uint32_t> status) {
	return status == 0 || status == 234 || status == 4201;
}

bool Enabled(std::string_view start) {
	return Status(start, "start_status=") == 0 && Status(start, "mozkey_enable=") == 0 &&
		Status(start, "windows_tsf_enable=") == 0 && Status(start, "windows_tsf_ui_enable=") == 0;
}

void CheckTime(const std::string &value) {
	static const std::regex iso {
		R"([0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(\.[0-9]{1,7})?(Z|[+-][0-9]{2}:[0-9]{2}))"
	};
	Require(std::regex_match(value, iso));
}

void CopyTime(const Json &source, Json &result, const char *key) {
	if (!source.contains(key) || source.at(key).is_null()) {
		return;
	}
	const auto value = source.at(key).get<std::string>();
	CheckTime(value);
	result[key] = value;
}
} // namespace

std::string CompletionTime(std::string_view text) {
	std::string value {Trim(text)};
	CheckTime(value);
	return value;
}

std::string Recording::Session() const {
	return "Mozkey472-" + folder.substr(folder.size() - 32);
}

Recording Current(std::string_view text) {
	text = Trim(text);
	const bool done = text.starts_with("done:");
	if (done) {
		text.remove_prefix(5);
	}
	static const std::regex pattern {R"(capture-[0-9]{8}-[0-9]{6}-[a-f0-9]{32})"};
	Require(std::regex_match(text.begin(), text.end(), pattern));
	return {std::string {text}, done};
}

Recovery TraceRecovery(std::string_view start, std::string_view stop, std::string_view attempted,
	std::string_view session, bool hasTrace) {
	if (Stopped(Status(stop, "control_status=")) || Stopped(Status(start, "stop_status="))) {
		return Recovery::NoStop;
	}
	// An explicit failure, ambiguous result or collision never proves ownership.
	if (!Trim(start).empty()) {
		const auto started = Status(start, "start_status=");
		if (!started) {
			return Recovery::Unconfirmed;
		}
		return *started == 0 ? Recovery::Stop : Recovery::NoStop;
	}
	if (!hasTrace) {
		return Recovery::NoStop;
	}
	return Trim(attempted) == session ? Recovery::Stop : Recovery::Unconfirmed;
}

Manifest ReadManifest(const Recording &recording, const std::string &text) {
	const auto source = Document(text);
	Require(source.at("Session") == recording.Session());
	const bool bundle = source.value("Bundle", false);
	const bool encrypt = source.value("Encrypt", false);
	const bool manual = source.value("ManualVersion", 0) == 1;
	Json result {{"Session", recording.Session()}, {"Bundle", bundle}, {"Encrypt", encrypt}};
	CopyTime(source, result, "RecordingStartUtc");
	CopyTime(source, result, "RecordingStartJst");
	for (const auto key : {"SnapshotsOnlyRequested", "FocusSafeRequested"}) {
		if (source.contains(key)) {
			result[key] = source.at(key).get<bool>();
		}
	}
	if (source.contains("ActiveMinutes") && !source.at("ActiveMinutes").is_null()) {
		const auto &minutes = source.at("ActiveMinutes");
		Require(minutes.is_number_unsigned() && minutes <= 240);
		result["ActiveMinutes"] = minutes;
	}
	if (manual) {
		result["ManualVersion"] = 1;
	}
	const bool required = manual && source.value("RequireEtw", false);
	if (required) {
		Require(source.at("SnapshotsOnlyRequested") == false);
		result["RequireEtw"] = true;
	}
	return {bundle, encrypt, manual, result.dump(), required};
}

Manifest Begin(const Recording &recording, const Request &request, Clock::time_point start) {
	Json data {
		{"Session", recording.Session()}, {"Bundle", true}, {"Encrypt", request.encrypt}, {"ManualVersion", 1},
		{"RecordingStartUtc", Time(start, false)}, {"RecordingStartJst", Time(start, true)},
		{"SnapshotsOnlyRequested", !request.require_etw}, {"FocusSafeRequested", request.action != Action::Record}
	};
	if (request.require_etw) {
		data["RequireEtw"] = true;
	}
	if (request.minutes.count()) {
		data["ActiveMinutes"] = request.minutes.count();
	}
	return {true, request.encrypt, true, data.dump(), request.require_etw};
}

archive::Entry Mark(const Request &request, Clock::time_point marked, Clock::time_point read,
	const std::optional<observation::Snapshot> &snapshot, std::uint32_t suffix, bool resultOnly) {
	const auto prefix = request.action == Action::Snapshot ? "snapshot" : "marks";
	const auto name = std::format("{}-{}-{}-{:08x}.json", prefix, FileTime(marked), request.step, suffix);
	Json data {
		{"MarkerUtc", Time(marked, false)}, {"MarkerJst", Time(marked, true)}, {"Step", request.step},
		{"OperatorResult", Name(request.result)}, {"OperationUtc", nullptr}, {"OperationJst", nullptr},
		{"SnapshotUtc", nullptr}, {"SnapshotJst", nullptr}, {"SnapshotStatus", resultOnly ? "NotRequested" : "Unavailable"}
	};
	if (snapshot && !resultOnly) {
		data.update({
			{"SnapshotStatus", "Captured"}, {"SnapshotUtc", Time(read, false)}, {"SnapshotJst", Time(read, true)},
			{"ForegroundStableDuringRead", true}, {"GuiFocusQuerySucceeded", true}, {"FocusPresent", true},
			{"ForegroundProcessId", snapshot->process_id}, {"FocusThreadId", snapshot->thread_id},
			{"CaretPresent", snapshot->caret}, {"GuiMenuActive", snapshot->menu}, {"GuiMenuOwnerPresent", snapshot->menu_owner}
		});
		if (snapshot->layout) {
			data["KeyboardLayout"] = std::format("0x{:08X}", snapshot->layout);
		}
	}
	return {name, data.dump()};
}

archive::Entry ShareMarker(std::string name, const std::string &text) {
	const auto source = Document(text);
	static const std::regex file {R"(marks-[0-9]{8}-[0-9]{9}-([a-zA-Z0-9][a-zA-Z0-9-]{0,31})-[a-f0-9]{8}\.json)"};
	std::smatch matched;
	Require(std::regex_match(name, matched, file) && source.at("Step") == matched[1].str());
	const auto &outcome = source.at("OperatorResult");
	Require(outcome == "Observed" || outcome == "Works" || outcome == "Fails" || outcome == "MenuOpens" ||
		outcome == "NoMenu" || outcome == "SymptomConfirmed" || outcome == "SymptomNotObserved");
	const auto &status = source.at("SnapshotStatus");
	Require(status == "Captured" || status == "NotRequested" || status == "Unavailable" || status == "Pending");
	Json result {
		{"Step", matched[1].str()}, {"OperatorResult", outcome}, {"SnapshotStatus", status},
		{"SnapshotUtc", nullptr}, {"SnapshotJst", nullptr}, {"OperationUtc", nullptr}, {"OperationJst", nullptr}
	};
	for (const auto key : {"MarkerUtc", "MarkerJst", "SnapshotUtc", "SnapshotJst", "OperationUtc", "OperationJst"}) {
		CopyTime(source, result, key);
	}
	if (status == "Captured" && source.value("ForegroundStableDuringRead", false)) {
		result["ForegroundStableDuringRead"] = true;
		for (const auto key : {"ForegroundProcessId", "FocusThreadId"}) {
			if (source.contains(key)) {
				const auto &id = source.at(key);
				Require(id.is_number_unsigned() && id <= UINT32_MAX);
				result[key] = id;
			}
		}
		for (const auto key : {"GuiFocusQuerySucceeded", "FocusPresent", "CaretPresent", "GuiMenuActive", "GuiMenuOwnerPresent"}) {
			if (source.contains(key)) {
				result[key] = source.at(key).get<bool>();
			}
		}
		if (source.contains("KeyboardLayout") && !source.at("KeyboardLayout").is_null()) {
			static const std::regex layout {R"(0x[0-9A-Fa-f]{8})"};
			const auto value = source.at("KeyboardLayout").get<std::string>();
			if (std::regex_match(value, layout)) {
				result["KeyboardLayout"] = value;
			}
		}
	}
	return {std::move(name), result.dump()};
}

bool TraceMetadata::CanRead(std::string_view start, std::string_view stop) {
	return Enabled(start) && Stopped(Status(stop, "control_status="));
}

void TraceMetadata::Include(const archive::Entry &marker) {
	const auto data = Document(marker.data);
	if (data.at("SnapshotStatus") != "Captured" || !data.value("ForegroundStableDuringRead", false) ||
		!data.value("GuiFocusQuerySucceeded", false) || !data.value("FocusPresent", false)) {
		return;
	}
	const auto pid = data.value("ForegroundProcessId", std::uint32_t {});
	const auto tid = data.value("FocusThreadId", std::uint32_t {});
	if (pid && tid) {
		targets_.emplace(pid, tid);
	}
}

void TraceMetadata::Visit(const trace::Event &event) {
	if (!targets_.contains({event.process_id, event.thread_id})) {
		return;
	}
	using enum trace::Provider;
	switch (event.provider) {
	case kMozkey:
		++mozkey_;
		break;
	case kWindowsTsf:
		tsf_ += std::ranges::contains(trace::kWindowsTsfEvents, event.id, &trace::WindowsEvent::id);
		break;
	case kWindowsTsfUi:
		ui_ += std::ranges::contains(trace::kWindowsTsfUiEvents, event.id, &trace::WindowsEvent::id);
		break;
	}
}

std::string TraceMetadata::Report(const std::string &capture, std::string_view start,
	std::string_view stop, const std::optional<trace::Summary> &read) const {
	auto result = Document(capture);
	auto &data = result["Etw"];
	const auto started = Status(start, "start_status=");
	const auto stopped = Status(stop, "control_status=");
	const auto events = Status(stop, "events_lost=");
	const auto buffers = Status(stop, "log_buffers_lost=");
	const bool available = read && CanRead(start, stop);
	if (started) {
		data["StartStatus"] = *started;
	}
	if (stopped) {
		data["ControlStatus"] = *stopped;
	}
	data["ProvidersEnabled"] = Enabled(start);
	data["Read"] = available;
	data["LossKnown"] = available && stopped == 0 && events && buffers;
	if (available) {
		data["EventsLost"] = std::max(read->events_lost, events.value_or(0));
		data["BuffersLost"] = std::max(read->buffers_lost, buffers.value_or(0));
		data["MarkedThreadPairs"] = targets_.size();
		data["MozkeyProviderRecords"] = mozkey_;
		data["WindowsTsfRecords"] = tsf_;
		data["WindowsTsfUiRecords"] = ui_;
	}
	return result.dump();
}

} // namespace mozkey::manual::detail
