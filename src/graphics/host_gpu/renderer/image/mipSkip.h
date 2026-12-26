#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_IMAGE_MIPSKIP_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_IMAGE_MIPSKIP_H_

#include <algorithm>
#include <cstdint>
#include <cstdlib>

// KYTY_TEX_MIP_SKIP=0..3 (default 0): large block-compressed textures that the game only samples
// get no memory for this many of their finest levels (Image::HostLevel), whichever level a view
// starts at. Sampling with normalised coordinates picks the same guest level as before, except the
// ones left out; a texel fetch or size query sees the smaller image. The idea and the rules are from
// nativeps5-kyty v1.5.2 (residentTrim.h, KYTY_TEX_MIP_SKIP), which uses 2 for Astro Bot.
namespace Libs::Graphics::MipSkip {

inline constexpr uint32_t kMinExtent  = 1024; // smaller textures stay whole
inline constexpr uint32_t kMinLevels  = 3;    // levels that always remain
inline constexpr uint32_t kMaxSkipped = 3;

// How many levels of a block-compressed texture to leave out for a request of `requested`.
[[nodiscard]] constexpr uint32_t Levels(uint32_t requested, uint32_t width, uint32_t height,
                                        uint32_t levels) noexcept {
	if (levels <= kMinLevels || std::max(width, height) < kMinExtent) {
		return 0;
	}
	auto skip = std::min({requested, kMaxSkipped, levels - kMinLevels});
	// The first level with memory must be whole blocks.
	while (skip > 0 && ((width >> skip) == 0 || (height >> skip) == 0 ||
	                    ((width >> skip) & 3u) != 0 || ((height >> skip) & 3u) != 0)) {
		skip--;
	}
	return skip;
}

// The minimum LOD (U4.8, relative to `base_level`) of a view whose first levels have no memory.
[[nodiscard]] constexpr uint32_t MinLod(uint32_t min_lod, uint32_t base_level,
                                        uint32_t host_level) noexcept {
	const auto lost = host_level > base_level ? (host_level - base_level) << 8u : 0u;
	return min_lod - std::min(min_lod, lost);
}

[[nodiscard]] constexpr uint32_t Parse(const char* text) noexcept {
	return text != nullptr && text[0] >= '0' && text[0] <= '3' && text[1] == '\0'
	           ? static_cast<uint32_t>(text[0] - '0')
	           : 0u;
}

[[nodiscard]] inline uint32_t Requested() {
	static const uint32_t value = Parse(std::getenv("KYTY_TEX_MIP_SKIP"));
	return value;
}

} // namespace Libs::Graphics::MipSkip

#endif
