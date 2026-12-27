#include "kernel/memorySearch.h"

#include "common/logging/log.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

#if defined(__linux__)
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>
#endif

namespace Libs::LibKernel::MemorySearch {

namespace {

std::string_view NextToken(std::string_view* text) {
	const auto from = std::min(text->find_first_not_of(' '), text->size());
	const auto to   = std::min(text->find(' ', from), text->size());
	const auto token = text->substr(from, to - from);
	text->remove_prefix(to);
	return token;
}

template <class T>
std::optional<T> Number(std::string_view text, int base) {
	T          value {};
	const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, base);
	if (text.empty() || error != std::errc() || end != text.data() + text.size()) return std::nullopt;
	return value;
}

// Reads without a fault: false when a page is not mapped or not readable.
bool Peek([[maybe_unused]] uint64_t address, [[maybe_unused]] std::span<uint32_t> out) {
#if defined(__linux__)
	const iovec local {out.data(), out.size_bytes()};
	const iovec remote {reinterpret_cast<void*>(address), out.size_bytes()};
	return ::syscall(SYS_process_vm_readv, ::getpid(), &local, 1, &remote, 1, 0) == static_cast<long>(out.size_bytes());
#else
	return false;
#endif
}

struct Range {
	uint64_t begin = 0, end = 0;
};

// The game's address space is the low part; the host's libraries and heap lie above.
constexpr uint64_t kGuestEnd = uint64_t {1} << 39u;

std::vector<Range> ReadableRanges() {
	std::vector<Range> ranges;
	if (auto* maps = std::fopen("/proc/self/maps", "r"); maps != nullptr) {
		char line[512];
		while (std::fgets(line, sizeof(line), maps) != nullptr) {
			uint64_t begin = 0, end = 0;
			char     mode[5] = {};
			if (std::sscanf(line, "%" SCNx64 "-%" SCNx64 " %4s", &begin, &end, mode) == 3 && mode[0] == 'r' &&
			    begin >= 0x10000u && end <= kGuestEnd) {
				ranges.push_back({begin, end});
			}
		}
		std::fclose(maps);
	}
	return ranges;
}

std::mutex            g_mutex; // one command at a time
std::vector<uint64_t> g_places;
constexpr size_t      kMostPlaces = 1u << 20u;
constexpr size_t      kMostLines  = 48;

void Show(uint64_t address, size_t count) {
	std::vector<uint32_t> words(count);
	if (!Peek(address, words)) {
		Log::PrintfAlways("[mem] %" PRIx64 ": not readable\n", address);
		return;
	}
	for (size_t i = 0; i < count; i += 8) {
		std::string line;
		for (size_t j = i; j < std::min(count, i + 8); j++) {
			char text[48];
			std::snprintf(text, sizeof(text), " %08x(%.5g)", words[j], static_cast<double>(std::bit_cast<float>(words[j])));
			line += text;
		}
		Log::PrintfAlways("[mem] %" PRIx64 ":%s\n", address + i * 4u, line.c_str());
	}
}

void Report(const char* what) {
	Log::PrintfAlways("[mem] %s: %zu places\n", what, g_places.size());
	for (size_t i = 0; i < std::min(g_places.size(), kMostLines); i++) Show(g_places[i] - (g_places[i] >= 16u ? 16u : 0u), 16);
}

void FindAll(std::span<const Word> words) {
	constexpr size_t      kChunk = 1u << 20u; // words
	std::vector<uint32_t> memory(kChunk + words.size());
	std::vector<size_t>   found;
	uint64_t              bytes = 0;
	g_places.clear();
	for (const auto& range: ReadableRanges()) {
		for (uint64_t at = range.begin; at < range.end && g_places.size() < kMostPlaces; at += kChunk * 4u) {
			const auto size = std::min<uint64_t>(memory.size(), (range.end - at) / 4u);
			const auto part = std::span {memory}.first(size);
			if (size < words.size() || !Peek(at, part)) continue;
			bytes += std::min<uint64_t>(size, kChunk) * 4u;
			found.clear();
			Match(part, words, &found);
			for (const auto index: found) {
				if (index < kChunk) g_places.push_back(at + index * 4u);
			}
		}
	}
	Log::PrintfAlways("[mem] searched %" PRIu64 " MiB\n", bytes >> 20u);
}

void Execute(const std::string& command) {
	const std::lock_guard lock(g_mutex);
	std::string_view      text = command;
	const auto            verb = NextToken(&text);
	if (verb == "find" || verb == "next") {
		const auto words = ParseWords(text);
		if (words && !words->empty() && verb == "find") {
			FindAll(*words);
			return Report("find");
		}
		if (words && !words->empty()) {
			std::vector<uint32_t> now(words->size());
			std::erase_if(g_places, [&](uint64_t place) {
				std::vector<size_t> found;
				if (Peek(place, now)) Match(now, *words, &found);
				return found.empty();
			});
			return Report("next");
		}
	} else if (verb == "show" || verb == "set") {
		const auto address = Number<uint64_t>(NextToken(&text), 16);
		if (address && *address % 4u == 0 && verb == "show") {
			const auto count = Number<uint32_t>(NextToken(&text), 10);
			return Show(*address, std::clamp(count.value_or(64), 1u, 4096u));
		}
		const auto words = ParseWords(text);
		if (address && *address % 4u == 0 && *address < kGuestEnd && words && !words->empty()) {
			std::vector<uint32_t> before(words->size());
			if (Peek(*address, before)) {
				Show(*address, before.size());
				for (size_t i = 0; i < words->size(); i++) {
					if (!(*words)[i].any) reinterpret_cast<volatile uint32_t*>(*address)[i] = (*words)[i].value;
				}
			}
			return Show(*address, before.size());
		}
	}
	Log::PrintfAlways("[mem] not understood: %s\n", command.c_str());
}

} // namespace

std::optional<std::vector<Word>> ParseWords(std::string_view text) {
	std::vector<Word> words;
	for (auto token = NextToken(&text); !token.empty(); token = NextToken(&text)) {
		const auto rest = token.substr(1);
		if (token == "*") {
			words.push_back({.any = true});
		} else if (token[0] == 'f') {
			const std::string number(rest);
			char*             end   = nullptr;
			const float       value = std::strtof(number.c_str(), &end);
			if (number.empty() || *end != '\0') return std::nullopt;
			words.push_back({.value = std::bit_cast<uint32_t>(value)});
		} else if (const auto integer = token[0] == 'i' ? Number<int32_t>(rest, 10) : std::nullopt; integer) {
			words.push_back({.value = static_cast<uint32_t>(*integer)});
		} else if (const auto hex = token[0] == 'x' ? Number<uint32_t>(rest, 16) : std::nullopt; hex) {
			words.push_back({.value = *hex});
		} else {
			return std::nullopt;
		}
	}
	return words;
}

void Match(std::span<const uint32_t> memory, std::span<const Word> words, std::vector<size_t>* found) {
	const auto first = static_cast<size_t>(std::ranges::find(words, false, &Word::any) - words.begin());
	if (first == words.size() || memory.size() < words.size()) return;
	const auto last = memory.size() - words.size();
	const auto key  = words[first].value;
	for (size_t at = 0; at <= last; at++) {
		if (memory[at + first] != key) continue;
		bool same = true;
		for (size_t i = first + 1u; same && i < words.size(); i++) same = words[i].any || memory[at + i] == words[i].value;
		if (same) found->push_back(at);
	}
}

void Run(const std::string& command) {
	static std::mutex  mutex;
	static std::string last;
	const std::lock_guard lock(mutex);
	if (command == last) return;
	last = command;
	if (!command.empty()) std::thread(Execute, command).detach();
}

} // namespace Libs::LibKernel::MemorySearch
