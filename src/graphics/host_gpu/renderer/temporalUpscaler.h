#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_TEMPORALUPSCALER_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_TEMPORALUPSCALER_H_

#include "common/common.h"
#include "graphics/host_gpu/renderer/cache/textureCache.h"
#include "graphics/host_gpu/renderer/dynamicState.h"
#include "graphics/host_gpu/renderer/fsr4Network.h"
#include "graphics/host_gpu/renderer/fsr4Npu.h"
#include "graphics/host_gpu/renderer/pipeline/descriptors.h"
#include "graphics/host_gpu/renderer/renderTarget.h"
#include "graphics/host_gpu/renderer/temporalUpscalePolicy.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <array>
#include <atomic>
#include <optional>
#include <thread>

namespace Libs::Graphics {

struct GraphicContext;
struct RenderDepthInfo;
class CommandBuffer;

// KYTY_UPSCALER=gsr2 in Astro Bot: Snapdragon GSR 2 draws in place of the game's own temporal
// upscaling shader, with the same images, targets and constants (temporalUpscalePolicy.h). Every
// other pass of the frame is the game's. Used under the renderer context mutex.
// KYTY_UPSCALER=fsr4 is an experiment: AMD FSR 4 (fsr4Network.h) computes the picture on the GPU and
// the draw only copies it. It needs the pack file KYTY_FSR4_FILE and the input size of that pack's
// model; until it is ready, and wherever it cannot run, GSR 2 draws.
class TemporalUpscaler {
public:
	explicit TemporalUpscaler(GraphicContext& graphics);
	~TemporalUpscaler();
	KYTY_CLASS_NO_COPY(TemporalUpscaler);

	// The option is on and the running title is supported.
	[[nodiscard]] static bool Enabled();

	// Images of this guest size are not scaled at the moment (TemporalUpscale::HeldSize).
	[[nodiscard]] static bool Holds(uint32_t width, uint32_t height) {
		return s_held.width != 0 && s_held == TemporalUpscale::Size {width, height};
	}
	// Call before the targets of the guest's upscaling draw are acquired.
	static void Hold(const PreparedBindings& pixel, vk::Extent3D output);
	static void Release() { s_held = {}; }

	// The viewport offset of a draw in host pixels, and a note of the scene's depth buffer.
	[[nodiscard]] TemporalUpscale::Vec2 SceneJitter(const RenderDepthInfo& depth, bool indexed,
	                                                uint32_t vertices, const RenderState& rendering,
	                                                int frame);

	struct Work {
		TemporalUpscale::Push                 push;
		std::array<vk::DescriptorImageInfo, 4> images {};
		Image*                                depth = nullptr;
		bool                                  fsr4  = false; // images[1] is the finished picture
	};
	// Whether this draw is the guest's upscaling and can be replaced. Call after the bindings'
	// layouts are final and before the pass begins; moves the depth buffer to a readable layout.
	[[nodiscard]] std::optional<Work> Prepare(const PreparedBindings& pixel,
	                                          const RenderState& rendering, TextureCache& cache,
	                                          CommandScheduler& scheduler, int frame);
	// Records the draw into the open pass.
	void Record(const Work& work, const RenderState& rendering, CommandBuffer& buffer,
	            DynamicState& dynamic_state);

private:
	void CreatePipeline(vk::Format format);
	void LoadFsr4();
	// Records the network for this frame when it can run.
	void RunFsr4(Work& work, const TemporalUpscale::Constants& constants, TemporalUpscale::Size input,
	             bool has_depth, bool reset, CommandScheduler& scheduler);

	static TemporalUpscale::Size s_held;

	GraphicContext&         m_graphics;
	vk::Sampler             m_linear     = nullptr;
	vk::Sampler             m_nearest    = nullptr;
	vk::DescriptorSetLayout m_set_layout = nullptr;
	vk::PipelineLayout      m_layout     = nullptr;
	vk::Pipeline            m_pipeline   = nullptr;
	vk::Format              m_format     = vk::Format::eUndefined;

	TemporalUpscale::Size m_scene;      // guest size of the last upscaled input
	TemporalUpscale::Size m_scene_host; // and its host size
	TemporalUpscale::Size m_output_host;
	uint64_t              m_count      = 0;
	int                   m_last_frame = -1000;
	bool                  m_moved      = false; // draws of this frame used the jitter
	bool                  m_reversed   = false;
	ImageId               m_depth;
	uint64_t              m_depth_address = 0;
	uint32_t              m_refused       = 0;

	Fsr4Network       m_fsr4;
	Fsr4Npu           m_fsr4_npu; // KYTY_FSR4_NPU=<folder>: runs the network, the GPU only its ends
	std::thread       m_fsr4_loader;
	std::atomic_bool  m_fsr4_ready = false;
	// GPU time from the end of the first pass to the start of the last one: how long it waits.
	void              ReadFsr4Gap();
	vk::QueryPool     m_gap_queries;
	uint64_t          m_gap_frames = 0;
	double            m_gap_us     = 0.0; // running mean
	double            m_tick_ns    = 0.0;
	bool              m_fsr4_ran   = false; // in the last upscaled frame, so its history is good
	vk::Pipeline      m_copy_pipeline = nullptr;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_TEMPORALUPSCALER_H_
