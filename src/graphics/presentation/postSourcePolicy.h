#pragma once

// Include the Vulkan headers first.

namespace Libs::Graphics {

/// Frames the image quality passes can take: SDR, blitted into their 8-bit input. Astro Bot flips
/// A2R10G10B10; while only the 8-bit formats were listed, FSR 1, GSR and sharpening were skipped.
[[nodiscard]] constexpr bool IsPostProcessSource(VkFormat format) noexcept {
	switch (format) {
		case VK_FORMAT_R8G8B8A8_UNORM:
		case VK_FORMAT_B8G8R8A8_UNORM:
		case VK_FORMAT_R8G8B8A8_SRGB:
		case VK_FORMAT_B8G8R8A8_SRGB:
		case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
		case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return true;
		default: return false;
	}
}

} // namespace Libs::Graphics
