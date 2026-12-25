#pragma once

#include <cstdint>
#include <span>

namespace Libs::Graphics {
struct PreparedBindings;
struct RenderColorInfo;
struct RenderDepthInfo;
} // namespace Libs::Graphics

// KYTY_UPSCALE_PROBE=1 (diagnostics, opt-in): records what a temporal upscaler (GSR 2, FSR) needs
// from a game into _upscale_probe.txt. In eight short shots it lists every compute pass and every
// distinct draw with its images, render targets and constants, then the guest code of the shaders.
// That shows where colour, depth, motion vectors and camera jitter are. Also asks the Hexagon NPU
// driver what this app may use. Nothing is changed in the rendering.
namespace Libs::Graphics::UpscaleProbe {

[[nodiscard]] bool Enabled();

void OnFlip();
void RememberCode(uint64_t hash, std::span<const uint32_t> code);
void OnDispatch(const PreparedBindings& bindings, uint32_t x, uint32_t y, uint32_t z);
void OnDraw(std::span<PreparedBindings* const> stages, std::span<const RenderColorInfo> colors,
            const RenderDepthInfo& depth, uint32_t vertices);

} // namespace Libs::Graphics::UpscaleProbe
