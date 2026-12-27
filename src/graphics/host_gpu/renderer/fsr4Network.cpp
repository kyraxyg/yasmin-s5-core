#include "graphics/host_gpu/renderer/fsr4Network.h"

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

constexpr vk::DeviceSize ScratchSize = 20736000; // largest tensor offset of the model plus its size

struct Groups {
	uint32_t x, y;
};
// Thread groups of passes 1 to 12 for 1920x1080, from AMD's provider (the path without WMMA).
constexpr std::array<Groups, 12> ModelGroups {{{15, 540}, {15, 540}, {8, 270}, {8, 270}, {8, 270},
                                               {4, 135}, {4, 135}, {4, 135}, {30, 17}, {8, 270},
                                               {8, 270}, {15, 540}}};

void Wait(vk::CommandBuffer command, vk::PipelineStageFlags from, vk::AccessFlags wrote,
          vk::PipelineStageFlags to, vk::AccessFlags reads) {
	vk::MemoryBarrier barrier {};
	barrier.srcAccessMask = wrote;
	barrier.dstAccessMask = reads;
	command.pipelineBarrier(from, to, {}, 1, &barrier, 0, nullptr, 0, nullptr);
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
	for (auto* buffer: {&m_scratch, &m_initializers, &m_weights, &m_constants}) Free(*buffer);
	for (auto& pipeline: m_model) {
		m_device.destroyPipeline(pipeline, nullptr);
		pipeline = nullptr;
	}
	m_device.destroyPipeline(m_pre, nullptr);
	m_device.destroyPipeline(m_post, nullptr);
	m_device.destroyPipelineLayout(m_edge_layout, nullptr);
	m_device.destroyPipelineLayout(m_model_layout, nullptr);
	m_device.destroyDescriptorSetLayout(m_edge_set, nullptr);
	m_device.destroyDescriptorSetLayout(m_model_set, nullptr);
	m_device.destroySampler(m_sampler, nullptr);
	m_pre = m_post = nullptr;
	m_edge_layout = m_model_layout = nullptr;
	m_edge_set = m_model_set = nullptr;
	m_sampler                = nullptr;
	m_device                 = nullptr;
	m_fresh                  = true;
}

std::string Fsr4Network::Create(vk::PhysicalDevice physical, vk::Device device,
                                std::span<const uint8_t> pack) {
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
	if (!make_pipeline("pre", "main", m_edge_layout, m_pre)) return "first pass";
	if (!make_pipeline("post", "main", m_edge_layout, m_post)) return "last pass";
	for (uint32_t i = 0; i < ModelPasses; i++) {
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
	    !MakeBuffer(ScratchSize, Usage::eStorageBuffer, Local, m_scratch) ||
	    !MakeBuffer(initializers.size(), Usage::eStorageBuffer, Mapped, m_initializers) ||
	    !MakeBuffer(weights.size(), Usage::eUniformBuffer, Mapped, m_weights) ||
	    !MakeBuffer(256, Usage::eUniformBuffer | Usage::eTransferDst, Local, m_constants)) {
		return "memory";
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
	using Stage  = vk::PipelineStageFlagBits;
	using Access = vk::AccessFlagBits;
	const auto stamp = [&](uint32_t index) {
		if (queries != nullptr) {
			command.writeTimestamp(Stage::eBottomOfPipe, queries, first_query + index);
		}
	};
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
	stamp(0);

	const auto general = [](const Texture& t) {
		return vk::DescriptorImageInfo {nullptr, t.view, vk::ImageLayout::eGeneral};
	};
	const auto whole = [](const Buffer& b) { return vk::DescriptorBufferInfo {b.buffer, 0, b.size}; };
	const auto scratch = whole(m_scratch);
	const auto next    = [&] {
		Wait(command, Stage::eComputeShader, Access::eShaderWrite, Stage::eComputeShader,
		     Access::eShaderRead | Access::eShaderWrite);
	};

	const std::array buffers {whole(m_constants), whole(m_weights), scratch};
	const std::array views {general(m_history),     input.motion,       input.depth,
	                        input.color,            general(m_recurrent), general(m_reprojected),
	                        general(m_history),     general(m_output),  general(m_reprojected),
	                        general(m_recurrent),   vk::DescriptorImageInfo {m_sampler}};
	constexpr std::array<uint32_t, 11> view_bindings {
	    History,    Motion, Depth,        Color,        Recurrent,    Reprojected,
	    HistoryOut, Output, ReprojectOut, RecurrentOut, LinearSampler};
	std::vector<vk::WriteDescriptorSet> writes;
	const auto write_buffer = [&](uint32_t binding, vk::DescriptorType type,
	                              const vk::DescriptorBufferInfo& info) {
		vk::WriteDescriptorSet write {};
		write.dstBinding      = binding;
		write.descriptorCount = 1;
		write.descriptorType  = type;
		write.pBufferInfo     = &info;
		writes.push_back(write);
	};
	write_buffer(Constants, vk::DescriptorType::eUniformBuffer, buffers[0]);
	write_buffer(Weights, vk::DescriptorType::eUniformBuffer, buffers[1]);
	write_buffer(EdgeScratch, vk::DescriptorType::eStorageBuffer, buffers[2]);
	for (size_t i = 0; i < views.size(); i++) {
		vk::WriteDescriptorSet write {};
		write.dstBinding      = view_bindings[i];
		write.descriptorCount = 1;
		write.descriptorType  = i < 6    ? vk::DescriptorType::eSampledImage
		                        : i < 10 ? vk::DescriptorType::eStorageImage
		                                 : vk::DescriptorType::eSampler;
		write.pImageInfo      = &views[i];
		writes.push_back(write);
	}
	const auto edge_count = static_cast<uint32_t>(writes.size());
	const auto initial    = whole(m_initializers);
	write_buffer(ModelWeights, vk::DescriptorType::eStorageBuffer, initial);
	write_buffer(ModelScratch, vk::DescriptorType::eStorageBuffer, scratch);

	constexpr auto compute = vk::PipelineBindPoint::eCompute;
	command.pushDescriptorSetKHR(compute, m_edge_layout, 0, edge_count, writes.data());
	command.bindPipeline(compute, m_pre);
	command.dispatch(Width / 16, (Height + 15) / 16, 1);
	next();
	stamp(1);

	command.pushDescriptorSetKHR(compute, m_model_layout, 0, 2, writes.data() + edge_count);
	for (uint32_t i = 0; i < ModelPasses; i++) {
		command.bindPipeline(compute, m_model[i]);
		command.dispatch(ModelGroups[i].x, ModelGroups[i].y, 1);
		next();
	}
	stamp(2);

	command.pushDescriptorSetKHR(compute, m_edge_layout, 0, edge_count, writes.data());
	command.bindPipeline(compute, m_post);
	command.dispatch(Width / 16, (Height + 15) / 16, 1);
	Wait(command, Stage::eComputeShader, Access::eShaderWrite,
	     Stage::eComputeShader | Stage::eFragmentShader | Stage::eTransfer,
	     Access::eShaderRead | Access::eTransferRead);
	stamp(3);
}

} // namespace Libs::Graphics
