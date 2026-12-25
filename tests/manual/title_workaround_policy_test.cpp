#include "graphics/host_gpu/renderer/titleWorkaroundPolicy.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

using Libs::Graphics::TitleWorkaroundsWanted;

static void Check(bool ok, const char* what) {
	if (!ok) {
		std::fprintf(stderr, "FAIL: %s\n", what);
		std::exit(1);
	}
}

int main() {
	for (const bool android: {true, false}) {
		Check(TitleWorkaroundsWanted(nullptr, android) == android, "unset follows the platform");
		Check(TitleWorkaroundsWanted("", android) == android, "empty follows the platform");
		Check(!TitleWorkaroundsWanted("0", android), "0 turns it off");
		Check(TitleWorkaroundsWanted("1", android), "1 turns it on");
	}
	// The Astro Bot skip was dead on Android because only one of the two readers knew the default.
	std::ifstream     file("src/graphics/host_gpu/renderer/liveKnobs.cpp");
	const std::string text((std::istreambuf_iterator<char>(file)), {});
	const std::string read = "TitleWorkaroundsWanted(std::getenv(\"KYTY_TITLE_WORKAROUNDS\"))";
	size_t            uses = 0;
	size_t            gets = 0;
	for (size_t at = 0; (at = text.find(read, at)) != std::string::npos; at++) uses++;
	for (size_t at = 0; (at = text.find("getenv(\"KYTY_TITLE_WORKAROUNDS\")", at)) != std::string::npos; at++) gets++;
	Check(uses == 2 && gets == 2, "the gate and the table use the same rule");
	std::puts("title workaround policy: ok");
}
