// Every KYTY_* variable read under src/graphics/shader must be sorted in shaderEnvironment.h: one
// that changes a translation but is not listed would let prepared shaders outlive a changed setting.
// Usage: shader_environment_tests <repository root>
#include "graphics/host_gpu/renderer/pipeline/shaderEnvironment.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <string>

int main(int argc, char** argv) {
	const std::filesystem::path root = argc > 1 ? argv[1] : ".";
	std::set<std::string>       known;
	for (const char* name: Libs::Graphics::TranslationEnvironment) known.insert(name);
	for (const char* name: Libs::Graphics::RunTimeEnvironment) {
		if (!known.insert(name).second) {
			std::fprintf(stderr, "%s is in both lists\n", name);
			return 1;
		}
	}
	const std::regex read(R"re((?:getenv|EnvFlag)\(\s*"(KYTY_[A-Z0-9_]+)")re");
	size_t           found  = 0;
	int              result = 0;
	for (const auto& entry: std::filesystem::recursive_directory_iterator(root / "src/graphics/shader")) {
		if (!entry.is_regular_file()) continue;
		std::ifstream     file(entry.path());
		const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		for (std::sregex_iterator it(text.begin(), text.end(), read), end; it != end; ++it) {
			++found;
			if (!known.contains((*it)[1].str())) {
				std::fprintf(stderr, "%s: %s is not in shaderEnvironment.h\n", entry.path().c_str(),
				             (*it)[1].str().c_str());
				result = 1;
			}
		}
	}
	if (found < 20) {
		std::fprintf(stderr, "found only %zu variables: wrong directory?\n", found);
		return 1;
	}
	if (result == 0) std::printf("ShaderEnvironmentTests: %zu reads, all known\n", found);
	return result;
}
