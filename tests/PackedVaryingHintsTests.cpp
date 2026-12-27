// PackedVaryings::Hints: remembered pairs, exact comparison with the pixel shader, forgetting.

#include "graphics/host_gpu/renderer/pipeline/packedVaryingHints.h"

#include <cstdio>
#include <vector>

namespace Libs::Graphics::LiveKnobs::Detail {
int64_t IntSlow(std::string_view, uint64_t, int64_t fallback) { return fallback; }
bool    InitEnabledSlow() noexcept { return false; }
std::atomic<int8_t> g_enabled_cache {0};
} // namespace Libs::Graphics::LiveKnobs::Detail

namespace {

enum class Format : uint8_t { Float32, UNorm8 };
struct Varying {
	uint8_t source_location = 0, source_component = 0, bit_offset = 0, bit_count = 32;
	Format  format   = Format::Float32;
	uint8_t location = 0, component = 0;
	bool    flat = false;
};
struct Request {
	struct Entry {
		uint8_t source_location = 0, source_component = 0, bit_offset = 0, bit_count = 32;
		uint8_t format = 0, location = 0, component = 0, flat = 0;
	};
	uint32_t count = 0;
	Entry    entries[32] {};
};

int  g_failures = 0;
void Check(bool value, const char* message) {
	if (value) return;
	std::fprintf(stderr, "PackedVaryingHintsTests: failed: %s\n", message);
	g_failures++;
}

} // namespace

int main() {
	namespace PV = Libs::Graphics::PackedVaryings;
	Request request;
	request.count      = 2;
	request.entries[0] = {1, 2, 8, 8, 1, 5, 3, 0};
	request.entries[1] = {4, 0, 0, 32, 0, 6, 0, 1};
	std::vector<Varying> varyings {{1, 2, 8, 8, Format::UNorm8, 5, 3, false},
	                               {4, 0, 0, 32, Format::Float32, 6, 0, true}};
	Check(PV::Matches(request, varyings), "equal lists match");
	for (int field = 0; field < 8; field++) {
		auto  other = varyings;
		auto& v     = other[1];
		switch (field) {
			case 0: v.source_location++; break;
			case 1: v.source_component++; break;
			case 2: v.bit_offset++; break;
			case 3: v.bit_count--; break;
			case 4: v.format = Format::UNorm8; break;
			case 5: v.location++; break;
			case 6: v.component++; break;
			default: v.flat = false; break;
		}
		Check(!PV::Matches(request, other), "a changed field does not match");
	}
	varyings.pop_back();
	Check(!PV::Matches(request, varyings), "a shorter list does not match");
	Check(!PV::Matches(Request {}, std::vector<Varying> {}), "an empty list never matches");

	PV::Hints<Request> hints;
	Request            out;
	Check(!hints.Find(1, 2, out) && out.count == 0, "unknown pair leaves the request alone");
	hints.Remember(1, 2, Request {});
	Check(!hints.Find(1, 2, out), "an empty request is not remembered");
	hints.Remember(1, 2, request);
	Check(hints.Find(1, 2, out) && out.count == 2 && out.entries[1].location == 6, "known pair");
	Request none;
	Check(!hints.Find(2, 1, none) && !hints.Find(1, 3, none), "both hashes are part of the key");
	hints.Forget(1, 2);
	Check(!hints.Find(1, 2, none), "a forgotten pair is gone");
	if (g_failures == 0) std::printf("PackedVaryingHintsTests: all passed\n");
	return g_failures == 0 ? 0 : 1;
}
