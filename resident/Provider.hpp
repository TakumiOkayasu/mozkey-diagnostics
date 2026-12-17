#pragma once

#include "../interop/EtwProviderIds.hpp"
#include <cstring>
#include <evntrace.h>
#include <string_view>
#include <vector>

namespace resident {
// The diagnostic TIP registers this GUID on process attach. Registration
// alone cannot establish which thread, input profile or key was active.
inline std::string_view Registration(DWORD processId) {
	if (!processId) {
		return "unknown";
	}
	auto provider = mozkey::trace::kMozkeyProvider;
	constexpr ULONG initialBytes = 4096;
	std::vector<unsigned char> buffer(initialBytes);
	ULONG used {};
	auto query = [&] {
		return EnumerateTraceGuidsEx(
			TraceGuidQueryInfo,
			&provider,
			sizeof(provider),
			buffer.data(),
			static_cast<ULONG>(buffer.size()),
			&used
		);
	};
	auto status = query();
	if (status == ERROR_INSUFFICIENT_BUFFER) {
		buffer.resize(used);
		status = query();
	}
	if (status == ERROR_WMI_GUID_NOT_FOUND || status == ERROR_NOT_FOUND) {
		return "notObserved";
	}
	TRACE_GUID_INFO header {};
	if (status != ERROR_SUCCESS || used < sizeof(header) || used > buffer.size()) {
		return "unknown";
	}
	std::memcpy(&header, buffer.data(), sizeof(header));
	std::size_t offset = sizeof(header);
	for (ULONG index = 0; index < header.InstanceCount; ++index) {
		TRACE_PROVIDER_INSTANCE_INFO instance {};
		if (used - offset < sizeof(instance)) {
			return "unknown";
		}
		std::memcpy(&instance, buffer.data() + offset, sizeof(instance));
		if (instance.Pid == processId) {
			return "registered";
		}
		if (index + 1 == header.InstanceCount) {
			break;
		}
		if (instance.NextOffset < sizeof(instance) || instance.NextOffset > used - offset) {
			return "unknown";
		}
		offset += instance.NextOffset;
	}
	return "notObserved";
}
} // namespace resident
