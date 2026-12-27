#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PRIMCOUNTER_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PRIMCOUNTER_H_

#include "graphics/host_gpu/vulkanCommon.h"

#include <cstdint>
#include <deque>
#include <map>
#include <tuple>
#include <vector>

// KYTY_GPU_PRIMS=1 (a measurement; nothing is created without it): every draw runs in a pipeline
// statistics query, and every five seconds the log lists, per vertex shader and target, how many
// triangles went in and how many the clipper let through. What it drops lies outside the view: that
// share is what culling before the draw could save. Live key gpu_prims=0 pauses it.
namespace Libs::Graphics {

struct GraphicContext;
class MasterSemaphore;

class PrimCounter {
public:
	struct Draw {
		uint64_t vertex_shader = 0;
		uint32_t width         = 0;
		uint32_t height        = 0;
		uint32_t colors        = 0;
		uint32_t instances     = 0;
	};

	PrimCounter(GraphicContext& graphics, MasterSemaphore& master);
	~PrimCounter();
	PrimCounter(const PrimCounter&)            = delete;
	PrimCounter& operator=(const PrimCounter&) = delete;

	// KYTY_GPU_PRIMS=1: the device enables the query feature.
	[[nodiscard]] static bool Requested();
	// Whether the created device has the feature; without it nothing is counted.
	static void SetSupported(bool supported);

	// Recording thread only: a command buffer was begun / was submitted.
	void Begin(vk::CommandBuffer buffer);
	void Submitted(uint64_t tick);
	// Around one draw, both inside its render pass. BeginDraw is false when the draw is not counted.
	[[nodiscard]] bool BeginDraw(vk::CommandBuffer buffer, const Draw& draw);
	void               EndDraw(vk::CommandBuffer buffer);

private:
	static constexpr uint32_t Queries = 2048; // per command buffer
	static constexpr uint32_t Values  = 4;    // in bit order, see Begin

	struct Recording {
		vk::QueryPool     pool = nullptr;
		uint64_t          tick = 0;
		std::vector<Draw> draws;
	};
	struct Sum {
		uint64_t draws = 0, instances = 0;
		uint64_t triangles = 0, clip_in = 0, clip_out = 0, pixels = 0;
		uint64_t unseen_draws = 0, unseen_triangles = 0; // draws of which nothing passed the clipper
	};

	void Collect();
	void Report();

	GraphicContext&            m_graphics;
	MasterSemaphore&           m_master;
	Recording                  m_current;
	std::deque<Recording>      m_pending;
	std::vector<vk::QueryPool> m_free;
	std::vector<vk::QueryPool> m_all;
	std::map<std::tuple<uint64_t, uint32_t, uint32_t, uint32_t>, Sum> m_sums; // shader, width, height, colors
	int64_t                    m_reported_ns = 0;
	uint64_t                   m_skipped     = 0;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PRIMCOUNTER_H_
