#pragma once

#include <cstdio>
#include <format>
#include <print>
#include <system_error>
#include <utility>

namespace mozkey {

template <typename... Args>
void PrintLine(std::FILE* stream, std::format_string<Args...> format, Args&&... args)
{
	try {
		std::println(stream, format, std::forward<Args>(args)...);
	} catch (const std::system_error&) {
		// A console write failure must not interrupt cleanup or change an exit code.
	}
}

} // namespace mozkey
