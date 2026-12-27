#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DRAWSAMPLER_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DRAWSAMPLER_H_

#include "graphics/host_gpu/renderer/drawVisibility.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <array>
#include <cstdint>
#include <deque>
#include <span>
#include <utility>
#include <vector>

namespace Libs::Graphics {

struct GraphicContext;
class MasterSemaphore;

// Occlusion queries around the draws whose ticket asks for one (drawVisibility.h). Nothing is created
// while no draw asks. Recording thread only.
class DrawSampler {
public:
	DrawSampler(GraphicContext& graphics, MasterSemaphore& master);
	~DrawSampler();
	DrawSampler(const DrawSampler&)            = delete;
	DrawSampler& operator=(const DrawSampler&) = delete;

	// A command buffer was begun (outside a render pass) / was submitted.
	void Begin(vk::CommandBuffer buffer);
	void Submitted(uint64_t tick);
	// Around one draw, both inside its render pass. False: the draw is not counted, its result is Unknown.
	[[nodiscard]] bool BeginDraw(vk::CommandBuffer buffer, const VisibilityTicket& ticket);
	void               EndDraw(vk::CommandBuffer buffer);

	// The ticket of the draw being recorded. A draw that ends without taking its ticket gets the result
	// Unknown, so that the front thread never waits for it.
	class Scope {
	public:
		explicit Scope(const VisibilityTicket& ticket) noexcept;
		~Scope();
		Scope(const Scope&)            = delete;
		Scope& operator=(const Scope&) = delete;

	private:
		VisibilityTicket m_ticket;
	};
	[[nodiscard]] static VisibilityTicket Take() noexcept;
	static void                           GiveUp(const VisibilityTicket& ticket);

private:
	static constexpr uint32_t Queries  = 2048; // per pool, one pool per command buffer
	static constexpr uint32_t MaxPools = 96;

	struct Pool {
		vk::QueryPool pool = nullptr;
		uint32_t      used = Queries; // queries to reset before the next use
	};
	struct Recording {
		Pool                          pool;
		uint64_t                      tick = 0;
		std::vector<VisibilityTicket> draws;
	};

	void Collect();

	GraphicContext&            m_graphics;
	MasterSemaphore&           m_master;
	Recording                  m_current;
	std::deque<Recording>      m_pending;
	std::vector<Pool>          m_free;
	std::vector<vk::QueryPool> m_all;
	uint32_t                   m_idle = UINT32_MAX; // command buffers since a draw asked to be counted
};

// KYTY_DRAW_TRACE=<file> with live draw_trace=<frames>: writes what every draw of that many frames
// reads and draws, for looking at it off the device. <file>.samples gets the counted samples.
namespace DrawTrace {

struct Draw {
	uint32_t frame = 0, serial = 0;
	uint64_t vertex_shader = 0, pixel_shader = 0;
	uint64_t index_address = 0;
	uint32_t index_count = 0, instance_count = 0;
	int32_t  vertex_offset  = 0;
	uint32_t first_instance = 0;
	uint64_t depth_address = 0, color_address = 0;
	uint32_t width = 0, height = 0, colors = 0;
	uint32_t depth_flags = 0; // 1: test, 2: write, bits 4..: the guest's compare function
	uint32_t kind        = 0; // 1: indexed, 2: emulated mesh, 4: indirect, 8: writes buffers
	uint32_t depth_slice = 0;
	uint32_t object_id   = 0;
	std::array<float, 4> viewport {};
};
// One piece of guest memory or a register block that belongs to a draw.
struct Piece {
	uint32_t                  kind    = 0;
	uint64_t                  address = 0;
	std::span<const uint32_t> words;
};

[[nodiscard]] bool Enabled(); // KYTY_DRAW_TRACE is set
// The front thread, per draw: whether the draws of this frame are written.
[[nodiscard]] bool WantsFrame(uint32_t frame);
void               Write(const Draw& draw, std::span<const Piece> pieces);
void               WriteSamples(uint32_t frame, uint32_t serial, uint64_t samples);

} // namespace DrawTrace

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DRAWSAMPLER_H_
