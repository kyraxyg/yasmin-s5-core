#include "graphics/host_gpu/renderer/fsr4Network.h"

#include <algorithm>
#if defined(__ANDROID__) || defined(__linux__)
#include <unistd.h>
#endif
#include <cstring>
#include <map>
#include <string_view>
#include <vector>

namespace Libs::Graphics {

namespace {

// Bindings the shaders were compiled with: t + 20, u + 50, s + 90.
enum Binding : uint32_t {
	Constants     = 0,
	Weights       = 1,
	History       = 20,
	Motion        = 21,
	ModelWeights  = 21,
	Depth         = 22,
	Color         = 23,
	Recurrent     = 24,
	Reprojected   = 29,
	HistoryOut    = 51,
	ModelScratch  = 51,
	Output        = 52,
	ReprojectOut  = 53,
	RecurrentOut  = 56,
	EdgeScratch   = 61,
	LinearSampler = 90,
};

struct ShaderConstants { // MLSR_Optimized_Constants
	float    inv_size[2];
	float    scale[2];
	float    inv_scale[2];
	float    jitter[2];
	float    motion_scale[2];
	float    texture_size[2];
	float    max_render_size[2];
	float    motion_bias[2];
	uint32_t width;
	uint32_t height;
	uint32_t reset;
	uint32_t input_width;
	uint32_t input_height;
	float    pre_exposure;
	float    previous_pre_exposure;
	uint32_t sharpen;
	float    sharpness;
	float    exposure; // AMD's padding, read by the changed LoadExposureValue
};
static_assert(sizeof(ShaderConstants) == 104);

struct Groups {
	uint32_t x, y;
};
// Thread groups of passes 1 to 12 for 1920x1080, from AMD's provider (the path without WMMA).
constexpr std::array<Groups, 12> ModelGroups {{{15, 540}, {15, 540}, {8, 270}, {8, 270}, {8, 270},
                                               {4, 135}, {4, 135}, {4, 135}, {30, 17}, {8, 270},
                                               {8, 270}, {15, 540}}};

vk::DescriptorBufferInfo Whole(vk::Buffer buffer) { return {buffer, 0, VK_WHOLE_SIZE}; }

void Wait(vk::CommandBuffer command, vk::PipelineStageFlags from, vk::AccessFlags wrote,
          vk::PipelineStageFlags to, vk::AccessFlags reads) {
	vk::MemoryBarrier barrier {};
	barrier.srcAccessMask = wrote;
	barrier.dstAccessMask = reads;
	command.pipelineBarrier(from, to, {}, 1, &barrier, 0, nullptr, 0, nullptr);
}

// Between two passes.
void Next(vk::CommandBuffer command) {
	Wait(command, vk::PipelineStageFlagBits::eComputeShader, vk::AccessFlagBits::eShaderWrite,
	     vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eTransfer,
	     vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite |
	         vk::AccessFlagBits::eTransferRead);
}

} // namespace

bool Fsr4Network::Allocate(const vk::MemoryRequirements& need, vk::MemoryPropertyFlags flags,
                           vk::DeviceMemory& memory) {
	for (uint32_t i = 0; i < m_memory.memoryTypeCount; i++) {
		if ((need.memoryTypeBits & (1u << i)) == 0 ||
		    (m_memory.memoryTypes[i].propertyFlags & flags) != flags) {
			continue;
		}
		vk::MemoryAllocateInfo info {};
		info.allocationSize  = need.size;
		info.memoryTypeIndex = i;
		if (m_device.allocateMemory(&info, nullptr, &memory) == vk::Result::eSuccess) return true;
	}
	return false;
}

bool Fsr4Network::MakeTexture(vk::Format format, Texture& texture) {
	vk::ImageCreateInfo info {};
	info.imageType   = vk::ImageType::e2D;
	info.format      = format;
	info.extent      = vk::Extent3D {Width, Height, 1};
	info.mipLevels   = 1;
	info.arrayLayers = 1;
	info.samples     = vk::SampleCountFlagBits::e1;
	info.usage       = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage |
	             vk::ImageUsageFlagBits::eTransferSrc;
	if (m_device.createImage(&info, nullptr, &texture.image) != vk::Result::eSuccess) return false;
	vk::MemoryRequirements need {};
	m_device.getImageMemoryRequirements(texture.image, &need);
	if (!Allocate(need, vk::MemoryPropertyFlagBits::eDeviceLocal, texture.memory) ||
	    m_device.bindImageMemory(texture.image, texture.memory, 0) != vk::Result::eSuccess) {
		return false;
	}
	vk::ImageViewCreateInfo view {};
	view.image            = texture.image;
	view.viewType         = vk::ImageViewType::e2D;
	view.format           = format;
	view.subresourceRange = vk::ImageSubresourceRange {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	return m_device.createImageView(&view, nullptr, &texture.view) == vk::Result::eSuccess;
}

bool Fsr4Network::MakeBuffer(vk::DeviceSize size, vk::BufferUsageFlags usage,
                             vk::MemoryPropertyFlags flags, Buffer& buffer) {
	vk::BufferCreateInfo info {};
	info.size  = size;
	info.usage = usage;
	if (m_device.createBuffer(&info, nullptr, &buffer.buffer) != vk::Result::eSuccess) return false;
	vk::MemoryRequirements need {};
	m_device.getBufferMemoryRequirements(buffer.buffer, &need);
	buffer.size = size;
	return Allocate(need, flags, buffer.memory) &&
	       m_device.bindBufferMemory(buffer.buffer, buffer.memory, 0) == vk::Result::eSuccess;
}

bool Fsr4Network::Import(const Outside::Memory& memory, Buffer& buffer) {
#if defined(__ANDROID__) || defined(__linux__)
	constexpr auto Type = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT;
	if (memory.fd < 0 || memory.offset + NetworkSize > memory.size || memory.offset % 256 != 0 ||
	    VULKAN_HPP_DEFAULT_DISPATCHER.vkGetMemoryFdPropertiesKHR == nullptr) {
		return false;
	}
	vk::ExternalMemoryBufferCreateInfo external {};
	external.handleTypes = Type;
	vk::BufferCreateInfo info {};
	info.pNext = &external;
	info.size  = memory.size;
	info.usage = vk::BufferUsageFlagBits::eStorageBuffer;
	if (m_device.createBuffer(&info, nullptr, &buffer.buffer) != vk::Result::eSuccess) return false;
	buffer.size = memory.size;
	vk::MemoryRequirements need {};
	m_device.getBufferMemoryRequirements(buffer.buffer, &need);
	vk::MemoryFdPropertiesKHR properties {};
	if (m_device.getMemoryFdPropertiesKHR(Type, memory.fd, &properties) != vk::Result::eSuccess) return false;
	const uint32_t types = need.memoryTypeBits & properties.memoryTypeBits;
	for (uint32_t i = 0; i < m_memory.memoryTypeCount; i++) {
		if ((types & (1u << i)) == 0) continue;
		vk::ImportMemoryFdInfoKHR import {};
		import.handleType = Type;
		import.fd         = dup(memory.fd); // the driver's after a success
		vk::MemoryAllocateInfo allocate {};
		allocate.pNext           = &import;
		allocate.allocationSize  = memory.size;
		allocate.memoryTypeIndex = i;
		if (import.fd < 0) return false;
		if (m_device.allocateMemory(&allocate, nullptr, &buffer.memory) == vk::Result::eSuccess) {
			return m_device.bindBufferMemory(buffer.buffer, buffer.memory, 0) == vk::Result::eSuccess;
		}
		close(import.fd);
	}
#else
	static_cast<void>(memory);
	static_cast<void>(buffer);
#endif
	return false;
}

void Fsr4Network::Free(Texture& texture) {
	m_device.destroyImageView(texture.view, nullptr);
	m_device.destroyImage(texture.image, nullptr);
	m_device.freeMemory(texture.memory, nullptr);
	texture = {};
}

void Fsr4Network::Free(Buffer& buffer) {
	m_device.destroyBuffer(buffer.buffer, nullptr);
	m_device.freeMemory(buffer.memory, nullptr);
	buffer = {};
}

void Fsr4Network::Destroy() {
	if (m_device == nullptr) return;
	for (auto* texture: {&m_history, &m_reprojected, &m_recurrent, &m_output}) Free(*texture);
	for (auto* buffer: {&m_scratch, &m_initializers, &m_weights, &m_constants, &m_outside_in, &m_outside_out}) Free(*buffer);
	for (auto& pipeline: m_model) {
		m_device.destroyPipeline(pipeline, nullptr);
		pipeline = nullptr;
	}
	m_device.destroyPipeline(m_pre, nullptr);
	m_device.destroyPipeline(m_pre_fwd, nullptr);
	m_device.destroyPipeline(m_post, nullptr);
	m_device.destroyPipelineLayout(m_edge_layout, nullptr);
	m_device.destroyPipelineLayout(m_model_layout, nullptr);
	m_device.destroyDescriptorSetLayout(m_edge_set, nullptr);
	m_device.destroyDescriptorSetLayout(m_model_set, nullptr);
	m_device.destroySampler(m_sampler, nullptr);
	m_pre = m_pre_fwd = m_post = nullptr;
	m_edge_layout = m_model_layout = nullptr;
	m_edge_set = m_model_set = nullptr;
	m_sampler                = nullptr;
	m_shared                 = nullptr;
	m_outside                = false;
	m_device                 = nullptr;
	m_fresh                  = true;
}

std::string Fsr4Network::Create(vk::PhysicalDevice physical, vk::Device device,
                                std::span<const uint8_t> pack, const Outside* outside) {
	const auto word = [&](size_t offset) {
		uint32_t value = 0;
		std::memcpy(&value, pack.data() + offset, sizeof(value));
		return value;
	};
	if (pack.size() < 16 || std::memcmp(pack.data(), "YSFSR4P1", 8) != 0) return "not a pack file";
	const size_t count = word(8);
	if (count > 64 || pack.size() < 16 + count * 24) return "damaged pack file";
	std::map<std::string, std::span<const uint8_t>, std::less<>> entries;
	for (size_t i = 0; i < count; i++) {
		const size_t at     = 16 + i * 24;
		const auto*  name   = reinterpret_cast<const char*>(pack.data() + at);
		const size_t offset = word(at + 16);
		const size_t size   = word(at + 20);
		if (offset > pack.size() || size > pack.size() - offset || size == 0 || size % 4 != 0) {
			return "damaged pack file";
		}
		entries[std::string(name, strnlen(name, 16))] = pack.subspan(offset, size);
	}
	const auto find = [&](std::string_view name) {
		const auto it = entries.find(name);
		return it == entries.end() ? std::span<const uint8_t> {} : it->second;
	};
	const auto initializers = find("init");
	const auto weights      = find("weights");
	if (initializers.empty() || weights.size() != 1024) return "the pack has no weights";

	m_device = device;
	physical.getMemoryProperties(&m_memory);

	vk::SamplerCreateInfo sampler {};
	sampler.magFilter    = vk::Filter::eLinear;
	sampler.minFilter    = vk::Filter::eLinear;
	sampler.addressModeU = vk::SamplerAddressMode::eClampToEdge;
	sampler.addressModeV = vk::SamplerAddressMode::eClampToEdge;
	sampler.addressModeW = vk::SamplerAddressMode::eClampToEdge;
	if (m_device.createSampler(&sampler, nullptr, &m_sampler) != vk::Result::eSuccess) {
		return "sampler";
	}

	const auto make_layout = [&](std::span<const std::pair<uint32_t, vk::DescriptorType>> list,
	                             vk::DescriptorSetLayout& set, vk::PipelineLayout& layout) {
		std::vector<vk::DescriptorSetLayoutBinding> bindings;
		for (const auto& [binding, type]: list) {
			vk::DescriptorSetLayoutBinding item {};
			item.binding         = binding;
			item.descriptorType  = type;
			item.descriptorCount = 1;
			item.stageFlags      = vk::ShaderStageFlagBits::eCompute;
			bindings.push_back(item);
		}
		vk::DescriptorSetLayoutCreateInfo info {};
		info.flags        = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
		info.bindingCount = static_cast<uint32_t>(bindings.size());
		info.pBindings    = bindings.data();
		if (m_device.createDescriptorSetLayout(&info, nullptr, &set) != vk::Result::eSuccess) return false;
		vk::PipelineLayoutCreateInfo create {};
		create.setLayoutCount = 1;
		create.pSetLayouts    = &set;
		return m_device.createPipelineLayout(&create, nullptr, &layout) == vk::Result::eSuccess;
	};
	using Type = vk::DescriptorType;
	const std::array<std::pair<uint32_t, Type>, 14> edge {{
	    {Constants, Type::eUniformBuffer},   {Weights, Type::eUniformBuffer},
	    {History, Type::eSampledImage},      {Motion, Type::eSampledImage},
	    {Depth, Type::eSampledImage},        {Color, Type::eSampledImage},
	    {Recurrent, Type::eSampledImage},    {Reprojected, Type::eSampledImage},
	    {HistoryOut, Type::eStorageImage},   {Output, Type::eStorageImage},
	    {ReprojectOut, Type::eStorageImage}, {RecurrentOut, Type::eStorageImage},
	    {EdgeScratch, Type::eStorageBuffer}, {LinearSampler, Type::eSampler},
	}};
	const std::array<std::pair<uint32_t, Type>, 2> model {
	    {{ModelWeights, Type::eStorageBuffer}, {ModelScratch, Type::eStorageBuffer}}};
	if (!make_layout(edge, m_edge_set, m_edge_layout) ||
	    !make_layout(model, m_model_set, m_model_layout)) {
		return "descriptor layouts";
	}

	const auto make_pipeline = [&](const std::string& name, const char* entry,
	                               vk::PipelineLayout layout, vk::Pipeline& pipeline) {
		const auto code = find(name);
		if (code.empty()) return false;
		std::vector<uint32_t> words(code.size() / 4); // the pack may be unaligned in memory
		std::memcpy(words.data(), code.data(), code.size());
		while (!words.empty() && words.back() == 0) words.pop_back(); // the pack's padding
		vk::ShaderModuleCreateInfo info {};
		info.codeSize = words.size() * 4;
		info.pCode    = words.data();
		vk::ShaderModule module;
		if (m_device.createShaderModule(&info, nullptr, &module) != vk::Result::eSuccess) return false;
		vk::ComputePipelineCreateInfo create {};
		create.stage.stage  = vk::ShaderStageFlagBits::eCompute;
		create.stage.module = module;
		create.stage.pName  = entry;
		create.layout       = layout;
		const auto result = m_device.createComputePipelines(nullptr, 1, &create, nullptr, &pipeline);
		m_device.destroyShaderModule(module, nullptr);
		return result == vk::Result::eSuccess;
	};
	if (!make_pipeline("pre", "main", m_edge_layout, m_pre) ||
	    !make_pipeline("pre_fwd", "main", m_edge_layout, m_pre_fwd)) {
		return "first pass";
	}
	if (!make_pipeline("post", "main", m_edge_layout, m_post)) return "last pass";
	for (uint32_t i = 0; i < ModelPasses && outside == nullptr; i++) {
		const auto number = std::to_string(i + 1);
		if (!make_pipeline("p" + number, ("fsr4_model_v07_i8_pass" + number).c_str(), m_model_layout,
		                   m_model[i])) {
			return "model pass " + number;
		}
	}

	using Usage               = vk::BufferUsageFlagBits;
	constexpr auto Local      = vk::MemoryPropertyFlagBits::eDeviceLocal;
	const auto     Mapped     = vk::MemoryPropertyFlagBits::eHostVisible |
	                    vk::MemoryPropertyFlagBits::eHostCoherent;
	if (!MakeTexture(vk::Format::eR16G16B16A16Sfloat, m_history) ||
	    !MakeTexture(vk::Format::eR16G16B16A16Sfloat, m_reprojected) ||
	    !MakeTexture(vk::Format::eR8G8B8A8Unorm, m_recurrent) ||
	    !MakeTexture(vk::Format::eR16G16B16A16Sfloat, m_output) ||
	    !MakeBuffer(initializers.size(), Usage::eStorageBuffer, Mapped, m_initializers) ||
	    !MakeBuffer(weights.size(), Usage::eUniformBuffer, Mapped, m_weights) ||
	    !MakeBuffer(256, Usage::eUniformBuffer | Usage::eTransferDst, Local, m_constants)) {
		return "memory";
	}
	m_outside = outside != nullptr;
	if (m_outside && Import(outside->input, m_outside_in) && Import(outside->output, m_outside_out)) {
		m_first_target = {m_outside_in.buffer, outside->input.offset, NetworkSize};
		m_last_source  = {m_outside_out.buffer, outside->output.offset, NetworkSize};
	} else {
		if (!MakeBuffer(ScratchSize, Usage::eStorageBuffer | Usage::eTransferSrc | Usage::eTransferDst,
		                m_outside ? Mapped | vk::MemoryPropertyFlagBits::eHostCached : Local, m_scratch)) {
			return "memory";
		}
		m_first_target = Whole(m_scratch.buffer);
		m_last_source  = {m_scratch.buffer, m_outside ? NetworkSize : 0, VK_WHOLE_SIZE};
	}
	if (m_outside && m_scratch.buffer) {
		void* bytes = nullptr;
		if (m_device.mapMemory(m_scratch.memory, 0, VK_WHOLE_SIZE, {}, &bytes) != vk::Result::eSuccess) {
			return "mapping memory";
		}
		m_shared = static_cast<int8_t*>(bytes);
	}
	const auto fill = [&](Buffer& buffer, std::span<const uint8_t> data) {
		void* bytes = nullptr;
		if (m_device.mapMemory(buffer.memory, 0, VK_WHOLE_SIZE, {}, &bytes) != vk::Result::eSuccess) return false;
		std::memcpy(bytes, data.data(), data.size());
		m_device.unmapMemory(buffer.memory);
		return true;
	};
	return fill(m_initializers, initializers) && fill(m_weights, weights) ? "" : "mapping memory";
}

void Fsr4Network::Record(vk::CommandBuffer command, const Input& input, vk::QueryPool queries,
                         uint32_t first_query) {
	const auto stamp = [&](uint32_t index) {
		if (queries != nullptr) {
			command.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, queries, first_query + index);
		}
	};
	stamp(0);
	RecordFirst(command, input);
	stamp(1);
	RecordNetwork(command);
	stamp(2);
	RecordLast(command, input);
	stamp(3);
}

void Fsr4Network::RecordFirst(vk::CommandBuffer command, const Input& input) {
	using Stage  = vk::PipelineStageFlagBits;
	using Access = vk::AccessFlagBits;
	ShaderConstants c {};
	c.inv_size[0]           = 1.0f / Width;
	c.inv_size[1]           = 1.0f / Height;
	c.scale[0]              = static_cast<float>(Width) / static_cast<float>(input.width);
	c.scale[1]              = static_cast<float>(Height) / static_cast<float>(input.height);
	c.inv_scale[0]          = 1.0f / c.scale[0];
	c.inv_scale[1]          = 1.0f / c.scale[1];
	c.texture_size[0]       = Width;
	c.texture_size[1]       = Height;
	c.max_render_size[0]    = static_cast<float>(input.width);
	c.max_render_size[1]    = static_cast<float>(input.height);
	for (int i = 0; i < 2; i++) {
		c.jitter[i]       = input.jitter[i];
		c.motion_scale[i] = input.motion_scale[i];
		c.motion_bias[i]  = input.motion_bias[i];
	}
	c.width                 = Width;
	c.height                = Height;
	c.reset                 = input.reset || m_fresh ? 1 : 0;
	c.input_width           = input.width;
	c.input_height          = input.height;
	c.pre_exposure          = 1.0f;
	c.previous_pre_exposure = 1.0f;
	c.exposure              = input.exposure;

	// Earlier users of the constants and of our images are finished; new images get their layout.
	std::array<vk::ImageMemoryBarrier, 4> images {};
	const std::array textures {&m_history, &m_reprojected, &m_recurrent, &m_output};
	for (size_t i = 0; i < images.size(); i++) {
		images[i].oldLayout           = vk::ImageLayout::eUndefined;
		images[i].newLayout           = vk::ImageLayout::eGeneral;
		images[i].dstAccessMask       = Access::eShaderRead | Access::eShaderWrite;
		images[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		images[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		images[i].image               = textures[i]->image;
		images[i].subresourceRange =
		    vk::ImageSubresourceRange {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	}
	vk::MemoryBarrier before {};
	before.srcAccessMask = Access::eShaderWrite;
	before.dstAccessMask = Access::eShaderRead | Access::eShaderWrite | Access::eTransferWrite;
	command.pipelineBarrier(Stage::eComputeShader | Stage::eFragmentShader | Stage::eTransfer,
	                        Stage::eComputeShader | Stage::eTransfer, {}, 1, &before, 0, nullptr,
	                        m_fresh ? static_cast<uint32_t>(images.size()) : 0u, images.data());
	m_fresh = false;
	command.updateBuffer(m_constants.buffer, 0, sizeof(c), &c);
	Wait(command, Stage::eTransfer, Access::eTransferWrite, Stage::eComputeShader, Access::eUniformRead);
	BindEdge(command, input, m_first_target);
	command.bindPipeline(vk::PipelineBindPoint::eCompute, input.reversed ? m_pre : m_pre_fwd);
	command.dispatch(Width / 16, (Height + 15) / 16, 1);
	Next(command);
	if (m_outside) {
		Wait(command, Stage::eComputeShader, Access::eShaderWrite, Stage::eHost, Access::eHostRead);
	}
}

void Fsr4Network::RecordNetwork(vk::CommandBuffer command, uint32_t passes) {
	const std::array buffers {Whole(m_initializers.buffer), Whole(m_scratch.buffer)};
	std::array<vk::WriteDescriptorSet, 2> writes {};
	for (size_t i = 0; i < writes.size(); i++) {
		writes[i].dstBinding      = i == 0 ? ModelWeights : ModelScratch;
		writes[i].descriptorCount = 1;
		writes[i].descriptorType  = vk::DescriptorType::eStorageBuffer;
		writes[i].pBufferInfo     = &buffers[i];
	}
	command.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, m_model_layout, 0,
	                             static_cast<uint32_t>(writes.size()), writes.data());
	for (uint32_t i = 0; i < std::min(passes, ModelPasses); i++) {
		command.bindPipeline(vk::PipelineBindPoint::eCompute, m_model[i]);
		command.dispatch(ModelGroups[i].x, ModelGroups[i].y, 1);
		Next(command);
	}
}

void Fsr4Network::RecordLast(vk::CommandBuffer command, const Input& input) {
	if (m_outside) {
		Wait(command, vk::PipelineStageFlagBits::eHost, vk::AccessFlagBits::eHostWrite,
		     vk::PipelineStageFlagBits::eComputeShader, vk::AccessFlagBits::eShaderRead);
	}
	BindEdge(command, input, m_last_source);
	command.bindPipeline(vk::PipelineBindPoint::eCompute, m_post);
	command.dispatch(Width / 16, (Height + 15) / 16, 1);
	Wait(command, vk::PipelineStageFlagBits::eComputeShader, vk::AccessFlagBits::eShaderWrite,
	     vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eFragmentShader |
	         vk::PipelineStageFlagBits::eTransfer,
	     vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eTransferRead);
}

void Fsr4Network::BindEdge(vk::CommandBuffer command, const Input& input,
                           const vk::DescriptorBufferInfo& scratch) {
	const auto general = [](const Texture& t) {
		return vk::DescriptorImageInfo {nullptr, t.view, vk::ImageLayout::eGeneral};
	};
	struct ImageBinding {
		uint32_t                binding;
		vk::DescriptorType      type;
		vk::DescriptorImageInfo info;
	};
	struct BufferBinding {
		uint32_t                 binding;
		vk::DescriptorType       type;
		vk::DescriptorBufferInfo info;
	};
	using Type = vk::DescriptorType;
	const std::array<ImageBinding, 11> images {{
	    {History, Type::eSampledImage, general(m_history)},
	    {Motion, Type::eSampledImage, input.motion},
	    {Depth, Type::eSampledImage, input.depth},
	    {Color, Type::eSampledImage, input.color},
	    {Recurrent, Type::eSampledImage, general(m_recurrent)},
	    {Reprojected, Type::eSampledImage, general(m_reprojected)},
	    {HistoryOut, Type::eStorageImage, general(m_history)},
	    {Output, Type::eStorageImage, general(m_output)},
	    {ReprojectOut, Type::eStorageImage, general(m_reprojected)},
	    {RecurrentOut, Type::eStorageImage, general(m_recurrent)},
	    {LinearSampler, Type::eSampler, vk::DescriptorImageInfo {m_sampler}},
	}};
	const std::array<BufferBinding, 3> buffers {{
	    {Constants, Type::eUniformBuffer, Whole(m_constants.buffer)},
	    {Weights, Type::eUniformBuffer, Whole(m_weights.buffer)},
	    {EdgeScratch, Type::eStorageBuffer, scratch},
	}};
	std::array<vk::WriteDescriptorSet, images.size() + buffers.size()> writes {};
	for (size_t i = 0; i < writes.size(); i++) {
		auto& write           = writes[i];
		write.descriptorCount = 1;
		if (i < images.size()) {
			write.dstBinding     = images[i].binding;
			write.descriptorType = images[i].type;
			write.pImageInfo     = &images[i].info;
		} else {
			const auto& buffer   = buffers[i - images.size()];
			write.dstBinding     = buffer.binding;
			write.descriptorType = buffer.type;
			write.pBufferInfo    = &buffer.info;
		}
	}
	command.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, m_edge_layout, 0,
	                             static_cast<uint32_t>(writes.size()), writes.data());
}

} // namespace Libs::Graphics
