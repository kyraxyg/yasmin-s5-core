#pragma once

#include <cstdint>

// Astro Bot copies its scene colour, and the DCC keys that go with it, with a compute shader that
// loads element i of one typed buffer and stores it as element i of another:
//   v_lshl_add_u32 v4, s8, 6, v0; buffer_load_format_xyzw v[0:3], v4, s[0:3] idxen;
//   buffer_store_format_xyzw v[0:3], v4, s[4:7] idxen
// As a dispatch, this takes the scene image to a guest buffer and back, twice per frame, and makes
// the CPU wait for the copied keys. Here: which dispatches of it are plain byte copies.
namespace Libs::Graphics::ComputeBufferCopyPolicy {

inline constexpr uint64_t CopyShader  = 0xc90f8628c23e7ef2ull;
inline constexpr uint32_t ThreadCount = 64;
// Larger copies without an image stay on the GPU.
inline constexpr uint64_t MaxCpuCopy = 1u << 20u;

struct View {
	uint64_t address         = 0;
	uint32_t stride          = 0;
	uint32_t records         = 0;
	uint32_t format          = 0;
	uint32_t swizzle         = 0; // DST_SEL_XYZW
	bool     plain_addressing = false; // no swizzled, thread-indexed or raw-checked addressing
};

// Components of the formats whose load and store keep every bit; 0 for any other format.
[[nodiscard]] constexpr uint32_t ExactComponents(uint32_t format) noexcept {
	switch (format) {
		case 20: // 32 UINT, SINT, FLOAT
		case 21:
		case 22: return 1;
		case 27: // 16_16 UINT, SINT
		case 28:
		case 62: // 32_32 UINT, SINT, FLOAT
		case 63:
		case 64: return 2;
		case 56: // 8_8_8_8 UNORM, UINT, SINT
		case 60:
		case 61:
		case 69: // 16_16_16_16 UINT, SINT
		case 70:
		case 75: // 32_32_32_32 UINT, SINT, FLOAT
		case 76:
		case 77: return 4;
		default: return 0;
	}
}

[[nodiscard]] constexpr uint32_t ElementBytes(uint32_t format) noexcept {
	switch (format) {
		case 20:
		case 21:
		case 22:
		case 27:
		case 28:
		case 56:
		case 60:
		case 61: return 4;
		case 62:
		case 63:
		case 64:
		case 69:
		case 70: return 8;
		case 75:
		case 76:
		case 77: return 16;
		default: return 0;
	}
}

// Bytes that `groups` workgroups copy from the start of `source` to the start of `destination`,
// or 0 if the dispatch is not a copy of the same bytes.
[[nodiscard]] constexpr uint64_t CopiedBytes(const View& source, const View& destination,
                                             uint64_t groups) noexcept {
	const auto components = ExactComponents(source.format);
	if (components == 0 || source.format != destination.format ||
	    source.swizzle != destination.swizzle || source.stride != ElementBytes(source.format) ||
	    destination.stride != source.stride || !source.plain_addressing ||
	    !destination.plain_addressing || source.address == 0 || destination.address == 0 ||
	    ((source.address | destination.address) & 3u) != 0) {
		return 0;
	}
	for (uint32_t i = 0; i < components; i++) {
		if (((source.swizzle >> (3u * i)) & 7u) != 4u + i) {
			return 0;
		}
	}
	const uint64_t invocations = groups * ThreadCount;
	// Stores past the end are dropped; loads past the end give zero, which is no copy.
	const uint64_t elements = invocations < destination.records ? invocations : destination.records;
	const uint64_t bytes    = elements * source.stride;
	if (elements == 0 || elements > source.records || bytes > UINT64_MAX - source.address ||
	    bytes > UINT64_MAX - destination.address ||
	    (source.address < destination.address + bytes && destination.address < source.address + bytes)) {
		return 0;
	}
	return bytes;
}

} // namespace Libs::Graphics::ComputeBufferCopyPolicy
