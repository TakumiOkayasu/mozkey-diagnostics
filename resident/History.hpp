#pragma once
#include <cstdint>
#include <deque>
#include <string>
#include <utility>
namespace resident {
struct History {
	std::deque<std::pair<std::uint64_t, std::string>> rows;
	void Add(std::uint64_t, std::string) {}
	void Mark(std::uint64_t, int) {}
	bool Due(std::uint64_t) const { return false; }
	void Reset() {}
};
struct Toggle {
	bool Accept(unsigned, unsigned, unsigned, bool, std::uintptr_t) { return false; }
};
}
