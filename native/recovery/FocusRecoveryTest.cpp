// Run the pinned lookup and dispatch code without a TSF installation. The
// document, sink registration, ETW writer and post-lookup key processing are doubles.
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <source_location>
#include <utility>

namespace {
void Check(bool ok, std::source_location at = std::source_location::current()) {
	if (!ok) {
		std::cerr << at.function_name() << " failed at line " << at.line() << '\n';
		std::exit(EXIT_FAILURE);
	}
}

constexpr bool kRecovery = EXPECT_RECOVERY;
using HRESULT = std::int32_t;
using BOOL = int;
using WPARAM = std::uintptr_t;
using LPARAM = std::intptr_t;
using ULONGLONG = std::uint64_t;
constexpr int S_OK = 0, S_FALSE = 1, FALSE = 0;
constexpr int VK_SHIFT = 16, VK_MENU = 18, VK_LWIN = 91, VK_RWIN = 92;
constexpr int VK_LSHIFT = 160, VK_RMENU = 165;
constexpr ULONGLONG GetTickCount64() { return 100; }

namespace wil {
template<typename T>
using com_ptr_nothrow = std::unique_ptr<T>;
}

struct ITfDocumentMgr {};
struct ITfContext {
	HRESULT status = S_OK;
	bool attached = true;
	int queries = 0;

	HRESULT GetDocumentMgr(std::unique_ptr<ITfDocumentMgr>* document) {
		++queries;
		if (attached) {
			*document = std::make_unique<ITfDocumentMgr>();
		}
		return status;
	}
};

struct TipPrivateContext {};
struct PrivateContextWrapper {
	TipPrivateContext context;
	TipPrivateContext* get() { return &context; }
};
#include "Observation.inc"
#ifdef TEST_RECOVERY_WINDOW
#include "Observer.inc"
#endif

struct TipTextService {
	std::map<ITfContext*, std::unique_ptr<PrivateContextWrapper>> private_context_map_;
	bool thread_mgr_ = true;
	bool register_context = true;
	bool recording = false;
	int attempts = 0;
	int writes = 0;
	int processed = 0;
	TipKeyObservation key_observation_;
#ifdef TEST_RECOVERY_WINDOW
	TipRecoveryWindow recovery_window_;
#endif

	bool EnsurePrivateContextExists(ITfContext* context) {
		++attempts;
		return register_context &&
			private_context_map_.try_emplace(context, std::make_unique<PrivateContextWrapper>()).second;
	}

	bool CanTraceInputDiagnostic() const { return recording; }
	bool DiagnosticImeOpen() const { return false; }
	bool IsTipDiagnosticToggleKey(WPARAM key, LPARAM) const { return key == 0x19; }
	bool TraceTipDiagnostic(const wchar_t*, std::initializer_list<std::pair<const wchar_t*, int64_t>>) {
		++writes;
		return false;
	}

	// Sentinel results let the test detect a dispatch that swallows an error
	// or changes the handler's decision to consume the key.
	HRESULT Process(TipPrivateContext* context, BOOL* eaten) {
		Check(context != nullptr);
		++processed;
		*eaten = 1;
		return -42;
	}

#include "Lookup.inc"
};

void CheckLookup(auto lookup) {
	TipTextService service;
	ITfContext target;
	Check(!(service.*lookup)(nullptr));
	Check(service.attempts == 0);
	auto* first = (service.*lookup)(&target);
	Check((first != nullptr) == kRecovery);
	Check(target.queries == int(kRecovery) && service.attempts == int(kRecovery));
	if (!kRecovery) {
		service.EnsurePrivateContextExists(&target);
	}
	auto* existing = service.GetPrivateContext(&target);
	Check(existing && (service.*lookup)(&target) == existing);
	Check(target.queries == int(kRecovery) && service.attempts == 1);

	for (auto absent : {ITfContext {S_OK, false}, ITfContext {S_FALSE}, ITfContext {-1}}) {
		Check(!(service.*lookup)(&absent));
		Check(absent.queries == int(kRecovery) && service.attempts == 1);
	}

	ITfContext other;
	service.thread_mgr_ = false;
	Check(!(service.*lookup)(&other));
	Check(other.queries == 0 && service.attempts == 1);
	service.thread_mgr_ = true;
	service.register_context = false;
	Check(!(service.*lookup)(&other));
	Check(other.queries == int(kRecovery) && service.attempts == 1 + int(kRecovery));
	service.register_context = true;
	auto* retry = (service.*lookup)(&other);
	Check((retry != nullptr) == kRecovery && retry != existing);
	Check(other.queries == 2 * int(kRecovery) && service.attempts == 1 + 2 * int(kRecovery));
}

void CheckDispatch(bool recording, bool preexisting) {
	TipTextService service;
	ITfContext target;
	if (preexisting) {
		service.EnsurePrivateContextExists(&target);
	}
	service.recording = recording;
	service.key_observation_.Begin(1, GetTickCount64());
#ifdef TEST_RECOVERY_WINDOW
	const auto identity = reinterpret_cast<uintptr_t>(&target);
	Check(service.recovery_window_.Begin(2, identity, GetTickCount64()));
#endif
	const bool managed = preexisting || kRecovery;
	const auto dispatch = [&](auto handler, TipKeyObservation::Callback phase) {
		BOOL eaten = -1;
		const auto result = service.DispatchKeyWithDiagnostic(
			L"", L"", handler, &target, 0x19, 0, &eaten, phase);
		Check(result == (managed ? -42 : S_OK));
		Check(eaten == int(managed));
		Check(service.attempts == int(managed));
		Check(target.queries == int(kRecovery && !preexisting));
	};
	dispatch(TipTextService::OnTestKey, TipKeyObservation::kTest);
	auto* before = service.GetPrivateContext(&target);
	dispatch(TipTextService::OnKey, TipKeyObservation::kDown);
	Check(service.GetPrivateContext(&target) == before);
	Check(service.processed == (managed ? 2 : 0));
	Check(service.writes == (recording ? 4 : 0));
	const auto observed = service.key_observation_.Finish(1, GetTickCount64());
	Check(recording ? observed && observed->tested && observed->down && observed->toggle : !observed);
#ifdef TEST_RECOVERY_WINDOW
	const auto complete = service.recovery_window_.Finish(2, identity, GetTickCount64());
	Check(complete == (recording && !preexisting));
#endif
}
} // namespace

int main() {
	CheckLookup(&TipTextService::TestKey);
	CheckLookup(&TipTextService::Key);
	CheckLookup(&TipTextService::Open);
	for (bool recording : {false, true}) {
		CheckDispatch(recording, false);
		CheckDispatch(recording, true);
	}
}
