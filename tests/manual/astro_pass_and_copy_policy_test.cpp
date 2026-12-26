#include "graphics/host_gpu/renderer/atomicPassWrites.h"
#include "graphics/host_gpu/renderer/computeBufferCopyPolicy.h"

#include <cstdio>
#include <cstdlib>

using namespace Libs::Graphics;
namespace Copy = ComputeBufferCopyPolicy;

static void Check(bool ok, const char* what) {
	if (!ok) {
		std::fprintf(stderr, "FAILED: %s\n", what);
		std::exit(1);
	}
}

static void AtomicWrites() {
	AtomicPassWrites pass;
	AtomicPassWrites draw;
	Check(draw.Add(0x1000, 128) && pass.Empty() && !pass.Covers(draw), "first draw keeps its barrier");
	Check(pass.Add(draw) && pass.Covers(draw) && !pass.Empty(), "same buffer shares the pass");
	Check(pass.Overlaps(0x107c, 4) && pass.Overlaps(0x0ff0, 0x20), "a reader is found");
	Check(!pass.Overlaps(0x1080, 64) && !pass.Overlaps(0x0f80, 128) && !pass.Overlaps(0x1000, 0),
	      "neighbours are no readers");
	Check(pass.Covers(0x1010, 0x70) && !pass.Covers(0x1010, 0x71) && !pass.Covers(0x0ff0, 0x20),
	      "partly new ranges need a barrier");
	AtomicPassWrites wider = draw;
	Check(wider.Add(0x9000, 16) && !pass.Covers(wider), "another buffer needs a barrier");
	Check(!pass.Add(0, 16) && !pass.Add(0x1000, 0) && !pass.Add(UINT64_MAX - 3, 16), "invalid ranges");
	pass.Clear();
	Check(pass.Empty() && !pass.Overlaps(0x1000, 128) && !pass.Covers(draw), "a new pass is empty");
	for (uint64_t i = 0; i < AtomicPassWrites::MaxRanges; i++) {
		Check(pass.Add(0x10000 + i * 0x100, 16), "ranges fit");
	}
	Check(!pass.Add(0x90000, 16) && pass.Add(0x10000, 8), "a full set refuses only new ranges");
}

static void BufferCopies() {
	// The two dispatches recorded in the level: keys, then a 1920x1080 RGBA16F scene.
	const Copy::View keys {0x572000000, 4, 20480, 20, 0x204, true};
	Copy::View       to   = keys;
	to.address            = 0x572c00000;
	Check(Copy::CopiedBytes(keys, to, 320) == 81920, "DCC keys");
	Copy::View scene {0x516480000, 4, 0xff0000 / 4, 20, 0x204, true};
	Copy::View behind = scene;
	behind.address    = 0x53d100000;
	Check(Copy::CopiedBytes(scene, behind, 65280) == 0xff0000, "scene colour");
	Check(Copy::CopiedBytes(scene, behind, 65281) == 0xff0000, "stores past the end are dropped");
	Check(Copy::CopiedBytes(scene, behind, 10) == 2560, "partial copy");

	auto bad = behind;
	bad.records++;
	Check(Copy::CopiedBytes(scene, bad, 65281) == 0, "loads past the end are zero");
	bad = behind;
	bad.format = 22;
	Check(Copy::CopiedBytes(scene, bad, 65280) == 0, "a conversion is no copy");
	bad = behind;
	bad.swizzle = 0x205;
	Check(Copy::CopiedBytes(scene, bad, 65280) == 0, "a swizzle is no copy");
	bad = behind;
	bad.stride = 8;
	Check(Copy::CopiedBytes(scene, bad, 65280) == 0, "a stride change is no copy");
	bad = behind;
	bad.plain_addressing = false;
	Check(Copy::CopiedBytes(scene, bad, 65280) == 0, "swizzled addressing");
	bad = behind;
	bad.address = scene.address + 0x100;
	Check(Copy::CopiedBytes(scene, bad, 65280) == 0, "overlap");
	Check(Copy::CopiedBytes(scene, behind, 0) == 0, "empty dispatch");
	// R8G8B8A8 needs all four components; a red-only swizzle would drop three.
	Copy::View bytes = scene;
	bytes.format     = 56;
	auto bytes_to    = behind;
	bytes_to.format  = 56;
	Check(Copy::CopiedBytes(bytes, bytes_to, 65280) == 0, "missing components");
	bytes.swizzle = bytes_to.swizzle = 0xfac;
	Check(Copy::CopiedBytes(bytes, bytes_to, 65280) == 0xff0000, "RGBA8");
	bytes.format = bytes_to.format = 57; // SNORM: -128 becomes -127
	Check(Copy::CopiedBytes(bytes, bytes_to, 65280) == 0, "inexact format");
}

int main() {
	AtomicWrites();
	BufferCopies();
	std::puts("astro pass and copy policy: ok");
}
