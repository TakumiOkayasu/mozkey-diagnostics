#pragma once

#include "ManualCore.hpp"
#include "../../interop/EtwTraceReader.hpp"

#include <set>
#include <stdexcept>

namespace mozkey::manual::detail {

struct Recording {
	std::string folder;
	bool done {};
	[[nodiscard]] std::string Session() const;
};

[[nodiscard]] std::string CompletionTime(std::string_view text);
[[nodiscard]] Recording Current(std::string_view text);
enum class Recovery { NoStop, Stop, Unconfirmed };
[[nodiscard]] Recovery TraceRecovery(std::string_view start, std::string_view stop,
	std::string_view attempted, std::string_view session, bool hasTrace);

struct Manifest {
	bool bundle {};
	bool encrypt {};
	bool manual {};
	std::string shareable;
	bool require_etw {};

	[[nodiscard]] bool Pending(bool archived) const {
		// A native manifest remains pending until Latest observes the done: marker.
		return bundle && (manual || !archived);
	}
};

[[nodiscard]] Manifest ReadManifest(const Recording &, const std::string &text);
[[nodiscard]] Manifest Begin(const Recording &, const Request &, Clock::time_point start);
[[nodiscard]] archive::Entry ShareMarker(std::string name, const std::string &text);

// A failed StartTrace never grants control. A failed provider enable can
// leave an owned handle when the controller's rollback did not complete.
void WithTrace(auto &session, const auto &monitor) {
	const auto result = session.Start();
	const bool owned = result.start_status == 0 && result.handle != 0;
	try {
		session.Persist(result);
		if (!owned || result.ExitStatus() != 0) {
			throw std::runtime_error("ETW unavailable");
		}
		monitor();
	} catch (...) {
		if (owned) {
			session.Stop(result.handle);
		}
		throw;
	}
	session.Stop(result.handle);
}

// Totals cover the whole recording for marked process/thread pairs. No key,
// callback payload, additional target ID or inferred operation is published.
class TraceMetadata {
public:
	[[nodiscard]] static bool CanRead(std::string_view start, std::string_view stop);
	void Include(const archive::Entry &marker);
	void Visit(const trace::Event &event);
	[[nodiscard]] std::string Report(const std::string &capture, std::string_view start,
		std::string_view stop, const std::optional<trace::Summary> &read) const;

private:
	std::set<std::pair<std::uint32_t, std::uint32_t>> targets_;
	std::uint64_t mozkey_ {};
	std::uint64_t tsf_ {};
	std::uint64_t ui_ {};
};

} // namespace mozkey::manual::detail
