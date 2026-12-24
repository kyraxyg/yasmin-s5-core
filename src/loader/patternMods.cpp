#include "loader/patternMods.h"

#include "loader/astroPatches.h"

#include <cstdio>
#include <cstdlib>
#include <nlohmann/json.hpp>
#include <utility>

namespace Loader::GamePatch {

namespace {

using Json = nlohmann::json;

bool Fail(std::string* error, std::string message) {
	*error = std::move(message);
	return false;
}

bool GetString(const Json& object, const char* key, std::string* value) {
	const auto it = object.find(key);
	if (it == object.end() || !it->is_string()) {
		return false;
	}
	*value = it->get<std::string>();
	return true;
}

// "offset" of a pattern entry: a non-negative integer or a string ("0x3", "3").
bool GetMatchOffset(const Json& entry, size_t* offset) {
	const auto it = entry.find("offset");
	if (it == entry.end()) {
		*offset = 0;
		return true;
	}
	if (it->is_number_unsigned()) {
		*offset = it->get<size_t>();
		return true;
	}
	if (it->is_string()) {
		const auto text  = it->get<std::string>();
		char*      end   = nullptr;
		const auto value = std::strtoull(text.c_str(), &end, 0);
		if (!text.empty() && text[0] != '-' && *end == '\0') {
			*offset = static_cast<size_t>(value);
			return true;
		}
	}
	return false;
}

bool ParsePatternEntry(const Json& entry, PatternEntry* parsed, std::string* error) {
	std::string pattern_text;
	std::string patch_text;
	std::string reason = "missing or not a string";
	if (!GetString(entry, "pattern", &pattern_text) ||
	    !PatternScan::ParsePattern(pattern_text, true, &parsed->pattern, &reason)) {
		return Fail(error, "invalid mod pattern: " + reason);
	}
	if (!GetString(entry, "patch", &patch_text) ||
	    !PatternScan::ParsePattern(patch_text, true, &parsed->patch, &reason)) {
		return Fail(error, "invalid mod pattern patch: " + reason);
	}
	if (!GetMatchOffset(entry, &parsed->offset) || parsed->offset > parsed->pattern.Size() ||
	    parsed->patch.Size() > parsed->pattern.Size() - parsed->offset) {
		return Fail(error, "mod pattern patch does not fit inside its pattern");
	}
	std::string occurrences = "unique";
	if (entry.contains("occurrences") && !GetString(entry, "occurrences", &occurrences)) {
		occurrences.clear();
	}
	if (occurrences != "unique" && occurrences != "all") {
		return Fail(error, "mod pattern occurrences must be \"unique\" or \"all\"");
	}
	parsed->all = occurrences == "all";
	return true;
}

// A unique entry needs exactly one match, an "all" entry at least one.
bool FindEntryMatches(const std::vector<PatternScan::Region>& regions, const PatternEntry& entry,
                      std::vector<PatternScan::Match>* matches, size_t* count) {
	if (entry.all) {
		*matches = PatternScan::ScanAll(regions, entry.pattern);
		*count   = matches->size();
		return *count != 0;
	}
	const auto result = PatternScan::Scan(regions, entry.pattern, 2);
	*count            = result.count;
	if (result.count == 1) {
		*matches = {result.first};
	}
	return result.count == 1;
}

const char* const kAstroOtherBuildMods = R"json([
 {
  "name": "Fixed 1080p: dynamic resolution locked to level 0",
  "memory": [
   {
    "pattern": "440373084489730C",
    "patch": "4531F690"
   }
  ]
 },
 {
  "name": "Soft command-buffer assert: continue instead of trapping",
  "memory": [
   {
    "pattern": "554889E5488D3D????????488D0D????????4C8D05????????BE1F000000BA0100000031C0E8????????85C07402CD42488D3D????????31C0E8????????CD4131C05DC3",
    "patch": "????????EB2A????????????????????????????????????????????????????????????????????????????????????????????????????????????????9090????????"
   }
  ]
 },
 {
  "name": "Worker command buffers: 8 MiB table and NULL memcpy guards",
  "memory": [
   {
    "pattern": "0700000007000000040000000400000006000000100020003000400008000000",
    "patch": "08??????08??????08??????08??????08??????????????????????????????"
   },
   {
    "pattern": "4531FFEB0F49C1E4024D29E74983E7FC4D897E18488B73184885F6740E8B53344C89FFC1E202E8????????4C897B18",
    "patch": "EB26",
    "offset": 3
   },
   {
    "pattern": "4531FFEB0F49C1E4024D29E74983E7FC4D897E18488B73288B53444885F6740EC1E2024C89FFE8????????8B534485D2742B488B4308488B4B18488B000FB74014488D148500000000480353104883F820488D448180480F42C24C89384C897B28",
    "patch": "EB58",
    "offset": 3
   },
   {
    "pattern": "4531FFEB134A8D04A5000000004929C74983E7FC4D897E18488B73208B53404885F6740EC1E2044C89FFE8????????8B534085D27432488B4308488B4B18488B000FB74010488D148500000000480353104883F820488D448180480F42C24C8938C74340200000004C897B20",
    "patch": "EB63",
    "offset": 3
   }
  ]
 },
 {
  "name": "Havok contact resolution NULL guard (code caves)",
  "memory": [
   {
    "builtin": "astro_havok_contact_guard"
   }
  ]
 },
 {
  "name": "Output resolution 3840x2160 -> 1920x1080 (default output size constants)",
  "memory": [
   {
    "pattern": "48B8000F000070080000BF50000000",
    "patch": "48B88007000038040000"
   },
   {
    "pattern": "48B8000F000070080000C605",
    "patch": "48B88007000038040000"
   },
   {
    "pattern": "48B8000F000070080000C5F81185D0",
    "patch": "48B88007000038040000"
   }
  ]
 },
 {
  "name": "Post-processing target 2432x1368 -> 1920x1080 (size selections)",
  "memory": [
   {
    "pattern": "bb80090000b9700800",
    "patch": "bb80070000"
   },
   {
    "pattern": "41bc5805000080b85001",
    "patch": "41bc38040000"
   },
   {
    "pattern": "ba80090000be700800",
    "patch": "ba80070000"
   },
   {
    "pattern": "bf580500004c8db330",
    "patch": "bf38040000"
   }
  ]
 }
])json";

} // namespace

bool IsPatternMod(const Json& mod) {
	const auto memory = mod.is_object() ? mod.find("memory") : mod.end();
	if (!mod.is_object() || memory == mod.end() || !memory->is_array()) {
		return false;
	}
	for (const auto& entry: *memory) {
		if (entry.is_object() && (entry.contains("pattern") || entry.contains("builtin"))) {
			return true;
		}
	}
	return false;
}

bool ParsePatternMod(const Json& mod, PatternMod* parsed, std::string* error) {
	if (!IsPatternMod(mod) || !GetString(mod, "name", &parsed->name)) {
		return Fail(error, "pattern mod without a name or memory entries");
	}
	for (const auto& entry: mod["memory"]) {
		std::string builtin;
		if (entry.is_object() && entry.contains("pattern")) {
			PatternEntry pattern;
			if (!ParsePatternEntry(entry, &pattern, error)) {
				return false;
			}
			parsed->entries.push_back(std::move(pattern));
		} else if (entry.is_object() && GetString(entry, "builtin", &builtin)) {
			parsed->builtins.push_back(std::move(builtin));
		} else {
			return Fail(error, "a pattern mod cannot also hold fixed offsets");
		}
	}
	return true;
}

bool ApplyPatternMod(const PatternMod& mod, const std::vector<PatternScan::Region>& regions,
                     const PatternHost& host, std::set<std::string>* applied_builtins) {
	std::vector<std::vector<PatternScan::Match>> found(mod.entries.size());
	for (size_t index = 0; index < mod.entries.size(); index++) {
		size_t count = 0;
		if (!FindEntryMatches(regions, mod.entries[index], &found[index], &count)) {
			host.log("Game patch \"" + mod.name + "\": skipped, entry " + std::to_string(index + 1) +
			         " matched " + std::to_string(count) + " times (need " +
			         (mod.entries[index].all ? "at least" : "exactly") + " 1); this game build differs");
			return false;
		}
	}
	size_t written = 0;
	for (size_t index = 0; index < mod.entries.size(); index++) {
		const auto& entry = mod.entries[index];
		for (const auto& match: found[index]) {
			const auto& region = regions[match.region];
			const auto  offset = match.offset + entry.offset;
			PatternScan::WritePatch(region.data + offset, entry.patch);
			host.flush(region.va + offset, entry.patch.Size());
			written++;
		}
	}
	bool all_builtins = true;
	for (const auto& name: mod.builtins) {
		if (applied_builtins->count(name) != 0) {
			continue;
		}
		const auto result = AstroPatches::ApplyBuiltin(name, regions);
		host.log("Game patch " + name + ": " + result.message);
		if (!result.applied) {
			all_builtins = false;
			continue;
		}
		applied_builtins->insert(name);
		for (const auto& range: result.written) {
			host.flush(range.va, range.size);
		}
	}
	if (all_builtins) {
		host.log("Successfully applied patch: " + mod.name + " (" + std::to_string(written) +
		         " pattern sites)");
	}
	return all_builtins;
}

std::vector<PatternMod> AstroOtherBuildMods() {
	std::vector<PatternMod> mods;
	const auto              root = Json::parse(kAstroOtherBuildMods);
	for (const auto& entry: root) {
		PatternMod  mod;
		std::string error;
		if (ParsePatternMod(entry, &mod, &error)) {
			mods.push_back(std::move(mod));
		}
	}
	return mods;
}

} // namespace Loader::GamePatch
