#pragma once

// Astro Bot (PPSA21567, 01.019): cheaper wind for its plants. The rows are the vertex programs that
// integrate the wind, named by the hash the game's own shader compiler stored in them, with the
// changes that apply. Rows and method are from nativeps5 / nativeps5-kyty v1.5.2 (GPL-2.0):
// games/PPSA21567/foliage.tsv, foliageLever.h.
//
//   KYTY_ASTRO_FOLIAGE=0  the game's own programs (default)
//   KYTY_ASTRO_FOLIAGE=1  leave out a buffer atomic whose result the program never reads. The
//                         vertices are the same; the GPU may reuse shaded vertices again.
//   KYTY_ASTRO_FOLIAGE=2  1, and the plants stand still: the wind time of this and of the previous
//                         frame reads zero, and the previous pose exports this frame's.

#include "graphics/shader/shader.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace Libs::Graphics::FoliageWind {

inline constexpr uint32_t MaxLevel = 2;

struct Row {
	uint64_t           hash;
	ShaderWindVariant  still; // level 2; level 1 keeps only no_store
};

// Constant-buffer byte offsets, then export words (parameter * 4 + component): destination, source.
inline constexpr std::array<Row, 54> Rows {{
    {0x02a7b585424acbceull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x02d3a2a20b20f497ull, {true, 2, 3, {196, 200}, {8, 9, 10}, {0, 1, 2}}},
    {0x0434b84744af35fdull, {true, 2, 3, {196, 200}, {7, 8, 9}, {0, 1, 2}}},
    {0x0cc6bfd977a41c9full, {false, 2, 3, {196, 200}, {7, 8, 9}, {0, 1, 2}}},
    {0x10ccb6db19b23242ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x1366a5a25569e651ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x16d327bf8a9fa8f7ull, {false, 2, 3, {196, 200}, {8, 9, 10}, {0, 1, 2}}},
    {0x25fde1808610e1d1ull, {false, 1, 0, {196, 0}, {0, 0, 0}, {0, 0, 0}}},
    {0x335437d689963202ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x3a12b9a535b6126aull, {true, 2, 3, {196, 200}, {7, 8, 9}, {0, 1, 2}}},
    {0x3f4ade30dbfc6e0eull, {true, 2, 3, {196, 200}, {7, 8, 9}, {0, 1, 2}}},
    {0x4f22f999a876bb89ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x5107394443bd7e8aull, {true, 2, 3, {196, 200}, {8, 9, 10}, {0, 1, 2}}},
    {0x54c6592a0c317265ull, {true, 2, 3, {196, 200}, {7, 8, 9}, {0, 1, 2}}},
    {0x56e815e3e50fb3d0ull, {false, 2, 3, {196, 200}, {7, 8, 9}, {0, 1, 2}}},
    {0x5c11550e985179f9ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x5d19bd625018ebcbull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x645af3d9979cc702ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x675c48355a9ded25ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x67e85597375300ceull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x6be99bcc20b865eeull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x6c91cb5083103bc1ull, {true, 2, 3, {196, 200}, {7, 8, 9}, {0, 1, 2}}},
    {0x726af89a0bd907cfull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x7430aed9bfb83425ull, {false, 1, 0, {196, 0}, {0, 0, 0}, {0, 0, 0}}},
    {0x7c5921c705e23c93ull, {false, 1, 0, {196, 0}, {0, 0, 0}, {0, 0, 0}}},
    {0x8014e1fb3fc9b872ull, {false, 2, 3, {196, 200}, {7, 8, 9}, {0, 1, 2}}},
    {0x8333117ace4082ceull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x8521fc28108ecc1dull, {false, 2, 3, {196, 200}, {8, 9, 10}, {0, 1, 2}}},
    {0x8abb56912b8288daull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x8ea215b7a849c9a9ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x91201b4066b2954eull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x92d274bbade9fe0aull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x977341379220c149ull, {false, 1, 0, {196, 0}, {0, 0, 0}, {0, 0, 0}}},
    {0x99fc7a068726c9b6ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0x9a9ef8365040f4d7ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0xa2f418eb623b22bfull, {false, 1, 0, {196, 0}, {0, 0, 0}, {0, 0, 0}}},
    {0xa93d2973527d02e9ull, {true, 2, 3, {196, 200}, {7, 8, 9}, {0, 1, 2}}},
    {0xb4a79c58f4dca2f8ull, {false, 1, 0, {196, 0}, {0, 0, 0}, {0, 0, 0}}},
    {0xb9b8ac8b7d2c3956ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0xbae9b280916a8598ull, {true, 2, 3, {196, 200}, {8, 9, 10}, {0, 1, 2}}},
    {0xbbae5f950ef2df8eull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0xbdced4877bc49b0bull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0xc2a6b8e28f52cbbfull, {true, 2, 3, {196, 200}, {8, 9, 10}, {0, 1, 2}}},
    {0xc82b4f066f235615ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0xd03c46f15e62eb35ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0xd3ae8473533c1488ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0xda1eb600927a5d42ull, {false, 2, 3, {196, 200}, {7, 8, 9}, {0, 1, 2}}},
    {0xdc05b1133cc9eba8ull, {true, 2, 3, {196, 200}, {7, 8, 9}, {0, 1, 2}}},
    {0xe4435856abb12773ull, {true, 2, 3, {196, 200}, {7, 8, 9}, {0, 1, 2}}},
    {0xe5fb40c9ce02d593ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0xe6d11bb2d0c59a4aull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0xeff78c3b836763edull, {false, 2, 3, {196, 200}, {7, 8, 9}, {0, 1, 2}}},
    {0xf5d5a9a4fc56cad1ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
    {0xfa8a625737826062ull, {false, 2, 0, {196, 200}, {0, 0, 0}, {0, 0, 0}}},
}};
static_assert(std::ranges::is_sorted(Rows, {}, &Row::hash));

// The variant of one program at a level; an empty one when the program is not listed.
[[nodiscard]] constexpr ShaderWindVariant Find(uint64_t hash, uint32_t level) {
	const auto row = std::ranges::lower_bound(Rows, hash, {}, &Row::hash);
	if (level == 0 || hash == 0 || row == Rows.end() || row->hash != hash) return {};
	if (level >= MaxLevel) return row->still;
	return {.no_store = row->still.no_store};
}

// The plants' programs of that file, their depth-only one included.
[[nodiscard]] constexpr bool IsPlantProgram(uint64_t program_hash);

// KYTY_ASTRO_FOLIAGE, 0 for anything unknown.
[[nodiscard]] inline uint32_t ParseLevel(const char* text) {
	return text != nullptr && text[0] >= '0' && text[0] <= '2' && text[1] == '\0' ? text[0] - '0' : 0;
}

// Programs of a game file without that marker, where no row above can match. They are named by the
// emulator's own hash of code and literals (XXH3, ShaderMapUserData). Each ends in one
// buffer_atomic_umax without glc, and the program reads no result of it: level 1 leaves it out.
//
// Each also integrates the whole wind twice (eight loops): once for this frame and once for the
// previous frame's world position, whose only use is the pixel shader's motion vector. From level 1
// that position exports this frame's instead, so the second half has no reader and goes away. The
// plants still sway and the camera's part of the motion vector stays; the sway's part is lost.
// KYTY_ASTRO_FOLIAGE_PREV=0 keeps the second half. The wind inputs of these programs are not mapped,
// so level 2 does the same as level 1.
struct Program {
	uint64_t hash;
	uint8_t  previous; // first of the three export words that hold the previous position
};
inline constexpr std::array<Program, 8> Programs {{
    {0x663ef8a1a281b3fcull, 7},
    {0x6a73dda331f01e70ull, 7},
    {0x6ebaccb3efcd0b96ull, 7},
    {0xc18db2d7bbaea234ull, 8},
    {0xe0f545de2e6bc1e9ull, 8},
    {0xeb0a03062d26ca0dull, 7},
    {0xecce0483f6d15742ull, 7},
    {0xfa8977f74901fd90ull, 7},
}};
static_assert(std::ranges::is_sorted(Programs, {}, &Program::hash));

inline constexpr uint64_t DepthProgram = 0x3b721d1612f461f9ull;

// The plants' programs that draw only depth or a shadow map: one pose, no motion vector.
inline constexpr std::array<uint64_t, 4> DepthPrograms {{
    0x0c92ce694fc4b830ull,
    DepthProgram,
    0x62379ec29d4d3f6aull,
    0xa498e8b44f215f3cull,
}};
static_assert(std::ranges::is_sorted(DepthPrograms));

// Every program above bends a plant by integrating the wind along each segment in N equal steps. N
// comes from the material, and one v_cvt_f32_i32 (the only one in each program) turns it into the
// step 1/N, so a smaller N there is a coarser integral of the same bend.
// KYTY_ASTRO_FOLIAGE_STEPS=<n> (live knob plant_steps) limits N, 1 by default; 0 leaves it to the material. All
// programs get the same limit: depth and color passes must place a plant at the same spot.
inline constexpr uint32_t MaxSteps = 64;
// Every program above keeps the pivots of a plant's segments in VGPR arrays of four vec4 and reads
// them with v_movrels: M0 is 4*i, 4*(i+1) or 4*n, where segment i < n and the programs themselves
// tell only i = 0, 1 and 2 apart. The translator cannot see that bound and compares M0 with every
// register after the array, about 30 selects per read, 33 to 69 reads per pass of the loops.
// KYTY_ASTRO_FOLIAGE_ARRAYS=0 (live knob plant_arrays=0) goes back to that.
inline constexpr uint8_t PivotElements = 4;
[[nodiscard]] constexpr bool HasSteps(uint64_t program_hash) {
	return std::ranges::binary_search(DepthPrograms, program_hash) ||
	       std::ranges::binary_search(Programs, program_hash, {}, &Program::hash);
}
[[nodiscard]] constexpr uint8_t ClampSteps(int64_t steps) {
	return static_cast<uint8_t>(std::clamp<int64_t>(steps, 0, MaxSteps));
}

constexpr bool IsPlantProgram(uint64_t program_hash) {
	return program_hash == DepthProgram || std::ranges::binary_search(Programs, program_hash, {}, &Program::hash);
}

// The triangles left of a plant mesh drawn at `keep` percent: the first part of every chunk of
// `chunk` triangles, so what is missing is spread over the mesh. Calls draw(first index, indices).
// The choice depends on the mesh alone: depth, shadow and color passes keep the same triangles.
template <typename Draw>
constexpr void ForEachKeptRange(uint32_t indices, uint32_t keep, uint32_t chunk, Draw&& draw) {
	const uint32_t triangles = indices / 3u;
	if (keep >= 100u || chunk == 0u || triangles <= 1u) {
		draw(0u, indices);
		return;
	}
	const auto kept = static_cast<uint32_t>(std::max<uint64_t>(uint64_t {chunk} * keep / 100u, 1u));
	for (uint64_t first = 0; first < triangles; first += chunk) {
		const auto count = static_cast<uint32_t>(std::min<uint64_t>(kept, triangles - first));
		draw(static_cast<uint32_t>(first * 3u), count * 3u);
	}
}

[[nodiscard]] constexpr ShaderWindVariant FindProgram(uint64_t program_hash, uint32_t level,
                                                      bool drop_previous = true) {
	const auto row = std::ranges::lower_bound(Programs, program_hash, {}, &Program::hash);
	if (level == 0 || row == Programs.end() || row->hash != program_hash) return {};
	ShaderWindVariant variant {.no_store = true};
	if (drop_previous) {
		variant.alias_count = 3;
		for (uint8_t i = 0; i < 3; i++) {
			variant.alias_dst[i] = static_cast<uint8_t>(row->previous + i);
			variant.alias_src[i] = i;
		}
	}
	return variant;
}

// The hash the game's shader compiler left in the program, 0 without one: s_mov_b32 vcc_hi,
// <offset> as the first instruction points at a block that starts with "OrbShdr".
[[nodiscard]] inline uint64_t DeclaredHash(const uint32_t* code, uint32_t size_bytes) {
	constexpr uint32_t Marker = 0xBEEB03FFu, BlockWords = 7, HashWord = 4;
	const uint64_t words = size_bytes / sizeof(uint32_t);
	if (words < 2 || code[0] != Marker) return 0;
	const uint64_t block = (uint64_t {code[1]} + 1) * 2;
	if (block + BlockWords > words) return 0;
	if (std::memcmp(code + block, "OrbShdr", 7) != 0 && std::memcmp(code + block, "barefoo", 7) != 0) return 0;
	return code[block + HashWord] | (uint64_t {code[block + HashWord + 1]} << 32u);
}

} // namespace Libs::Graphics::FoliageWind
