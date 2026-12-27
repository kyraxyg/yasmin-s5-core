#ifndef EMULATOR_SRC_KERNEL_GAMEFILEEDITS_H_
#define EMULATOR_SRC_KERNEL_GAMEFILEEDITS_H_

#include <filesystem>
#include <string_view>

// Files of the game that it gets with other contents. The game's own folder is never written.
//
// KYTY_SCENE_PARAMS=<Name=Value;...>  Astro Bot: every scene file (*.spx) with these settings (loader/sceneParams.h).
// KYTY_FILE_OVERLAY=<folder>          For tests: a file at the same path below this folder takes the place of the game's.
namespace Libs::LibKernel::FileSystem::GameFileEdits {

// One of the two is set.
[[nodiscard]] bool Active() noexcept;

// `relative` is the path below /app0, `original` the host's file. Empty: use the original. Any thread.
[[nodiscard]] std::filesystem::path Find(std::string_view relative, const std::filesystem::path& original);

} // namespace Libs::LibKernel::FileSystem::GameFileEdits

#endif // EMULATOR_SRC_KERNEL_GAMEFILEEDITS_H_
