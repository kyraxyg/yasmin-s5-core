#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FSR4NETWORK_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FSR4NETWORK_H_

// The Vulkan-Hpp settings of vulkanCommon.h, which this class must not need.
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#ifndef VULKAN_HPP_DISPATCH_LOADER_DYNAMIC
#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
#endif
#ifndef VULKAN_HPP_ENABLE_DYNAMIC_LOADER_TOOL
#define VULKAN_HPP_ENABLE_DYNAMIC_LOADER_TOOL 1
#endif
#ifndef VULKAN_HPP_NO_CONSTRUCTORS
#define VULKAN_HPP_NO_CONSTRUCTORS
#endif
#ifndef VULKAN_HPP_NO_EXCEPTIONS
#define VULKAN_HPP_NO_EXCEPTIONS
#endif

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vulkan/vulkan.hpp>

namespace Libs::Graphics {

// AMD FSR 4.0.2 (MIT), INT8 model, 1920x1080 output, on any Vulkan 1.3 device with shaderFloat16,
// shaderInt8 and shaderIntegerDotProduct. Only needs Vulkan, so a test can run it alone.
//
// The shaders and weights come from one pack file: "YSFSR4P1", count, 0, then per entry a
// 16-byte name, offset and size. Entries: pre, p1..p12, post (SPIR-V), init, weights.
class Fsr4Network {
public:
	static constexpr uint32_t Width  = 1920;
	static constexpr uint32_t Height = 1080;

	struct Input {
		vk::DescriptorImageInfo color; // linear, the layout the image is in
		vk::DescriptorImageInfo depth;
		vk::DescriptorImageInfo motion;
		uint32_t                width  = 0;
		uint32_t                height = 0;
		float                   jitter[2] {};      // input pixels; content is moved by this much
		float                   motion_scale[2] {}; // history uv = uv + motion * scale - bias
		float                   motion_bias[2] {};
		float                   exposure = 1.0f;
		bool                    reset    = false;
	};

	Fsr4Network() = default;
	~Fsr4Network() { Destroy(); }
	Fsr4Network(const Fsr4Network&)            = delete;
	Fsr4Network& operator=(const Fsr4Network&) = delete;

	// Empty on success, else what failed.
	[[nodiscard]] std::string Create(vk::PhysicalDevice physical, vk::Device device,
	                                 std::span<const uint8_t> pack);
	void                      Destroy();

	// Records the whole upscale outside a render pass. The output is then readable by fragment
	// and compute shaders and by transfers in the general layout. With `queries`, writes 4
	// timestamps from `first_query`: start, after the first pass, after the network, end.
	void Record(vk::CommandBuffer command, const Input& input, vk::QueryPool queries = nullptr,
	            uint32_t first_query = 0);

	[[nodiscard]] vk::ImageView OutputView() const { return m_output.view; }
	[[nodiscard]] vk::Image     OutputImage() const { return m_output.image; }

private:
	struct Texture {
		vk::Image        image;
		vk::ImageView    view;
		vk::DeviceMemory memory;
	};
	struct Buffer {
		vk::Buffer       buffer;
		vk::DeviceMemory memory;
		vk::DeviceSize   size = 0;
	};
	static constexpr uint32_t ModelPasses = 12;

	bool Allocate(const vk::MemoryRequirements& need, vk::MemoryPropertyFlags flags,
	              vk::DeviceMemory& memory);
	bool MakeTexture(vk::Format format, Texture& texture);
	bool MakeBuffer(vk::DeviceSize size, vk::BufferUsageFlags usage, vk::MemoryPropertyFlags flags,
	                Buffer& buffer);
	void Free(Texture& texture);
	void Free(Buffer& buffer);

	vk::PhysicalDeviceMemoryProperties m_memory {};
	vk::Device                         m_device;
	vk::Sampler                        m_sampler;
	vk::DescriptorSetLayout            m_edge_set;  // first and last pass
	vk::DescriptorSetLayout            m_model_set; // passes 1 to 12
	vk::PipelineLayout                 m_edge_layout;
	vk::PipelineLayout                 m_model_layout;
	vk::Pipeline                       m_pre;
	vk::Pipeline                       m_post;
	std::array<vk::Pipeline, ModelPasses> m_model {};
	Texture                            m_history;
	Texture                            m_reprojected;
	Texture                            m_recurrent;
	Texture                            m_output;
	Buffer                             m_scratch;
	Buffer                             m_initializers;
	Buffer                             m_weights;
	Buffer                             m_constants;
	bool                               m_fresh = true; // images have no layout yet
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FSR4NETWORK_H_
