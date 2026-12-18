#include "interop/EtwTraceSession.hpp"
#include "PrintLine.hpp"

#include <algorithm>
#include <cstdio>
#include <span>
#include <string_view>

namespace {

constexpr std::string_view kSessionPrefix {"Mozkey472-"};

bool ValidSessionName(std::wstring_view name)
{
	const bool has_session_prefix = std::ranges::starts_with(name, kSessionPrefix);
	const bool has_session_id = name.size() == kSessionPrefix.size() + 32;

	if (!has_session_prefix || !has_session_id) {
		return false;
	}

	const auto session_id = name.substr(kSessionPrefix.size());
	return session_id.find_first_not_of(L"0123456789abcdef") == std::wstring_view::npos;
}

} // namespace

int RunTraceControl(int argc, wchar_t** argv)
{
	const std::span args {argv, static_cast<std::size_t>(argc)};
	const bool has_valid_session = args.size() >= 3 && ValidSessionName(args[2]);

	if (has_valid_session) {
		const std::wstring_view command {args[1]};
		const bool is_start_request = args.size() == 4 && command == L"start";
		const bool is_stop_request = args.size() == 3 && command == L"stop";
		const bool is_query_request = args.size() == 3 && command == L"query";

		if (is_start_request) {
			const std::wstring_view path {args[3]};
			const bool path_fits_buffer = path.size() <= mozkey::trace::kMaxTracePathLength;

			if (path_fits_buffer) {
				return mozkey::trace::StartTraceSession(args[2], path);
			}
		}

		if (is_stop_request) {
			return mozkey::trace::StopTraceSession(args[2]);
		}

		if (is_query_request) {
			return mozkey::trace::QueryTraceSession(args[2]);
		}
	}

	const auto executable = std::filesystem::path(args.empty() ? L"" : args.front()).filename().u8string();
	const auto program = executable.empty()
		? std::string_view("MozkeyTraceControl.exe")
		: std::string_view(reinterpret_cast<const char*>(executable.data()), executable.size());

	mozkey::PrintLine(stderr, R"(usage: {0} start {1}<hex-id> <path.etl> {0} stop|query {1}<hex-id>)", program, kSessionPrefix);

	return mozkey::trace::kInvalidTraceCommandExitStatus;
}

#ifndef MOZKEY_RESIDENT
int wmain(int argc, wchar_t** argv)
{
	return RunTraceControl(argc, argv);
}
#endif
