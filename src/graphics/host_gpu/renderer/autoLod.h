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
// A guest frame ended. Any thread.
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

	bool operator==(const Source&) const = default;
};

struct Reduced {
	vk::Buffer     buffer = nullptr;
	vk::DeviceSize offset = 0;
	uint32_t       count  = 0; // 0: draw the guest's list
};

// Owned and called by the thread that records draws.
class Cache {
public:
	Cache();
	~Cache();
	Cache(const Cache&)            = delete;
	Cache& operator=(const Cache&) = delete;

	// Call after the draw's vertex and index buffers were obtained from the buffer cache.
	[[nodiscard]] Reduced Find(RenderContext& context, const Source& source);

	// Colour draws of these positions keep their triangles from now on: a pass that is not reduced
	// draws the same surface.
	void KeepWhole(uint64_t position_address);

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace AutoLod
} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_AUTOLOD_H_
