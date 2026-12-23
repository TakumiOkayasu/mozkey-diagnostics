#include "../resident/Evidence.hpp"

#include <cassert>

#ifdef NDEBUG
#error Contract checks require assertions in every build configuration.
#endif

int main()
{
	using namespace resident;
	// The target can regain focus within the same timestamp and on the same thread.
	const std::string state = "t,11,22,resident,,state,focus=true";
	const std::string marker = "t,11,22,resident,,marker,focus=true result=stuck";
	for (const auto &boundary : {"t,11,22,resident,,lock,", "t,11,22,resident,,unlock,",
		 "t,11,22,resident,,state,focus=false", "t,11,33,resident,,state,focus=true"}) {
		std::vector<std::string> lines {
			state, "t,11,22,mozkey,0,tip.keyboard.down,key=25", boundary,
			"t,11,22,mozkey,0,tip.keyboard.up,key=25", state,
			"t,11,22,mozkey,0,tip.keyboard.observation,tested=1 down=0 preserved=0 toggle=1",
			"t,11,22,mozkey,0,tip.keyboard.down,key=25", marker, marker,
		};
		const auto counts = LimitToMarkedTargets(lines);
		assert(counts.tip == 3 && lines.size() == 8);
		const auto evidence = CollectEvidence(lines);
		assert(evidence.size() == 2);
		assert(evidence[0].markerLine == 8 && evidence[0].keyboard == LineNumbers {7});
		assert(evidence[1].markerLine == 9 && evidence[1].keyboard.empty());
	}

	// Removing the only row that witnessed a focus change must not rejoin
	// the earlier callbacks to a later marker on the same thread.
	for (const auto *boundary : {"private,11,33,resident,,toggle.down,focus=true vk=secret",
		"private,11,22,resident,,toggle.up,focus=false vk=secret"}) {
		std::vector<std::string> lines {
			state, "t,11,22,resident,,toggle.down,focus=true",
			"t,11,22,mozkey,0,tip.keyboard.down,key=25", boundary, boundary,
			state, "u,11,22,mozkey,0,tip.keyboard.up,key=25", marker,
		};
		LimitToMarkedTargets(lines);
		const auto evidence = CollectEvidence(lines);
		assert(evidence.size() == 1 && evidence.front().raw.empty());
		assert(evidence.front().keyboard == LineNumbers {7});
		assert(evidence.front().markerLine == 8);
		assert(lines.at(3) == "t,0,0,resident,,state,focus=false");
		for (const auto &line : lines) {
			assert(!line.contains("private") && !line.contains("secret"));
		}
	}
}
