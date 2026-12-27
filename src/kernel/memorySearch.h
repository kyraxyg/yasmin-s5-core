#ifndef EMULATOR_SRC_KERNEL_MEMORYSEARCH_H_
#define EMULATOR_SRC_KERNEL_MEMORYSEARCH_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Looks for values in the game's memory and changes them, to try the game's own settings without a new start
// (live knob mem=<command>, so only with KYTY_LIVE_KNOBS=1):
//
//   find f15 f20 i3 *      places that hold these 32-bit words one after another: f a float, i an integer,
//                          x a hexadecimal word, * anything
//   next f5                of the places found last, those that hold these words now
//   show <address> <n>     n words from a hexadecimal address
//   set <address> f5 i1    writes words (* leaves one as it is)
//
// Results go to the log as [mem] lines.
namespace Libs::LibKernel::MemorySearch {

struct Word {
	uint32_t value = 0;
	bool     any   = false;

	bool operator==(const Word&) const = default;
};

[[nodiscard]] std::optional<std::vector<Word>> ParseWords(std::string_view text);
// Appends the indices in `memory` where the words begin. A pattern of * alone matches nothing.
void Match(std::span<const uint32_t> memory, std::span<const Word> words, std::vector<size_t>* found);

// Runs a command on a thread of its own when it differs from the last one.
void Run(const std::string& command);

} // namespace Libs::LibKernel::MemorySearch

#endif // EMULATOR_SRC_KERNEL_MEMORYSEARCH_H_
