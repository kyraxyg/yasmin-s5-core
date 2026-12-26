// KYTY_TEX_MIP_SKIP: which textures lose their finest levels, and what a view's minimum LOD becomes.
#include "graphics/host_gpu/renderer/image/mipSkip.h"

#include <cstdio>
#include <cstdlib>

using namespace Libs::Graphics;

static void Check(bool ok, const char* what) {
	if (!ok) {
		std::fprintf(stderr, "mip skip: %s\n", what);
		std::exit(1);
	}
}

int main() {
	Check(MipSkip::Levels(0, 4096, 4096, 13) == 0, "off");
	Check(MipSkip::Levels(1, 4096, 4096, 13) == 1 && MipSkip::Levels(2, 2048, 2048, 12) == 2, "large");
	Check(MipSkip::Levels(9, 4096, 4096, 13) == MipSkip::kMaxSkipped, "at most three");
	Check(MipSkip::Levels(2, 512, 512, 10) == 0 && MipSkip::Levels(2, 512, 1024, 11) == 2, "size limit");
	Check(MipSkip::Levels(2, 4096, 4096, 1) == 0 && MipSkip::Levels(2, 4096, 4096, 3) == 0 &&
	          MipSkip::Levels(3, 4096, 4096, 4) == 1,
	      "single levels and short chains stay whole");
	Check(MipSkip::Levels(2, 1032, 1032, 11) == 1 && MipSkip::Levels(3, 4096, 4, 13) == 0, "whole blocks");
	for (uint32_t skip = 0; skip <= 3; skip++) {
		for (uint32_t width = 4; width <= 8192; width += 4) {
			for (uint32_t height: {4u, 64u, 1020u, 1024u, 1080u, 4096u}) {
				for (uint32_t levels = 1; levels <= 14; levels++) {
					const auto lost = MipSkip::Levels(skip, width, height, levels);
					Check(lost <= skip && (lost == 0 || (levels - lost >= MipSkip::kMinLevels &&
					                                     (width >> lost) % 4 == 0 && (width >> lost) != 0 &&
					                                     (height >> lost) % 4 == 0 && (height >> lost) != 0)),
					      "invariants");
				}
			}
		}
	}
	// A view clamped to guest level base + min_lod stays there, or starts at the first level left.
	for (uint32_t base = 0; base < 6; base++) {
		for (uint32_t host = 0; host < 6; host++) {
			for (uint32_t min_lod = 0; min_lod < 2048; min_lod += 64) {
				const auto native_base  = std::max(base, host) - host;
				const auto native_clamp = native_base * 256 + MipSkip::MinLod(min_lod, base, host);
				Check(native_clamp + host * 256 == std::max(base * 256 + min_lod, host * 256), "minimum LOD");
			}
		}
	}
	Check(MipSkip::Parse(nullptr) == 0 && MipSkip::Parse("") == 0 && MipSkip::Parse("2") == 2 &&
	          MipSkip::Parse("4") == 0 && MipSkip::Parse("12") == 0 && MipSkip::Parse("-1") == 0,
	      "parse");
	std::puts("mip skip tests passed");
}
