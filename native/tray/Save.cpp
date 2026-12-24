#include "Save.hpp"

#include <sstream>
#include <stdexcept>
#include <utility>

namespace mozkey::tray {

archive::Entries Prepare(std::vector<std::string> rows, const resident::TrayReport& report)
{
	std::ostringstream json;
	std::ostringstream csv;
	json.exceptions(std::ios::failbit | std::ios::badbit);
	csv.exceptions(std::ios::failbit | std::ios::badbit);
	report.Write(rows, json, csv);
	return {
		archive::Entry {"report.json", std::move(json).str()},
		archive::Entry {"timeline.csv", std::move(csv).str()}
	};
}

void PendingExport::Batch::Publish()
{
	if (prepare) {
		entries = prepare();
		prepare = nullptr; // Release the raw history. Retry only the verified shareable content.
	}
	archive::Save(destination, entries);
}

void PendingExport::Start(std::filesystem::path destination, PrepareEntries prepare)
{
	if (batch_ || !prepare) {
		throw std::logic_error("Cannot replace a pending tray capture");
	}
	batch_.emplace(Batch {std::move(destination), std::move(prepare), {}});
	work_ = std::async(std::launch::async, &Batch::Publish, &*batch_);
}

bool PendingExport::Ready() const
{
	return work_.valid() && work_.wait_for(std::chrono::seconds {0}) == std::future_status::ready;
}

bool PendingExport::Finish()
{
	if (!batch_) {
		return false;
	}
	if (work_.valid()) {
		work_.get();
	} else {
		// A prior get() reported a failure. The caller requested a retry.
		batch_->Publish();
	}
	batch_.reset();
	return true;
}

} // namespace mozkey::tray
