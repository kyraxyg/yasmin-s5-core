#ifndef KYTY_LOADER_PATTERN_MODS_H_
#define KYTY_LOADER_PATTERN_MODS_H_

// Build-independent entries of a --game-patch mods JSON, next to the fixed-offset GoldHEN ones:
//  - {"pattern": "<hex, ?? = any byte>", "patch": "<hex, ?? = keep>", "offset": <bytes into the
//    match, default 0>, "occurrences": "unique" (default) | "all"}: found by the game's own bytes;
//  - {"builtin": "astro_cloth_clamp" | "astro_havok_contact_guard"}: code-cave patches in C++
//    (astroPatches.h).
// A mod holds either kind of entry, never fixed offsets as well. Its patterns apply together or not
// at all: a build whose bytes differ keeps running unpatched, with a log line that says so.
// The format and matcher are tarek369's (KytyPS5-Android, GPL-2.0), the Astro Bot patches come from
// AstroHybrid (github.com/imnotsharingmyname/pcportastrobot).
// No emulator dependencies: tests/GamePatchTests.cpp runs this on synthetic images.

#include "loader/patternScan.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <nlohmann/json_fwd.hpp>
#include <set>
#include <string>
#include <vector>

namespace Loader::GamePatch {

struct PatternEntry {
	PatternScan::Pattern pattern;
	PatternScan::Pattern patch;
	size_t               offset = 0;
	bool                 all    = false;
};

struct PatternMod {
	std::string               name;
	std::vector<PatternEntry> entries;
	std::vector<std::string>  builtins;
};

struct PatternHost {
	std::function<void(uint64_t va, size_t size)> flush; // module-relative range just written
	std::function<void(const std::string&)>       log;
};

// True when any memory entry of [mod] is a pattern or builtin one.
bool IsPatternMod(const nlohmann::json& mod);
bool ParsePatternMod(const nlohmann::json& mod, PatternMod* parsed, std::string* error);

// Applies [mod] to the module image; false (with a log line) when this build does not match.
// [applied_builtins] keeps a builtin that two mods name from being applied twice.
bool ApplyPatternMod(const PatternMod& mod, const std::vector<PatternScan::Region>& regions,
                     const PatternHost& host, std::set<std::string>* applied_builtins);

// Astro Bot runs with a fixed-offset resolution patch that only fits version 01.007.000. What other
// versions get in its place: 1080p rendering, output and post-processing, and the crash guards.
std::vector<PatternMod> AstroOtherBuildMods();

} // namespace Loader::GamePatch

#endif // KYTY_LOADER_PATTERN_MODS_H_
