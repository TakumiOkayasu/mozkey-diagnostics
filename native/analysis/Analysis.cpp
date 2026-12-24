#include "Analysis.hpp"
#include "Immediate.hpp"

#include <algorithm>
#include <iostream>
#include <sstream>

namespace mozkey::analysis {

const std::string& Member(const archive::Entries& entries, std::string_view name)
{
	const auto found = std::ranges::find(entries, name, &archive::Entry::name);
	Require(found != entries.end());
	return found->data;
}

Json Manifest(const archive::Entries& entries, std::string_view name)
{
	std::vector<std::set<std::string>> objects;
	auto validate = [&](int depth, Json::parse_event_t event, const Json& parsed) {
		Require(depth <= 8);
		using enum Json::parse_event_t;
		if (event == object_start) {
			objects.emplace_back();
		} else if (event == key) {
			Require(objects.back().insert(parsed.get<std::string>()).second);
		} else if (event == object_end) {
			objects.pop_back();
		}
		return true;
	};
	auto result = Json::parse(Member(entries, name), validate);
	Require(result.at("schema").is_number_integer() && result.at("schema") == 1);
	return result;
}

Instant Timestamp(std::string_view text)
{
	Require(text.size() >= 20 && text.size() <= 33);
	std::istringstream input {std::string {text}};
	Instant instant;
	input >> std::chrono::parse(text.ends_with('Z') ? "%FT%TZ" : "%FT%T%Ez", instant);
	Require(!input.fail() && input.peek() == std::char_traits<char>::eof());
	return instant;
}

int Run(std::span<const std::wstring_view> args)
{
	try {
		if (args.size() == 2 && args[0] == L"-AnalyzeZip" && !args[1].empty()) {
			std::cout << Analyze(args[1], {}).dump(2) << '\n';
			return 0;
		}
		if (args.size() == 4 && args[0] == L"-AnalyzeZip" && !args[1].empty() &&
			args[2] == L"-RecoveryZip" && !args[3].empty()) {
			std::cout << Analyze(args[1], args[3]).dump(2) << '\n';
			return 0;
		}
		if (args.size() == 6 && args[0] == L"-Action" && args[1] == L"Compare" &&
			args[2] == L"-FailureZip" && args[4] == L"-RecoveryZip") {
			std::cout << CompareResident(args[3], args[5]);
			return 0;
		}
	} catch (const std::exception&) {
		// Never print an archive path, exception value or untrusted row.
		std::cerr << "診断 ZIP の形式、記録の欠落、比較条件を確認してください。\n";
	}
	return 1;
}

} // namespace mozkey::analysis
