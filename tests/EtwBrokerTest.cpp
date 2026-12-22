#include "../resident/EtwBrokerProtocol.hpp"

#include <array>
#include <cstdlib>

namespace {
using namespace resident::etw_broker;

static_assert(ParseCallerPid(L"1") == 1u);
static_assert(ParseCallerPid(L"4294967295") == 4294967295u);
static_assert(!ParseCallerPid(L""));
static_assert(!ParseCallerPid(L" 41"));
static_assert(!ParseCallerPid(L"41 /run"));
static_assert(!ParseCallerPid(L"4294967296"));
static_assert(!ParseCallerPid(L"0"));
static_assert(!ParseCallerPid(L"01"));
static_assert(!ParseCallerPid(L"0000000000000000000000000000001"));

static_assert(IsNonce(L"0123456789abcdef0123456789abcdef"));
static_assert(!IsNonce(L"0123456789abcdef0123456789abcdeF"));
static_assert(!IsNonce(L"0123456789abcdef0123456789abcde\\"));
static_assert(!IsNonce(L"0123456789abcdef0123456789abcde"));
static_assert(!IsNonce(L"0123456789abcdef0123456789abcdef0"));

static_assert(ParseRequest(std::array {kVersion, 1u}) == Request::kStart);
static_assert(ParseRequest(std::array {kVersion, 2u}) == Request::kStop);
static_assert(ParseRequest(std::array {kVersion, 3u}) == Request::kCopy);
static_assert(!ParseRequest(std::array {kVersion}));
static_assert(!ParseRequest(std::array {kVersion, 1u, 123u}));
static_assert(!ParseRequest(std::array {kVersion + 1, 1u}));
static_assert(!ParseRequest(std::array {kVersion, 0u}));
static_assert(!ParseRequest(std::array {kVersion, 4u}));

static_assert(Allows(CaptureState::kEmpty, Request::kStart));
static_assert(!Allows(CaptureState::kEmpty, Request::kStop));
static_assert(!Allows(CaptureState::kEmpty, Request::kCopy));
static_assert(!Allows(CaptureState::kActive, Request::kStart));
static_assert(Allows(CaptureState::kActive, Request::kStop));
static_assert(!Allows(CaptureState::kActive, Request::kCopy));
static_assert(Allows(CaptureState::kStopped, Request::kStart));
static_assert(Allows(CaptureState::kStopped, Request::kStop));
static_assert(Allows(CaptureState::kStopped, Request::kCopy));

static_assert(ValidTraceSize(1));
static_assert(ValidTraceSize(kMaxTraceBytes));
static_assert(!ValidTraceSize(0));
static_assert(!ValidTraceSize(kMaxTraceBytes + 1));

static_assert(RemainingMilliseconds(100, 100) == 0);
static_assert(RemainingMilliseconds(101, 100) == 0);
static_assert(RemainingMilliseconds(50, 100) == 50);
} // namespace

int main()
{
	return EXIT_SUCCESS;
}
