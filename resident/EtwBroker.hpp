#pragma once

#include "../interop/EtwTraceSession.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>

namespace resident {

struct BrokerStartResult {
	std::uint32_t transport_status {};
	mozkey::trace::TraceStartResult trace {};
	bool stop_required {};
};

struct BrokerStopResult {
	std::uint32_t transport_status {};
	mozkey::trace::TraceControlResult trace {};
};

// Call from the non-elevated process. Serialize requests and connect
// outside the UI thread so UAC and ETW do not interrupt the window message loop.
class EtwBroker {
public:
	static std::uint32_t Launch(std::unique_ptr<EtwBroker> &broker);
	~EtwBroker();

	EtwBroker(const EtwBroker &) = delete;
	EtwBroker &operator=(const EtwBroker &) = delete;

	BrokerStartResult Start();
	BrokerStopResult Stop();
	// Call after Stop() and before the next Start(). The caller writes this file.
	std::uint32_t CopyTrace(const std::filesystem::path &destination);

private:
	struct Connection;
	explicit EtwBroker(std::unique_ptr<Connection> connection);
	std::unique_ptr<Connection> connection_;
};

int RunEtwBroker(std::wstring_view caller_pid, std::wstring_view nonce);

} // namespace resident
