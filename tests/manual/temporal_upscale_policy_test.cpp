// g++ -std=c++20 -Wall -Wextra -Werror -Isrc tests/manual/temporal_upscale_policy_test.cpp
#include "graphics/host_gpu/renderer/temporalUpscalePolicy.h"

#include <cstdio>
#include <cstdlib>
#include <set>
#include <utility>

using namespace Libs::Graphics::TemporalUpscale;

#define CHECK(x)                                                                                   \
	do {                                                                                           \
		if (!(x)) {                                                                                \
			std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                           \
			std::exit(1);                                                                          \
		}                                                                                          \
	} while (false)

static bool Near(float a, float b) { return std::fabs(a - b) < 1.0e-5f; }

int main() {
	std::array<uint32_t, ConstantDwords> words {};
	words[0]  = std::bit_cast<uint32_t>(0.0002f);
	words[1]  = std::bit_cast<uint32_t>(-0.0001f);
	words[2]  = std::bit_cast<uint32_t>(0.0003f);
	words[4]  = 2432;
	words[5]  = 1368;
	words[13] = 1;
	auto c    = Decode(words);
	CHECK(c.output == (Size {2432, 1368}) && c.motion && !c.restart);
	CHECK(Plausible(c, {2432, 1368}) && !Plausible(c, {3840, 2160}));
	words[10] = 1;
	CHECK(Decode(words).restart);
	words[0] = 0x7fc00000u;
	CHECK(!Plausible(Decode(words), {2432, 1368}));

	// Displacement of the guest shader: motion + previous - jitter.
	const auto push = MakePush(c, {640, 360}, {2432, 1368}, {0.25f, -0.5f}, true, true, false);
	CHECK(Near(push.motion_bias.x, 0.0001f) && Near(push.motion_bias.y, 0.0001f));
	CHECK(Near(push.jitter.x, 0.0002f * 640 + 0.25f) && Near(push.jitter.y, -0.0001f * 360 - 0.5f));
	CHECK(Near(push.scale_ratio.x, 3.8f) && push.scale_ratio.y == 20.0f && push.reset == 0.0f);
	CHECK(push.flags == (HasMotion | HasDepth | DepthReversed));
	CHECK(MakePush(c, {640, 360}, {640, 360}, {}, false, true, true).flags == HasMotion);
	CHECK(MakePush(c, {640, 360}, {640, 360}, {}, false, true, true).reset == 1.0f);

	// Every phase differs, stays inside the pixel, and they average out.
	std::set<std::pair<float, float>> seen;
	float                             x = 0, y = 0;
	for (uint32_t i = 0; i < JitterPhases; i++) {
		const auto j = Jitter(i);
		CHECK(std::fabs(j.x) < 0.5f && std::fabs(j.y) < 0.5f);
		seen.insert({j.x, j.y});
		x += j.x;
		y += j.y;
	}
	CHECK(seen.size() == JitterPhases && Jitter(JitterPhases) == Jitter(0));
	CHECK(std::fabs(x / JitterPhases) < 0.03f && std::fabs(y / JitterPhases) < 0.03f);

	const Size scene {1920, 1080};
	CHECK(MovesWithJitter(true, true, 3, scene, scene));
	CHECK(MovesWithJitter(true, false, 300, {960, 540}, scene));
	CHECK(!MovesWithJitter(true, false, 3, scene, scene));           // fullscreen
	CHECK(!MovesWithJitter(false, true, 300, scene, scene));         // HUD
	CHECK(!MovesWithJitter(true, true, 300, {2048, 2048}, scene));   // shadows
	CHECK(!MovesWithJitter(true, true, 300, {0, 0}, {0, 0}));        // no scene yet

	CHECK(KeepsGuestSize({2432, 1368}) && !KeepsGuestSize(scene) && !KeepsGuestSize({3840, 2160}));
	CHECK(!KeepsGuestSize({2048, 2048})); // an atlas
	const float third = 1.0f / 3.0f;
	CHECK(CompositeScale(third, {2432, 1368}) == 0.5f && CompositeScale(third, {3840, 2160}) == third);
	CHECK(CompositeScale(0.75f, {2432, 1368}) == 0.75f && CompositeScale(third, {}) == third);
	std::puts("temporal_upscale_policy_test: ok");
}
