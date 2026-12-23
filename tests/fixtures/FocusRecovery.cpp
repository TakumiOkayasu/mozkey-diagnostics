// Compile the pinned lookup methods against a minimal document and registration
// double. No Windows session, input hooks, server or installed IME are involved.
#include <cassert>
#include <initializer_list>
#include <map>
#include <memory>
#include <string_view>
#include <utility>

#ifdef NDEBUG
#error Focus recovery checks require assertions.
#endif

constexpr int S_OK = 0;
struct ITfDocumentMgr {};
namespace wil {
template <typename T>
using com_ptr_nothrow = std::unique_ptr<T>;
}

struct ITfContext {
	bool attached = true;
	int status = S_OK;
	int queries = 0;
	int GetDocumentMgr(std::unique_ptr<ITfDocumentMgr>* document) {
		++queries;
		if (attached) {
			*document = std::make_unique<ITfDocumentMgr>();
		}
		return status;
	}
};

struct TipPrivateContext {};
struct Wrapper {
	TipPrivateContext value;
	TipPrivateContext* get() { return &value; }
};

struct Service {
	std::map<ITfContext*, std::unique_ptr<Wrapper>> private_context_map_;
	bool thread_mgr_ = true;
	bool diagnostic = true;
	bool allow_registration = true;
	int attempts = 0;
	int replies = 0;
	bool document = false;
	bool managed = false;

	bool CanTraceInputDiagnostic() const { return diagnostic; }
	void TraceTipDiagnostic(std::wstring_view name, std::initializer_list<std::pair<std::wstring_view, bool>> fields) {
		assert(name == L"tip.context.recovery" && fields.size() == 2);
		assert(fields.begin()->first == L"document" && (fields.begin() + 1)->first == L"managed");
		document = fields.begin()->second;
		managed = (fields.begin() + 1)->second;
		++replies;
	}
	void EnsurePrivateContextExists(ITfContext* context) {
		++attempts;
		if (allow_registration) {
			private_context_map_.try_emplace(context, std::make_unique<Wrapper>());
		}
	}

#include "lookup.inc"
};

int main() {
	constexpr bool kRecovery = Service::kRecovery;
	for (auto lookup : {&Service::TestKey, &Service::Key, &Service::Open}) {
		Service service;
		ITfContext target;
		assert(!(service.*lookup)(nullptr));
		assert(bool((service.*lookup)(&target)) == kRecovery);
		assert(service.attempts == int(kRecovery) && service.replies == int(kRecovery));
		assert(service.managed == kRecovery && service.document == kRecovery);

		// A second lookup on an existing context must neither register nor claim recovery.
		if (!kRecovery) {
			service.EnsurePrivateContextExists(&target);
		}
		const auto attempts = service.attempts;
		const auto queries = target.queries;
		auto* existing = service.GetPrivateContext(&target);
		assert(existing && (service.*lookup)(&target) == existing);
		assert(service.attempts == attempts && target.queries == queries && service.replies == int(kRecovery));

		for (auto absent : {ITfContext{false}, ITfContext{true, -1}, ITfContext{true, 1}}) {
			Service detached;
			assert(!(detached.*lookup)(&absent));
			assert(detached.attempts == 0 && detached.replies == int(kRecovery));
			assert(!detached.document && !detached.managed);
		}
		Service inactive;
		inactive.thread_mgr_ = false;
		assert(!(inactive.*lookup)(&target));
		assert(inactive.attempts == 0 && inactive.replies == 0);

		Service failed;
		failed.allow_registration = false;
		assert(!(failed.*lookup)(&target));
		assert(failed.document == kRecovery && !failed.managed && failed.replies == int(kRecovery));

		Service suppressed;
		suppressed.diagnostic = false;
		assert(bool((suppressed.*lookup)(&target)) == kRecovery && suppressed.replies == 0);
	}
}
