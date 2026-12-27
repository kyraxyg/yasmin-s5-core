#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_TEMPORALUPSCALEPOLICY_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_TEMPORALUPSCALEPOLICY_H_

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <span>

// Rules of the in-game temporal upscaler (temporalUpscaler.h). Pure, so tests cover them.
//
// Astro Bot (PPSA21567) renders its levels at 1920x1080 and upscales them itself with a temporal
// pixel shader to 2432x1368 (menus and space: 3840x2160 to 3840x2160), then composites that image
// with the HUD into the 3840x2160 output. Known from the guest shader and a device capture:
//   images   0: motion (previous-to-current UV displacement in xy), 1: colour, 2: last output
//   targets  0: frame, 1: the same pixels again, the history of the next frame
//   buffer   see Constants
namespace Libs::Graphics::TemporalUpscale {

inline constexpr uint64_t UpscaleShader   = 0x7c3fa205e05c586cull;
inline constexpr uint64_t CompositeShader = 0xa0a705033ca1a7b8ull;
inline constexpr size_t   ConstantDwords  = 14;

struct Vec2 {
	float x = 0.0f;
	float y = 0.0f;
	bool  operator==(const Vec2&) const = default;
};

struct Size {
	uint32_t width  = 0;
	uint32_t height = 0;
	bool     operator==(const Size&) const = default;
};

struct Constants {
	Vec2 jitter;          // +0x00: the shader samples the input at uv + jitter
	Vec2 previous;        // +0x08: history uv = uv + jitter - motion - previous
	Size output;          // +0x10
	bool restart = false; // +0x28 == 1: copy the input, ignore the history
	bool motion  = false; // +0x34 != 0: read the motion image
};

[[nodiscard]] inline Constants Decode(std::span<const uint32_t, ConstantDwords> words) {
	const auto value = [&](size_t offset) { return std::bit_cast<float>(words[offset / 4]); };
	return {.jitter   = {value(0x00), value(0x04)},
	        .previous = {value(0x08), value(0x0c)},
	        .output   = {words[0x10 / 4], words[0x14 / 4]},
	        .restart  = words[0x28 / 4] == 1,
	        .motion   = words[0x34 / 4] != 0};
}

// Whether the constants are what the shader was seen to use; otherwise the guest's draw runs.
[[nodiscard]] inline bool Plausible(const Constants& c, Size target) {
	const auto small = [](float v) { return std::isfinite(v) && std::fabs(v) < 0.05f; };
	return c.output == target && small(c.jitter.x) && small(c.jitter.y) && small(c.previous.x) &&
	       small(c.previous.y);
}

// The guest's own jitter spans one guest pixel, a third of an input pixel at 1/3 scale. The
// upscaler needs a whole input pixel, so scene viewports move by this Halton(2, 3) sequence too.
inline constexpr uint32_t JitterPhases = 32;
[[nodiscard]] constexpr float Halton(uint32_t index, uint32_t base) {
	float fraction = 1.0f;
	float result   = 0.0f;
	while (index > 0) {
		fraction /= static_cast<float>(base);
		result += fraction * static_cast<float>(index % base);
		index /= base;
	}
	return result;
}
[[nodiscard]] constexpr Vec2 Jitter(uint64_t frame) { // input pixels, within +-0.5
	const auto index = static_cast<uint32_t>(frame % JitterPhases) + 1;
	return {Halton(index, 2) - 0.5f, Halton(index, 3) - 0.5f};
}

// Draws of the scene: with a depth buffer, at the size of the scene or half of it (particles).
// Three plain vertices are a fullscreen pass, whose interpolated coordinates must stay.
[[nodiscard]] constexpr bool MovesWithJitter(bool has_depth, bool indexed, uint32_t vertices,
                                             Size pass, Size scene) {
	return has_depth && (indexed || vertices != 3) && scene.width != 0 &&
	       (pass == scene || pass == Size {scene.width / 2, scene.height / 2});
}

// The guest picks the size of the scene from its frame time: 3840x2160, 3328x1872, 2432x1368 or
// 1920x1080, with an output of 3840x2160 or 2432x1368. So 2432x1368 may be the scene, which
// --render-scale must shrink, or the output of a smaller scene. Only that output keeps its guest
// size, or the upscaler would have nothing to write into. Empty: every image is scaled.
[[nodiscard]] constexpr Size HeldSize(Size scene, Size output) {
	return scene.width != 0 && scene.width < output.width && output.width < 3840 ? output : Size {};
}
// Scale of the 3840x2160 output the composite draws: 1080p when it shows an image held at guest
// size, else the render scale (menus; the presentation upscales those).
[[nodiscard]] constexpr float CompositeScale(float render_scale, bool shows_held) {
	return shows_held ? std::max(render_scale, 0.5f) : render_scale;
}

// Input sizes FSR 4 has a model for at its 1920x1080 output: 2x and 3x.
[[nodiscard]] constexpr bool Fsr4Input(Size input) {
	return input == Size {960, 540} || input == Size {640, 360};
}

enum Flags : uint32_t { HasMotion = 1u, HasDepth = 2u, DepthReversed = 4u };

struct Push { // sgsr2_yasmin.frag
	Vec2     render_size;
	Vec2     output_size;
	Vec2     jitter;
	Vec2     motion_bias;
	Vec2     scale_ratio;
	float    fov          = 0.5f; // tan(horizontal fov / 2); a typical value, the guest's is unknown
	float    min_lerp     = 0.3f;
	float    reset        = 0.0f;
	uint32_t flags        = 0;
};
static_assert(sizeof(Push) == 56);

// `render` and `output` are host sizes, `moved` the viewport jitter of the frame in host pixels.
[[nodiscard]] inline Push MakePush(const Constants& c, Size render, Size output, Vec2 moved,
                                   bool has_depth, bool reversed, bool reset) {
	const Vec2  r {static_cast<float>(render.width), static_cast<float>(render.height)};
	const Vec2  o {static_cast<float>(output.width), static_cast<float>(output.height)};
	const float area = (o.x * o.y) / (r.x * r.y);
	return {.render_size = r,
	        .output_size = o,
	        .jitter      = {c.jitter.x * r.x + moved.x, c.jitter.y * r.y + moved.y},
	        .motion_bias = {c.previous.x - c.jitter.x, c.previous.y - c.jitter.y},
	        .scale_ratio = {o.x / r.x, std::min(20.0f, area * area * area)},
	        .reset       = reset || c.restart ? 1.0f : 0.0f,
	        .flags       = (c.motion ? HasMotion : 0u) | (has_depth ? HasDepth : 0u) |
	                 (has_depth && reversed ? DepthReversed : 0u)};
}

} // namespace Libs::Graphics::TemporalUpscale

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_TEMPORALUPSCALEPOLICY_H_
