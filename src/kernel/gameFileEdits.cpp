#include "kernel/gameFileEdits.h"

#include "common/file.h"
#include "common/logging/log.h"
#include "common/stringUtils.h"
#include "loader/sceneParams.h"

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace Libs::LibKernel::FileSystem::GameFileEdits {

namespace {

// Below the working directory, which is the app's private folder on Android.
constexpr const char* kFolder = "_GameEdits";

std::string Lower(std::string_view text) {
	std::string lower(text);
	std::ranges::transform(lower, lower.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
	return lower;
}

struct Edits {
	std::vector<Loader::SceneParams::Setting>              scene;
	std::unordered_map<std::string, std::filesystem::path> overlay; // by lower-case path below /app0

	std::mutex                                             mutex;
	std::unordered_map<std::string, std::filesystem::path> scenes; // written ones; empty: use the original

	Edits() {
		if (const char* text = std::getenv("KYTY_SCENE_PARAMS"); text != nullptr) {
			scene = Loader::SceneParams::Parse(text);
			for (const auto& setting: scene) {
				Log::PrintfAlways("[scene-params] %s = %s\n", setting.name.c_str(), setting.value.c_str());
			}
		}
		if (const char* folder = std::getenv("KYTY_FILE_OVERLAY"); folder != nullptr && *folder != '\0') {
			const std::filesystem::path root = Common::PathFromUtf8(folder);
			std::error_code             error;
			for (std::filesystem::recursive_directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
				if (!it->is_regular_file(error)) continue;
				const auto name = Lower(Common::PathToGenericString(it->path().lexically_relative(root)));
				overlay.emplace(name, it->path());
				Log::PrintfAlways("[file-overlay] %s\n", name.c_str());
			}
			if (overlay.empty()) Log::PrintfAlways("[file-overlay] nothing in %s (%s)\n", folder, error.message().c_str());
		}
	}
};

Edits& Get() {
	static Edits edits;
	return edits;
}

std::filesystem::path WriteScene(const std::string& name, const std::filesystem::path& original,
                                 const std::vector<Loader::SceneParams::Setting>& settings) {
	Common::File file;
	if (!file.Open(original, Common::File::Mode::Read)) return {}; // the game gets the same error
	const auto bytes = file.ReadWholeBuffer();
	file.Close();
	const auto text = Loader::SceneParams::Apply({reinterpret_cast<const char*>(bytes.data()), bytes.size()}, settings);
	if (!text) {
		Log::PrintfAlways("[scene-params] %s: not a scene file, left as it is\n", name.c_str());
		return {};
	}
	const auto path = std::filesystem::absolute(std::filesystem::path(kFolder) / Common::PathFromUtf8(name));
	auto       part = path;
	part += ".part";
	Common::File::CreateDirectories(path.parent_path());
	uint32_t written = 0;
	if (!file.Create(part)) return {};
	file.Write(text->data(), static_cast<uint32_t>(text->size()), &written);
	file.Close();
	if (written != text->size() || !Common::File::RenameFile(part, path)) {
		Log::PrintfAlways("[scene-params] %s: cannot be written\n", name.c_str());
		return {};
	}
	Log::PrintfAlways("[scene-params] %s: %zu settings\n", name.c_str(), settings.size());
	return path;
}

} // namespace

bool Active() noexcept {
	static const bool active = std::getenv("KYTY_SCENE_PARAMS") != nullptr || std::getenv("KYTY_FILE_OVERLAY") != nullptr;
	return active;
}

std::filesystem::path Find(std::string_view relative, const std::filesystem::path& original) {
	if (!Active()) return {};
	auto&      edits = Get();
	const auto name  = Lower(relative);
	if (const auto found = edits.overlay.find(name); found != edits.overlay.end()) return found->second;
	if (edits.scene.empty() || !name.ends_with(".spx")) return {};
	const std::lock_guard lock(edits.mutex);
	const auto            found = edits.scenes.find(name);
	if (found != edits.scenes.end()) return found->second;
	if (!Common::File::IsFileExisting(original)) return {};
	return edits.scenes.emplace(name, WriteScene(name, original, edits.scene)).first->second;
}

} // namespace Libs::LibKernel::FileSystem::GameFileEdits
