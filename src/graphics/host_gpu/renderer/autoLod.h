#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_AUTOLOD_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_AUTOLOD_H_

// KYTY_AUTO_LOD=1 (live knob auto_lod): indexed triangle lists whose index and position data stay
// unchanged in guest memory are drawn with fewer triangles. A worker reduces each list once
// (meshDecimate.h); until then, and again after any write to the data, the guest's own list is drawn.
//
// KYTY_AUTO_LOD=2 keeps every triangle and only sorts the lists for the GPU's vertex cache.
//
// Live knobs: lod_err and lod_shadow_err, the allowed deviation in 1/10000 of the mesh's largest
// extent; lod_edge, the same limit in percent of the mean edge; lod_min, the smallest index count.

#include "common/abi.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <cstdint>
#include <memory>

namespace Libs::Graphics {

class RenderContext;

namespace AutoLod {

// A write to guest memory by the CPU or the GPU. Any thread, also inside the fault handler.
void NoteWrite(uint64_t address, uint64_t size) noexcept;
// A guest frame ended: where its flip lies among the draws, not when it is shown.
void NoteFlip() noexcept;
// 0: off, 1: fewer triangles, 2: the same triangles in a better order.
[[nodiscard]] int64_t Mode();

struct Source {
	uint64_t      index_address    = 0;
	uint32_t      index_count      = 0;
	vk::IndexType index_type       = vk::IndexType::eUint16;
	uint64_t      position_address = 0; // three floats per vertex
	uint32_t      position_stride  = 0;
	uint32_t      position_count   = 0;
	int32_t       vertex_offset    = 0;
	bool          shadow           = false;
	bool          reorder          = false; // sort only; the position fields stay zero
	bool          snorm16          = false; // four 16-bit signed normalized values instead of floats

	bool operator==(const Source&) const = default;
};

// What a pass does with the depth of the surface. Lists of one surface share their triangles:
// a depth pass, the colour pass that tests against it and the one that wants equal depth.
enum Role : uint8_t { RoleDepth = 1, RoleColor = 2, RoleEqual = 4 };

struct Reduced {
	vk::Buffer     buffer = nullptr;
	vk::DeviceSize offset = 0;
	uint32_t       count  = 0; // 0: draw the guest's list
	uint64_t       coverage_key = 0; // not 0: count the draw's samples and pass them to AddCoverage
	uint32_t       coverage_frame = 0;
};

// Owned and called by the thread that records draws.
//
// lod_far (KYTY_AUTO_LOD_FAR, off by default): surfaces that pass less than lod_far/100 samples per
// triangle, and no more than lod_far_px in all, in their best draw get a second, much coarser list, chosen between frames for all passes of
// the surface. lod_far_err, lod_far_drop: its error limit in 1/10000 and the percentage of small pieces
// (leaves) it leaves out; lod_far=-1 uses it everywhere, for measuring.
void AddCoverage(uint64_t key, uint32_t frame, uint64_t samples);

class Cache {
public:
	Cache();
	~Cache();
	Cache(const Cache&)            = delete;
	Cache& operator=(const Cache&) = delete;

	// Call after the draw's vertex and index buffers were obtained from the buffer cache.
	// role is ignored for shadows.
	[[nodiscard]] Reduced Find(RenderContext& context, const Source& source, Role role = RoleColor);

	// A draw into the scene that cannot be reduced: other lists of this size may be the same surface
	// in another pass, so they keep their triangles too.
	void KeepWhole(uint32_t index_count);

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace AutoLod
} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_AUTOLOD_H_
