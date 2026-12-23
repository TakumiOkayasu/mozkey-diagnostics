#include <filesystem>
#include <fstream>
#include <string_view>

// A synthetic decoder for publication tests. Never starts ETW or loads a TIP.
int main(int argc, char** argv)
{
	if (argc != 2 || std::string_view {argv[1]} != "--self-test") {
		return 2;
	}
	if (std::filesystem::exists("fail")) {
		return 1;
	}
	if (std::filesystem::exists("change")) {
		std::ofstream {"PrintLine.hpp"} << "changed during self-test";
	}
	return 0;
}
