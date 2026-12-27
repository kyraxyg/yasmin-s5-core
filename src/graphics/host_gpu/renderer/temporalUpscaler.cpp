#include "graphics/host_gpu/renderer/temporalUpscaler.h"

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/perfWaits.h"
#include "gpu_blit_shaders/gpu_blit_fs_triangle_spv.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/depthRenderTarget.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/shader/shader.h"
#include "loader/systemContent.h"
#include "post_process_shaders/pp_fsr4_copy_spv.h"
#include "post_process_shaders/pp_sgsr2_spv.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fmt/format.h>
#include <fmt/ranges.h>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#if defined(__ANDROID__)
#include <SDL3/SDL_system.h>
#endif

namespace Libs::Graphics {

namespace Policy = TemporalUpscale;

namespace {

// Frames without the guest's upscaling after which the jitter stops: other scenes would shake.
constexpr int MaxFrameGap = 3;
constexpr uint32_t GapFrames = 8; // frames of m_gap_queries

Policy::Size SizeOf(vk::Extent3D extent) { return {extent.width, extent.height}; }

bool Fsr4Wanted() {
	const char* option = std::getenv("KYTY_UPSCALER");
	return option != nullptr && std::string_view(option) == "fsr4";
}

void Say(const std::string& line) {
	Log::WriteToConsoleAndLog(line + "\n");
	Common::PerfStats::EmitLine(line);
}

// Android runs code from the app's private folder, not from where adb can write, so the app takes
// its own copy, as it does with custom GPU drivers. Returns the copy's folder, or says why not.
std::string PrivateCopy(const std::string& folder, std::string& error) {
#if defined(__ANDROID__)
	namespace fs           = std::filesystem;
	const char* const root = SDL_GetAndroidInternalStoragePath();
	if (root == nullptr) {
		error = "no private folder";
		return {};
	}
	const auto      target = fs::path(root) / "fsr4npu";
	std::error_code ec;
	fs::create_directories(target, ec);
	for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
		if (!it->is_regular_file(ec)) continue;
		const auto      copy = target / it->path().filename();
		std::error_code missing;
		const auto      size = fs::file_size(copy, missing);
		if (!missing && size == it->file_size(ec) &&
		    fs::last_write_time(copy, missing) >= it->last_write_time(ec)) {
			continue;
		}
		fs::copy_file(it->path(), copy, fs::copy_options::overwrite_existing, ec);
	}
	if (ec) error = "copying " + folder + ": " + ec.message();
	return ec ? std::string {} : target.string();
#else
	static_cast<void>(error);
	return folder;
#endif
}

float JitterStrength() {
	static const float strength = [] {
		const char* value = std::getenv("KYTY_GSR2_JITTER"); // 0: only the guest's own jitter
		return value != nullptr && std::strcmp(value, "0") == 0 ? 0.0f : 1.0f;
	}();
	return strength;
}

} // namespace

bool TemporalUpscaler::Enabled() {
	static const bool enabled = [] {
		const char* option = std::getenv("KYTY_UPSCALER");
		if (option == nullptr || (std::string_view(option) != "gsr2" && !Fsr4Wanted())) return false;
		std::string title;
		return Loader::SystemContentParamSfoGetString("TITLE_ID", &title) && title == "PPSA21567";
	}();
	return enabled;
}

Policy::Size TemporalUpscaler::s_held;

void TemporalUpscaler::Hold(const PreparedBindings& pixel, vk::Extent3D output) {
	s_held = pixel.images.size() == 3
	             ? Policy::HeldSize(SizeOf(pixel.images[1].desc.info.extent), SizeOf(output))
	             : Policy::Size {};
}

TemporalUpscaler::TemporalUpscaler(GraphicContext& graphics): m_graphics(graphics) {
	if (!Fsr4Wanted()) return;
	if (!m_graphics.fsr4_features_enabled) {
		Say("[fsr4] this GPU driver lacks 8 or 16 bit arithmetic; GSR 2 runs");
		return;
	}
	// The driver compiles the network's shaders for seconds; the game goes on meanwhile.
	m_fsr4_loader = std::thread([this] { LoadFsr4(); });
}

void TemporalUpscaler::LoadFsr4() {
	const char* path = std::getenv("KYTY_FSR4_FILE");
	std::ifstream file(path != nullptr ? path : "", std::ios::binary);
	if (!file) {
		Say("[fsr4] KYTY_FSR4_FILE cannot be read; GSR 2 runs");
		return;
	}
	const std::vector<char> pack((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	bool on_npu = false;
	if (const char* folder = std::getenv("KYTY_FSR4_NPU"); folder != nullptr && folder[0] != '\0') {
		std::string why;
		const auto  copy = PrivateCopy(folder, why);
		if (why.empty()) why = m_fsr4_npu.Open(m_graphics.device, copy);
		on_npu         = why.empty();
		if (!on_npu) Say("[fsr4] the NPU cannot run the network, the GPU does: " + why);
	}
	const auto error = m_fsr4.Create(m_graphics.physical_device, m_graphics.device,
	                                 {reinterpret_cast<const uint8_t*>(pack.data()), pack.size()},
	                                 on_npu ? &m_fsr4_npu.Memory() : nullptr);
	Say(error.empty() ? (!on_npu                             ? "[fsr4] ready"
	                     : m_fsr4.SharedInput() == nullptr ? "[fsr4] ready, network on the NPU, in its own memory"
	                                                       : "[fsr4] ready, network on the NPU, with copies") : "[fsr4] failed: " + error + "; GSR 2 runs");
	m_fsr4_ready.store(error.empty(), std::memory_order_release);
}

void TemporalUpscaler::RunFsr4(Work& work, const Policy::Constants& constants, Policy::Size input,
                               bool has_depth, bool reset, CommandScheduler& scheduler) {
	const bool ran = std::exchange(m_fsr4_ran, false);
	if (!has_depth || !m_fsr4_ready.load(std::memory_order_acquire) ||
	    !Policy::Fsr4Input(input)) {
		return;
	}
	const bool on_npu = m_fsr4.RunsOutside();
	if (on_npu && !m_fsr4_npu.Working()) {
		m_fsr4_ready.store(false, std::memory_order_release);
		Say("[fsr4] the NPU failed; GSR 2 runs");
		return;
	}
	auto command = scheduler.Current().Handle();
	static const float exposure = [] {
		const char* value = std::getenv("KYTY_FSR4_EXPOSURE");
		const float e     = value != nullptr ? std::strtof(value, nullptr) : 1.0f;
		return e > 0.0f ? e : 1.0f;
	}();
	vk::MemoryBarrier written {};
	written.srcAccessMask = vk::AccessFlagBits::eMemoryWrite;
	written.dstAccessMask = vk::AccessFlagBits::eShaderRead;
	command.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
	                        vk::PipelineStageFlagBits::eComputeShader, {}, 1, &written, 0, nullptr, 0,
	                        nullptr);
	Fsr4Network::Input in;
	in.motion          = work.images[0];
	in.color           = work.images[1];
	in.depth           = work.images[3];
	in.width           = input.width;
	in.height          = input.height;
	in.jitter[0]       = work.push.jitter.x;
	in.jitter[1]       = work.push.jitter.y;
	in.motion_scale[0] = in.motion_scale[1] = constants.motion ? -1.0f : 0.0f;
	in.motion_bias[0]                       = work.push.motion_bias.x;
	in.motion_bias[1]                       = work.push.motion_bias.y;
	in.exposure                             = exposure;
	in.reversed                             = m_reversed;
	in.reset                                = reset || constants.restart || !ran;
	if (on_npu) {
		// The GPU makes the network's input, the NPU runs behind that submission, and the next
		// submission waits for the NPU's output.
		ReadFsr4Gap();
		const auto query = static_cast<uint32_t>(m_gap_frames % GapFrames) * 2;
		command.resetQueryPool(m_gap_queries, query, 2);
		m_fsr4.RecordFirst(command, in);
		command.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, m_gap_queries, query);
		const auto tick = scheduler.CurrentTick();
		scheduler.Flush();
		const auto done = m_fsr4_npu.Queue(scheduler.GetMasterSemaphore().Handle(), tick,
		                                   m_fsr4.SharedInput(), m_fsr4.SharedOutput());
		const auto last = scheduler.Current().Handle();
		last.writeTimestamp(vk::PipelineStageFlagBits::eTopOfPipe, m_gap_queries, query + 1);
		m_fsr4.RecordLast(last, in);
		m_gap_frames++;
		SubmitInfo submit;
		submit.AddWait(m_fsr4_npu.Done(), done);
		scheduler.Flush(submit);
	} else {
		m_fsr4.Record(command, in);
	}
	const vk::DescriptorImageInfo picture {nullptr, m_fsr4.OutputView(), vk::ImageLayout::eGeneral};
	work.images = {picture, picture, picture, picture};
	work.fsr4   = true;
	m_fsr4_ran  = true;
}

void TemporalUpscaler::ReadFsr4Gap() {
	if (m_gap_queries == nullptr) {
		vk::QueryPoolCreateInfo info {};
		info.queryType  = vk::QueryType::eTimestamp;
		info.queryCount = GapFrames * 2;
		static_cast<void>(m_graphics.device.createQueryPool(&info, nullptr, &m_gap_queries));
		vk::PhysicalDeviceProperties properties {};
		m_graphics.physical_device.getProperties(&properties);
		m_tick_ns = properties.limits.timestampPeriod;
	}
	if (m_gap_frames < GapFrames) return;
	// The oldest pair, GapFrames ago; skipped when the GPU is not that far.
	std::array<uint64_t, 2> ticks {};
	const auto              query = static_cast<uint32_t>(m_gap_frames % GapFrames) * 2;
	if (m_graphics.device.getQueryPoolResults(m_gap_queries, query, 2, sizeof(ticks), ticks.data(),
	                                          sizeof(uint64_t), vk::QueryResultFlagBits::e64) !=
	        vk::Result::eSuccess ||
	    ticks[1] < ticks[0]) {
		return;
	}
	const double us = static_cast<double>(ticks[1] - ticks[0]) * m_tick_ns / 1000.0;
	m_gap_us        = m_gap_us == 0.0 ? us : m_gap_us * 0.95 + us * 0.05;
}

TemporalUpscaler::~TemporalUpscaler() {
	if (m_fsr4_loader.joinable()) m_fsr4_loader.join();
	auto& device = m_graphics.device;
	m_fsr4_npu.Close();
	m_fsr4.Destroy();
	device.destroyQueryPool(m_gap_queries, nullptr);
	device.destroyPipeline(m_copy_pipeline, nullptr);
	device.destroyPipeline(m_pipeline, nullptr);
	device.destroyPipelineLayout(m_layout, nullptr);
	device.destroyDescriptorSetLayout(m_set_layout, nullptr);
	device.destroySampler(m_linear, nullptr);
	device.destroySampler(m_nearest, nullptr);
}

Policy::Vec2 TemporalUpscaler::SceneJitter(const RenderDepthInfo& depth, bool indexed,
                                           uint32_t vertices, const RenderState& rendering,
                                           int frame) {
	const Policy::Size pass {rendering.guest_width, rendering.guest_height};
	if (!Policy::MovesWithJitter(static_cast<bool>(depth.image_id), indexed, vertices, pass, m_scene)) {
		return {};
	}
	if (pass == m_scene) {
		m_depth         = depth.image_id;
		m_depth_address = depth.desc.info.data.address;
		if (depth.depth_test_enable && depth.depth_write_enable) {
			if (depth.depth_compare_op == vk::CompareOp::eGreater ||
			    depth.depth_compare_op == vk::CompareOp::eGreaterOrEqual) {
				m_reversed = true;
			} else if (depth.depth_compare_op == vk::CompareOp::eLess ||
			           depth.depth_compare_op == vk::CompareOp::eLessOrEqual) {
				m_reversed = false;
			}
		}
	}
	if (frame - m_last_frame > MaxFrameGap || JitterStrength() == 0.0f) {
		return {};
	}
	m_moved           = true;
	const auto jitter = Policy::Jitter(m_count);
	return {jitter.x * static_cast<float>(rendering.width) / static_cast<float>(m_scene_host.width),
	        jitter.y * static_cast<float>(rendering.height) / static_cast<float>(m_scene_host.height)};
}

std::optional<TemporalUpscaler::Work>
TemporalUpscaler::Prepare(const PreparedBindings& pixel, const RenderState& rendering,
                          TextureCache& cache, CommandScheduler& scheduler, int frame) {
	if (pixel.runtime->program->shader_hash != Policy::UpscaleShader) {
		return std::nullopt;
	}
	const auto refuse = [&](const std::string& reason) -> std::optional<Work> {
		if (m_refused++ < 8) {
			const auto line = fmt::format("[gsr2] the game's own upscaling runs: {}", reason);
			Log::WriteToConsoleAndLog(line + "\n");
			Common::PerfStats::EmitLine(line);
		}
		m_last_frame = -1000;
		m_moved      = false;
		return std::nullopt;
	};
	const auto& targets = rendering.color_attachments;
	if (rendering.num_color_attachments != 2 || rendering.samples != 1 ||
	    rendering.depth_stencil_attachment.image_view != nullptr ||
	    targets[0].image_view == nullptr || targets[1].image_view == nullptr ||
	    targets[0].format != targets[1].format || m_graphics.max_push_descriptors < 4) {
		return refuse("unexpected targets");
	}
	if (pixel.images.size() != 3) {
		return refuse(fmt::format("{} images", pixel.images.size()));
	}
	// The shader reads one constant buffer; the recompiler may list it more than once.
	const Policy::Size target {rendering.guest_width, rendering.guest_height};
	Policy::Constants  constants;
	bool               found = false;
	std::string        seen  = "unexpected constants:";
	for (const auto& source: pixel.buffer_sources) {
		std::array<uint32_t, Policy::ConstantDwords> words {};
		if (source.address == 0 || source.size < sizeof(words)) {
			seen += fmt::format(" [size {}]", source.size);
			continue;
		}
		std::memcpy(words.data(), reinterpret_cast<const void*>(source.address), sizeof(words));
		constants = Policy::Decode(words);
		if (Policy::Plausible(constants, target)) {
			found = true;
			break;
		}
		seen += fmt::format(" [{:08x}]", fmt::join(words, " "));
	}
	if (!found) {
		return refuse(seen);
	}
	Work work;
	std::array<const Image*, 3> images {};
	for (size_t i = 0; i < images.size(); i++) {
		const auto& binding = pixel.images[i];
		images[i] = binding.image_id ? cache.m_slot_images.try_get(binding.image_id) : nullptr;
		if (images[i] == nullptr || binding.image_view == nullptr || binding.placeholder) {
			return refuse("an input image is missing");
		}
		work.images[i] = {nullptr, binding.image_view, binding.layout};
	}
	const auto scene = SizeOf(images[1]->info.extent);
	const auto input = SizeOf(images[1]->backing.extent);
	if (SizeOf(images[0]->info.extent) != scene || SizeOf(images[0]->backing.extent) != input) {
		return refuse("motion and colour differ in size");
	}

	// The depth of the scene, seen by SceneJitter. The first frame and unusual ones have none.
	bool  has_depth = false;
	auto* depth     = m_depth ? cache.m_slot_images.try_get(m_depth) : nullptr;
	if (depth != nullptr && scene == m_scene && depth->registered && depth->info.IsDepth() &&
	    depth->info.data.address == m_depth_address && SizeOf(depth->info.extent) == scene &&
	    SizeOf(depth->backing.extent) == input && depth->backing.samples == 1) {
		ImageViewInfo info {};
		info.format = depth->backing.format;
		info.aspect = vk::ImageAspectFlagBits::eDepth;
		const auto view = depth->FindView(info);
		if (view != nullptr) {
			depth->Transit(vk::ImageLayout::eDepthStencilReadOnlyOptimal,
			               vk::AccessFlagBits2::eShaderRead, {}, scheduler.Current().Handle());
			work.images[3] = {nullptr, view, vk::ImageLayout::eDepthStencilReadOnlyOptimal};
			work.depth     = depth;
			has_depth      = true;
		}
	}
	if (!has_depth) {
		work.images[3] = work.images[0]; // bound, not read
	}

	const Policy::Size output {rendering.width, rendering.height};
	const bool         reset = frame - m_last_frame > MaxFrameGap || input != m_scene_host ||
	                   output != m_output_host;
	Policy::Vec2 moved {};
	if (m_moved) {
		moved = Policy::Jitter(m_count);
	}
	work.push = Policy::MakePush(constants, input, output, moved, has_depth, m_reversed, reset);

	RunFsr4(work, constants, input, has_depth, reset, scheduler);

	if (reset || m_count % (work.fsr4 ? 128 : 1024) == 0) {
		const auto line = fmt::format(
		    "[{}] {}x{} -> {}x{} (guest {}x{} -> {}x{}) frame={} depth={}{} motion={} restart={} "
		    "game_jitter={:.6f},{:.6f} previous={:.6f},{:.6f} moved={:.3f},{:.3f} npu={}us gap={:.0f}us",
		    work.fsr4 ? "fsr4" : "gsr2", input.width, input.height, output.width, output.height,
		    scene.width, scene.height,
		    constants.output.width, constants.output.height, frame, has_depth ? "yes" : "no",
		    m_reversed ? "(reversed)" : "", constants.motion, constants.restart, constants.jitter.x,
		    constants.jitter.y, constants.previous.x, constants.previous.y, moved.x, moved.y,
		    m_fsr4_npu.LastMicroseconds(), m_gap_us);
		Log::WriteToConsoleAndLog(line + "\n");
		Common::PerfStats::EmitLine(line);
	}
	m_scene       = scene;
	m_scene_host  = input;
	m_output_host = output;
	m_last_frame  = frame;
	m_moved       = false;
	m_count++;
	return work;
}

void TemporalUpscaler::Record(const Work& work, const RenderState& rendering, CommandBuffer& buffer,
                              DynamicState& dynamic_state) {
	const auto format = rendering.color_attachments[0].format;
	if (m_pipeline == nullptr ) {
		CreatePipeline(format);
	}
	auto images = work.images;
	for (size_t i = 0; i < images.size(); i++) {
		images[i].sampler = i == 1 || i == 2 ? m_linear : m_nearest;
	}
	std::array<vk::WriteDescriptorSet, 4> writes {};
	for (uint32_t i = 0; i < writes.size(); i++) {
		writes[i].dstBinding      = i;
		writes[i].descriptorCount = 1;
		writes[i].descriptorType  = vk::DescriptorType::eCombinedImageSampler;
		writes[i].pImageInfo      = &images[i];
	}
	const auto command = buffer.PassHandle();
	if (work.depth != nullptr) {
		work.depth->pass_serial = buffer.PassSerial(); // later barriers stay behind this pass
	}
	buffer.StateShadow().BeginDraw(command, buffer.PassSerial(), m_layout, RecordShadow::Mask());
	buffer.BindGraphicsPipeline(work.fsr4 ? m_copy_pipeline : m_pipeline);
	command.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, m_layout, 0,
	                             static_cast<uint32_t>(writes.size()), writes.data());
	command.pushConstants(m_layout, vk::ShaderStageFlagBits::eFragment, 0, sizeof(work.push), &work.push);
	const vk::Viewport viewport {0.0f, 0.0f, static_cast<float>(rendering.width),
	                             static_cast<float>(rendering.height), 0.0f, 1.0f};
	const vk::Rect2D   scissor {{0, 0}, {rendering.width, rendering.height}};
	command.setViewport(0, 1, &viewport);
	command.setScissor(0, 1, &scissor);
	command.draw(3, 1, 0, 0);
	// This pipeline's static state replaced the values the guest's draws had set.
	dynamic_state.Invalidate();
}

void TemporalUpscaler::CreatePipeline(vk::Format format) {
	auto& device = m_graphics.device;
	if (m_layout == nullptr) {
		vk::SamplerCreateInfo sampler {};
		sampler.magFilter    = vk::Filter::eLinear;
		sampler.minFilter    = vk::Filter::eLinear;
		sampler.mipmapMode   = vk::SamplerMipmapMode::eNearest;
		sampler.addressModeU = vk::SamplerAddressMode::eClampToEdge;
		sampler.addressModeV = vk::SamplerAddressMode::eClampToEdge;
		sampler.addressModeW = vk::SamplerAddressMode::eClampToEdge;
		RequireVulkanSuccess(device.createSampler(&sampler, nullptr, &m_linear), "create GSR 2 sampler");
		sampler.magFilter = vk::Filter::eNearest;
		sampler.minFilter = vk::Filter::eNearest;
		RequireVulkanSuccess(device.createSampler(&sampler, nullptr, &m_nearest), "create GSR 2 sampler");

		std::array<vk::DescriptorSetLayoutBinding, 4> bindings {};
		for (uint32_t i = 0; i < bindings.size(); i++) {
			bindings[i] = {i, vk::DescriptorType::eCombinedImageSampler, 1,
			               vk::ShaderStageFlagBits::eFragment};
		}
		vk::DescriptorSetLayoutCreateInfo set_layout {};
		set_layout.flags        = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
		set_layout.bindingCount = static_cast<uint32_t>(bindings.size());
		set_layout.pBindings    = bindings.data();
		RequireVulkanSuccess(device.createDescriptorSetLayout(&set_layout, nullptr, &m_set_layout),
		                     "create GSR 2 descriptor layout");
		const vk::PushConstantRange  range {vk::ShaderStageFlagBits::eFragment, 0, sizeof(Policy::Push)};
		vk::PipelineLayoutCreateInfo layout {};
		layout.setLayoutCount         = 1;
		layout.pSetLayouts            = &m_set_layout;
		layout.pushConstantRangeCount = 1;
		layout.pPushConstantRanges    = &range;
		RequireVulkanSuccess(device.createPipelineLayout(&layout, nullptr, &m_layout),
		                     "create GSR 2 pipeline layout");
	}



	const auto vertex   = CompileSPV(GPU_BLIT_FS_TRIANGLE_SPV, device);
	const auto fragment = CompileSPV(PP_SGSR2_SPV, device);
	const auto copy     = CompileSPV(PP_FSR4_COPY_SPV, device);
	std::array<vk::PipelineShaderStageCreateInfo, 2> stages {};
	stages[0].stage  = vk::ShaderStageFlagBits::eVertex;
	stages[0].module = vertex;
	stages[0].pName  = "main";
	stages[1].stage  = vk::ShaderStageFlagBits::eFragment;
	stages[1].module = fragment;
	stages[1].pName  = "main";
	vk::PipelineVertexInputStateCreateInfo   vertex_input {};
	vk::PipelineInputAssemblyStateCreateInfo assembly {};
	assembly.topology = vk::PrimitiveTopology::eTriangleList;
	vk::PipelineViewportStateCreateInfo viewport {};
	viewport.viewportCount = 1;
	viewport.scissorCount  = 1;
	vk::PipelineRasterizationStateCreateInfo rasterization {};
	rasterization.lineWidth = 1.0f;
	vk::PipelineMultisampleStateCreateInfo multisample {};
	multisample.rasterizationSamples = vk::SampleCountFlagBits::e1;
	std::array<vk::PipelineColorBlendAttachmentState, 2> attachments {};
	for (auto& attachment: attachments) {
		attachment.colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
		                            vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA;
	}
	vk::PipelineColorBlendStateCreateInfo blend {};
	blend.attachmentCount = static_cast<uint32_t>(attachments.size());
	blend.pAttachments    = attachments.data();
	const std::array dynamic_states {vk::DynamicState::eViewport, vk::DynamicState::eScissor};
	vk::PipelineDynamicStateCreateInfo dynamic {};
	dynamic.dynamicStateCount = static_cast<uint32_t>(dynamic_states.size());
	dynamic.pDynamicStates    = dynamic_states.data();
	const std::array                formats {format, format};
	vk::PipelineRenderingCreateInfo rendering {};
	rendering.colorAttachmentCount    = static_cast<uint32_t>(formats.size());
	rendering.pColorAttachmentFormats = formats.data();
	vk::GraphicsPipelineCreateInfo create {};
	create.pNext               = &rendering;
	create.stageCount          = static_cast<uint32_t>(stages.size());
	create.pStages             = stages.data();
	create.pVertexInputState   = &vertex_input;
	create.pInputAssemblyState = &assembly;
	create.pViewportState      = &viewport;
	create.pRasterizationState = &rasterization;
	create.pMultisampleState   = &multisample;
	create.pColorBlendState    = &blend;
	create.pDynamicState       = &dynamic;
	create.layout              = m_layout;
	auto result = device.createGraphicsPipelines(nullptr, 1, &create, nullptr, &m_pipeline);
	if (result == vk::Result::eSuccess) {
		stages[1].module = copy;
		result           = device.createGraphicsPipelines(nullptr, 1, &create, nullptr, &m_copy_pipeline);
	}
	device.destroyShaderModule(copy, nullptr);
	device.destroyShaderModule(vertex, nullptr);
	device.destroyShaderModule(fragment, nullptr);
	RequireVulkanSuccess(result, "create GSR 2 pipeline");
	m_format = format;
}

} // namespace Libs::Graphics
