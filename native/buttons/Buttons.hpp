#pragma once

#include "../diagnosis/Hardware.hpp"

#include "Operation.hpp"
#include "../archive/Archive.hpp"

namespace mozkey::buttons {

enum class Answer { Yes, No, Unknown };

class Diagnosis {
public:
	void Add(Operation operation, const observation::Observation& observed, Answer answer);
	void Visit(const trace::Event& event);
	[[nodiscard]] archive::Entries Render(bool complete, diagnosis::Hardware hardware = {}) const;

private:
	struct Trial {
		Operation operation;
		observation::Observation observed;
		Answer answer;
		unsigned left {};
		unsigned right {};
		std::optional<trace::Timestamp> click {};
		std::optional<trace::Timestamp> popup {};
		std::optional<trace::Timestamp> openChange {};
		bool invalid {};
	};
	std::vector<Trial> trials_;
};

} // namespace mozkey::buttons
