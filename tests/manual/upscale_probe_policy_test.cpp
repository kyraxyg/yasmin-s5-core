#include "graphics/host_gpu/renderer/upscaleProbePolicy.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

using Libs::Graphics::UpscaleProbe::Policy;

static int g_failed = 0;
static void Check(bool ok, const char* what) {
	if (!ok) {
		std::fprintf(stderr, "FAIL: %s\n", what);
		g_failed = 1;
	}
}

static size_t Count(const char* path, const std::string& call) {
	std::ifstream     file(path);
	const std::string text((std::istreambuf_iterator<char>(file)), {});
	size_t            n = 0;
	for (size_t at = 0; (at = text.find(call, at)) != std::string::npos; at++) n++;
	return n;
}

int main() {
	Check(!Policy::Wanted(nullptr) && !Policy::Wanted("") && !Policy::Wanted("0") && Policy::Wanted("1"), "opt-in");
	for (const double fps: {60.0, 8.0, 1.0}) {
	Policy policy;
	uint32_t flips = 0, shots = 0, last = 0;
	for (uint64_t flip = 0; flip < 100'000; flip++) {
		const auto shot = policy.Shot(flip, static_cast<double>(flip) / fps);
		if (last == 0) Check((shot != 0) == (flip >= Policy::FirstFlip), "first flip");
		flips += shot != 0;
		if (shot != 0 && shot != last) {
			Check(shot == last + 1, "shots are in order");
			shots++;
			last = shot;
		}
	}
	Check(shots == Policy::MaxShots && flips == Policy::MaxShots * Policy::FlipsPerShot, "eight shots of four flips");
	}
	Policy slow; // the hub of Astro Bot ran at 8 fps: 350 flips are more than one interval there
	Check(slow.Shot(1000, 100.0) == 1 && slow.Shot(1004, 100.5) == 0 && slow.Shot(1350, 141.0) == 2, "slow scene");
	Check(Policy::MayWritePass(0, 0, 1000), "small pass");
	Check(!Policy::MayWritePass(Policy::MaxShotBytes, 0, 1), "one shot cannot take the others' room");
	Check(!Policy::MayWritePass(0, Policy::MaxShotsBytes, 1) && Policy::MayWriteCode(Policy::MaxShotsBytes, 100'000),
	      "passes leave room for shader code");
	Check(!Policy::MayWriteCode(Policy::MaxTotalBytes, 1), "file limit");

	const std::string renderer = "src/graphics/host_gpu/renderer/";
	Check(Count((renderer + "renderCompute.cpp").c_str(), "UpscaleProbe::OnDispatch(") == 2, "direct and indirect dispatches");
	Check(Count((renderer + "renderDraw.cpp").c_str(), "UpscaleProbe::OnDraw(") == 2, "both draw paths");
	Check(Count((renderer + "pipeline/pipelineCache.cpp").c_str(), "UpscaleProbe::RememberCode(") == 1, "shader code");
	Check(Count("src/graphics/presentation/videoOut.cpp", "UpscaleProbe::OnFlip(") == 1, "flips");
	Check(Count("android/app/src/main/java/com/kytyps5/android/Diagnostics.kt", "_upscale_probe.txt") == 1, "in the report");
	if (g_failed == 0) std::puts("upscale probe policy: ok");
	return g_failed;
}
