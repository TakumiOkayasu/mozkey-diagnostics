#pragma once

#include "../../interop/EtwTraceReader.hpp"

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>

namespace mozkey::observation {

enum class Failure {
	Cancelled, TargetUnavailable, FocusChanged, ProtectedInput, LockNotObserved,
	TargetNotRestored, RegistrationConflict, ObservationInterrupted, TipNoReply
};

enum class TipRequest { Disabled, Optional, Required, Recovery };
enum class Reply { NotRequested, Unavailable, NoReply, Rejected, Acknowledged };
enum class Return { NoLock, Automatic, Manual };
enum class KeyEvidence { NotObserved, AltOnly, AltToggle, SingleToggle, Incomplete, Ambiguous };

using Cancelled = std::function<bool()>;

struct Selection {
	std::uintptr_t edit_window {};
	std::wstring process_name {};
};

struct Options {
	bool locked {};
	TipRequest tip = TipRequest::Optional;
	std::chrono::seconds lock_timeout {1200};
};

struct Prompts {
	std::function<void()> lock;
	std::function<void()> retry;
	std::function<void()> operate;
};

namespace detail {
struct Focus;
}

class Target {
	friend struct detail::Focus;
	std::uintptr_t window_;
	std::uintptr_t edit_;
	std::uint32_t process_;
	std::uint32_t thread_;

	explicit Target(const detail::Focus &);

public:
	bool operator==(const Target &) const = default;
};

// ETL timestamps are only used by the trace reader. A matching interval alone
// cannot establish that a callback belongs to a particular key or input field.
struct Inquiry {
	trace::Timestamp start;
	trace::Timestamp finish;
	Reply reply;

	[[nodiscard]] bool Acknowledged() const { return reply == Reply::Acknowledged; }
	[[nodiscard]] bool Includes(trace::Timestamp time) const {
		return Acknowledged() && start <= time && time <= finish;
	}
};

struct Observation {
	std::uint32_t process_id;
	std::uint32_t thread_id;
	Inquiry before;
	Inquiry after;
	Return restoration;
	KeyEvidence keys;
	std::optional<trace::Timestamp> unlock;
	std::optional<trace::Timestamp> retry;
	// Private to the live v3 exchange. Never serialize it into a report.
	std::uint32_t recovery_ticket {};

	[[nodiscard]] bool Includes(const trace::Event &event) const;
	[[nodiscard]] bool DuringReturn(const trace::Event &event) const;
};

// Metadata only. No application names, window handles or text leave the reader.
struct Snapshot {
	std::uint32_t process_id;
	std::uint32_t thread_id;
	std::uint32_t layout;
	bool caret;
	bool menu;
	bool menu_owner;
};

// The opaque target can be compared locally but must never be shared.
struct FocusedSnapshot {
	Snapshot snapshot;
	Target target;
};

[[nodiscard]] std::expected<FocusedSnapshot, Failure> ReadFocusedSnapshot();
[[nodiscard]] std::expected<Snapshot, Failure> ReadSnapshot();

// Both operations run synchronously on the calling worker thread.
[[nodiscard]] std::expected<Target, Failure> SelectTarget(const Selection &, const Cancelled &);
[[nodiscard]] std::expected<Observation, Failure> ObserveToggle(
	const Target &, const Options &, const Prompts &, const Cancelled &);

} // namespace mozkey::observation
