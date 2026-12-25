// The values of vulkan_core.h; the fast test job has no Vulkan headers.
enum VkFormat {
	VK_FORMAT_UNDEFINED                = 0,
	VK_FORMAT_R8G8B8A8_UNORM           = 37,
	VK_FORMAT_R8G8B8A8_SRGB            = 43,
	VK_FORMAT_B8G8R8A8_UNORM           = 44,
	VK_FORMAT_B8G8R8A8_SRGB            = 50,
	VK_FORMAT_A2R10G10B10_UNORM_PACK32 = 58,
	VK_FORMAT_A2B10G10R10_UNORM_PACK32 = 64,
	VK_FORMAT_R16G16B16A16_SFLOAT      = 97,
};
#include "graphics/presentation/postSourcePolicy.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

using Libs::Graphics::IsPostProcessSource;
static_assert(IsPostProcessSource(VK_FORMAT_A2R10G10B10_UNORM_PACK32), "Astro Bot's frames are upscaled");
static_assert(IsPostProcessSource(VK_FORMAT_A2B10G10R10_UNORM_PACK32));
static_assert(IsPostProcessSource(VK_FORMAT_R8G8B8A8_UNORM) && IsPostProcessSource(VK_FORMAT_B8G8R8A8_UNORM));
static_assert(!IsPostProcessSource(VK_FORMAT_R16G16B16A16_SFLOAT) && !IsPostProcessSource(VK_FORMAT_UNDEFINED));

int main() {
	std::ifstream     file("src/graphics/presentation/window/swapchain.cpp");
	const std::string text((std::istreambuf_iterator<char>(file)), {});
	const auto        gate = text.find("PostFor(const Frame* frame)");
	if (gate == std::string::npos || text.find("IsPostProcessSource(", gate) > gate + 700) {
		std::fputs("FAIL: the presenter does not use the policy\n", stderr);
		return 1;
	}
	std::puts("post source policy: ok");
}
