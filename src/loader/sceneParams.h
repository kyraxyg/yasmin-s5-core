#ifndef EMULATOR_SRC_LOADER_SCENEPARAMS_H_
#define EMULATOR_SRC_LOADER_SCENEPARAMS_H_

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Astro Bot reads the render settings of a scene from a small XML file (data/prein/spx/<scene>.spx): how far
// models keep their detail, how many shadow maps the sun has, which screen effects run. A setting is
// named by the elements on the way to it, joined with '_': Pipeline_Ssao_Enable is
// <SceneParameter><Pipeline><Ssao><Enable>. A file holds only what differs from the engine's defaults.
namespace Loader::SceneParams {

struct Setting {
	std::string name;
	std::string value;
	bool        limit = false; // only where the file has a larger number

	bool operator==(const Setting&) const = default;
};

// "Lod_Distance0=5;DirShadowFar<=30" (<=: a limit, see Setting). Entries without a plain name or value are left out.
[[nodiscard]] std::vector<Setting> Parse(std::string_view text);

// The file with these settings: values that are there are replaced, missing ones are added.
// Nothing when the text is not such a file or a name stands for a group of settings.
[[nodiscard]] std::optional<std::string> Apply(std::string_view xml, std::span<const Setting> settings);

// The value of a setting, when the file has it.
[[nodiscard]] std::optional<std::string> Find(std::string_view xml, std::string_view name);

} // namespace Loader::SceneParams

#endif // EMULATOR_SRC_LOADER_SCENEPARAMS_H_
