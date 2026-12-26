#ifndef EMULATOR_SRC_COMMON_MEMORYBREAKDOWN_H_
#define EMULATOR_SRC_COMMON_MEMORYBREAKDOWN_H_

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <istream>
#include <map>
#include <string>
#include <utility>
#include <vector>

// Which parts of the process hold its memory, from the text of /proc/self/smaps: what a report
// needs to tell a growing heap from guest memory or driver memory.
namespace Common::MemoryBreakdown {

struct Group {
	uint64_t kib      = 0; // resident and swapped
	uint64_t mappings = 0;
};

struct Totals {
	std::map<std::string, Group> groups;
	uint64_t                     mappings = 0;
};

// The name of a mapping, short enough to add up: one entry for all files of a kind.
inline std::string GroupName(const std::string& name) {
	if (name.empty()) {
		return "anon";
	}
	for (const char* known: {"KytyDirectMemory", "kgsl", "dmabuf", "scudo", "jemalloc", "stack", "dalvik"}) {
		if (name.find(known) != std::string::npos) {
			return known;
		}
	}
	if (name[0] == '[') {
		return name;
	}
	return name[0] == '/' ? "files" : name;
}

inline Totals Read(std::istream& smaps) {
	Totals      totals;
	Group*      group = nullptr;
	std::string line;
	while (std::getline(smaps, line)) {
		unsigned long long start = 0, end = 0, value = 0;
		int                name = 0;
		if (std::sscanf(line.c_str(), "%llx-%llx %*s %*s %*s %*s %n", &start, &end, &name) == 2 && name > 0) {
			group = &totals.groups[GroupName(line.substr(std::min(static_cast<size_t>(name), line.size())))];
			group->mappings++;
			totals.mappings++;
		} else if (group != nullptr && (std::sscanf(line.c_str(), "Rss: %llu kB", &value) == 1 ||
		                                std::sscanf(line.c_str(), "Swap: %llu kB", &value) == 1)) {
			group->kib += value;
		}
	}
	return totals;
}

// "mappings=N | name=MiB/mappings ...", the largest groups first.
inline std::string Format(const Totals& totals, size_t most = 12) {
	std::vector<std::pair<std::string, Group>> sorted(totals.groups.begin(), totals.groups.end());
	std::stable_sort(sorted.begin(), sorted.end(),
	                 [](const auto& a, const auto& b) { return a.second.kib > b.second.kib; });
	auto text = "mappings=" + std::to_string(totals.mappings) + " |";
	for (size_t i = 0; i < std::min(most, sorted.size()); i++) {
		text += " " + sorted[i].first + "=" + std::to_string(sorted[i].second.kib / 1024) + "MiB/" +
		        std::to_string(sorted[i].second.mappings);
	}
	return text;
}

} // namespace Common::MemoryBreakdown

#endif
