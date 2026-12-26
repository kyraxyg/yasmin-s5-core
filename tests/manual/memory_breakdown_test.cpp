#include "common/memoryBreakdown.h"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>

static void Check(bool ok, const char* what) {
	if (!ok) {
		std::cerr << "FAILED: " << what << '\n';
		std::exit(1);
	}
}

int main() {
	using namespace Common::MemoryBreakdown;
	std::istringstream text("7000000000-7000100000 rw-p 00000000 00:00 0                  [anon:scudo:primary]\n"
	                        "Size:               1024 kB\nRss:                 512 kB\nPss: 512 kB\nSwap:               1536 kB\nSwapPss: 1536 kB\n"
	                        "7000200000-7000300000 rw-p 00000000 00:00 0 \nRss:                1024 kB\nSwap: 0 kB\n"
	                        "7000400000-7000500000 rw-s 00000000 00:01 77    /memfd:KytyDirectMemory (deleted)\nRss: 4096 kB\n"
	                        "7000600000-7000700000 rw-s 00004000 00:01 77    /memfd:KytyDirectMemory (deleted)\nRss: 4096 kB\n"
	                        "7000800000-7000900000 r-xp 00000000 fe:00 12    /system/lib64/libc.so\nRss: 100 kB\n");
	const auto totals = Read(text);
	Check(totals.mappings == 5, "mappings");
	Check(totals.groups.at("scudo").kib == 2048, "resident and swapped, without the Pss lines");
	Check(totals.groups.at("anon").kib == 1024, "a mapping without a name");
	Check(totals.groups.at("KytyDirectMemory").kib == 8192 && totals.groups.at("KytyDirectMemory").mappings == 2,
	      "the views of one file");
	Check(totals.groups.at("files").kib == 100, "other files");
	Check(Format(totals, 2) == "mappings=5 | KytyDirectMemory=8MiB/2 scudo=2MiB/1", "format");
	std::ifstream self("/proc/self/smaps");
	Check(!self || Read(self).mappings > 5, "the real file");
	std::cout << "memory breakdown: ok\n";
}
