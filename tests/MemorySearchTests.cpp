// The words and the matching of the memory search (kernel/memorySearch.h).
#include "kernel/memorySearch.h"

#include <bit>
#include <cstdio>
#include <cstdlib>
#include <random>

using namespace Libs::LibKernel::MemorySearch;

#define CHECK(condition)                                                                           \
	do {                                                                                           \
		if (!(condition)) {                                                                        \
			std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                   \
			std::exit(1);                                                                          \
		}                                                                                          \
	} while (false)

int main() {
	const auto words = ParseWords(" f15  i-2 x3f800000 * f0.5");
	CHECK(words && words->size() == 5);
	CHECK((*words)[0].value == std::bit_cast<uint32_t>(15.0f) && (*words)[1].value == 0xfffffffeu);
	CHECK((*words)[2].value == 0x3f800000u && (*words)[3].any && (*words)[4].value == std::bit_cast<uint32_t>(0.5f));
	CHECK(ParseWords("") && ParseWords("")->empty());
	for (const char* bad: {"15", "f", "fx", "i1.5", "i", "x", "xg", "f1 q", "x100000000", "**"}) CHECK(!ParseWords(bad));

	std::mt19937 random(3);
	for (int round = 0; round < 2000; round++) {
		std::vector<uint32_t> memory(random() % 40);
		for (auto& word: memory) word = random() % 3;
		std::vector<Word> pattern(1 + random() % 4);
		bool              all_any = true;
		for (auto& word: pattern) {
			word    = random() % 3 == 0 ? Word {.any = true} : Word {.value = static_cast<uint32_t>(random() % 3)};
			all_any = all_any && word.any;
		}
		std::vector<size_t> expected, found;
		for (size_t at = 0; !all_any && at + pattern.size() <= memory.size(); at++) {
			bool same = true;
			for (size_t i = 0; i < pattern.size(); i++) same = same && (pattern[i].any || pattern[i].value == memory[at + i]);
			if (same) expected.push_back(at);
		}
		Match(memory, pattern, &found);
		CHECK(found == expected);
	}
	std::puts("memory search: ok");
	return 0;
}
