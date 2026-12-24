#pragma once

#include "../../resident/TrayReport.hpp"
#include "../archive/Archive.hpp"

#include <functional>
#include <future>
#include <optional>

namespace mozkey::tray {

[[nodiscard]] archive::Entries Prepare(std::vector<std::string> rows, const resident::TrayReport& report);

// A stopped capture outlives its first write attempt and any subsequent recording.
class PendingExport {
	using PrepareEntries = std::move_only_function<archive::Entries()>;

	struct Batch {
		std::filesystem::path destination;
		PrepareEntries prepare;
		archive::Entries entries;

		void Publish();
	};

	// The future joins before its referenced batch is destroyed.
	std::optional<Batch> batch_;
	std::future<void> work_;

public:
	PendingExport() = default;
	PendingExport(const PendingExport&) = delete;
	PendingExport& operator=(const PendingExport&) = delete;

	void Start(std::filesystem::path destination, PrepareEntries prepare);
	[[nodiscard]] bool Ready() const;
	[[nodiscard]] bool Finish();
};

} // namespace mozkey::tray
