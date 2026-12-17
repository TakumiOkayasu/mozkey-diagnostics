#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <string_view>

namespace resident {

struct History
{
	std::deque<std::pair<std::uint64_t, std::string>> rows;
	std::uint64_t first {}, deadline {};
	bool truncated {};

	void Add(std::uint64_t now, std::string row)
	{
		if (!deadline) {
			while (!rows.empty() && now - rows.front().first > 60000) {
				rows.pop_front();
			}
		}
		if (rows.size() == 8192) {
			truncated = true;
			rows.pop_front();
		}
		rows.emplace_back(now, std::move(row));
	}

	void Mark(std::uint64_t now, int key, std::string prefix = {})
	{
		Add(now, prefix + (key == 8 ? "ime-x" : key == 9 ? "stuck" : "works"));
		if (!deadline) {
			first = now;
		}
		deadline = now + 10000;
	}

	bool Due(std::uint64_t now) const
	{
		return deadline && (now >= deadline || now - first >= 60000);
	}

	void Reset() { *this = {}; }
};

struct Comparison
{
	struct Sample
	{
		unsigned pid {}, tid {}, layout {};
	};
	Sample failure, success;

	std::string_view Observe(int key, unsigned pid, unsigned tid, unsigned layout)
	{
		if ((key != 9 && key != 10) || !pid || !tid || !layout) {
			return "unknown";
		}
		auto& current = key == 9 ? failure : success;
		const auto& other = key == 9 ? success : failure;
		current = {pid, tid, layout};
		if (pid != other.pid || tid != other.tid) {
			return "unknown";
		}
		return layout == other.layout ? "same" : "changed";
	}
};

class Toggle
{
public:
	bool Accept(unsigned vk, unsigned scan, unsigned flags, bool alt, std::uintptr_t device)
	{
		if (scan != 0x29 || (vk != 0x19 && vk != 0xc0) || flags > 1) {
			return false;
		}
		if (flags == 1) {
			if (key_ != vk || source_ != device) {
				return false;
			}
			key_ = 0;
			return true;
		}
		if (!alt || (key_ == vk && source_ == device)) {
			return false;
		}
		key_ = vk;
		source_ = device;
		return true;
	}

private:
	unsigned key_ {};
	std::uintptr_t source_ {};
};

} // namespace resident
