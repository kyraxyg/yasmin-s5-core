// Runs Fsr4Network alone on a device's GPU: a synthetic scene of thin lines, rings and glyph-like
// blocks is point-sampled with jitter at the input size, as a game does, and the 1080p result is
// compared with the supersampled truth and with bilinear upscaling of the last frame.
//
//   fsr4_network_test <pack> <input width> <input height> [frames] [pan px/frame] [out prefix]
//
// Exit code 0 when FSR 4 beats bilinear by at least 1 dB and the output has no NaN. DRIVER=<path>
// loads that Vulkan HAL driver (Turnip) instead of the system's.
#include "graphics/host_gpu/renderer/fsr4Network.h"
#include "graphics/host_gpu/renderer/fsr4Npu.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <iterator>
#include <thread>
#include <vector>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

using Libs::Graphics::Fsr4Network;

namespace {

[[noreturn]] void Fail(const char* what) {
	std::printf("HATA: %s\n", what);
	std::exit(2);
}
void Check(vk::Result result, const char* what) {
	if (result != vk::Result::eSuccess) Fail(what);
}

struct HwModule { // hardware/hardware.h
	uint32_t    tag;
	uint16_t    api, hal;
	const char *id, *name, *author;
	struct Methods {
		int (*open)(const HwModule*, const char*, void**);
	}* methods;
};
struct HwVulkanDevice { // hardware/hwvulkan.h
	uint32_t              tag, version;
	HwModule*             module;
	uint64_t              reserved[12];
	int                   (*close)(void*);
	void*                 enumerate;
	void*                 create_instance;
	PFN_vkGetInstanceProcAddr get;
};

PFN_vkGetInstanceProcAddr Loader() {
	if (const char* path = std::getenv("DRIVER")) {
		void* library = dlopen(path, RTLD_NOW);
		if (library == nullptr) Fail(dlerror());
		auto* module = static_cast<HwModule*>(dlsym(library, "HMI"));
		void* device = nullptr;
		if (module == nullptr || module->methods->open(module, "vk0", &device) != 0) Fail("HAL driver");
		return static_cast<HwVulkanDevice*>(device)->get;
	}
	void* library = dlopen("libvulkan.so", RTLD_NOW);
	if (library == nullptr) Fail(dlerror());
	return reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr"));
}

struct Rgb {
	float r, g, b;
};
// The scene at output pixel coordinates.
Rgb Scene(float x, float y) {
	const float u = x / 1920.0f, v = y / 1080.0f;
	Rgb         c {0.15f + 0.3f * v, 0.25f + 0.2f * u, 0.45f - 0.2f * v};
	const auto  mix = [&](Rgb o, float a) {
        c = {c.r + (o.r - c.r) * a, c.g + (o.g - c.g) * a, c.b + (o.b - c.b) * a};
	};
	const float dx = x - 480.0f, dy = y - 540.0f, d = std::sqrt(dx * dx + dy * dy);
	if (d < 320.0f && std::fmod(d, 24.0f) < 6.0f) mix({0.9f, 0.5f, 0.1f}, 1.0f); // rings
	if (x > 1000.0f && x < 1700.0f && y > 120.0f && y < 480.0f &&
	    std::fmod(x * 0.93f + y * 0.37f, 16.0f) < 3.0f) {
		mix({0.05f, 0.1f, 0.05f}, 1.0f); // slanted 3 px lines
	}
	if (x > 1000.0f && x < 1700.0f && y > 600.0f && y < 960.0f) { // glyph-like blocks
		const int gx = static_cast<int>(x) / 4, gy = static_cast<int>(y) / 4;
		if (gy % 8 < 6 && gx % 6 < 5 &&
		    ((static_cast<unsigned>((gx * 73856093) ^ (gy * 19349663)) >> 7) & 1u) != 0) {
			mix({0.95f, 0.95f, 0.9f}, 1.0f);
		}
	}
	return c;
}

uint16_t Half(float f) {
	uint32_t bits;
	std::memcpy(&bits, &f, 4);
	const int exponent = static_cast<int>((bits >> 23) & 255) - 112;
	if (exponent <= 0) return static_cast<uint16_t>((bits >> 16) & 0x8000);
	return static_cast<uint16_t>(((bits >> 16) & 0x8000) | (static_cast<uint32_t>(exponent) << 10) |
	                             ((bits >> 13) & 1023));
}
float Full(uint16_t h) {
	const int   exponent = (h >> 10) & 31;
	const float mantissa = static_cast<float>(h & 1023) / 1024.0f;
	const float sign     = (h & 0x8000) != 0 ? -1.0f : 1.0f;
	if (exponent == 31) return NAN;
	return sign * (exponent == 0 ? std::ldexp(mantissa, -14) : std::ldexp(1.0f + mantissa, exponent - 15));
}
float Halton(uint32_t index, uint32_t base) {
	float fraction = 1.0f, result = 0.0f;
	for (; index > 0; index /= base) {
		fraction /= static_cast<float>(base);
		result += fraction * static_cast<float>(index % base);
	}
	return result;
}
template <class F>
void Rows(uint32_t height, F&& work) { // work(first, last) on six threads
	std::vector<std::thread> threads;
	for (uint32_t i = 0; i < 6; i++) threads.emplace_back([&, i] { work(height * i / 6, height * (i + 1) / 6); });
	for (auto& thread: threads) thread.join();
}
float Display(float v) { return std::pow(std::clamp(v, 0.0f, 1.0f), 1.0f / 2.2f); }

struct Memory {
	vk::PhysicalDeviceMemoryProperties types;
	vk::Device                         device;
	vk::DeviceMemory Get(const vk::MemoryRequirements& need, vk::MemoryPropertyFlags flags) const {
		for (uint32_t i = 0; i < types.memoryTypeCount; i++) {
			if ((need.memoryTypeBits >> i & 1) == 0 || (types.memoryTypes[i].propertyFlags & flags) != flags) continue;
			vk::MemoryAllocateInfo info {};
			info.allocationSize  = need.size;
			info.memoryTypeIndex = i;
			vk::DeviceMemory memory;
			Check(device.allocateMemory(&info, nullptr, &memory), "allocate");
			return memory;
		}
		Fail("memory type");
	}
};

} // namespace

int main(int argc, char** argv) {
	if (argc < 4) Fail("usage: <pack> <width> <height> [frames] [pan] [prefix]");
	const uint32_t width = static_cast<uint32_t>(std::atoi(argv[2])), height = static_cast<uint32_t>(std::atoi(argv[3]));
	const int      frames = argc > 4 ? std::atoi(argv[4]) : 48;
	const float    pan    = argc > 5 ? std::strtof(argv[5], nullptr) : 0.0f;
	std::ifstream  file(argv[1], std::ios::binary);
	const std::vector<char> pack((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

	VULKAN_HPP_DEFAULT_DISPATCHER.init(Loader());
	vk::ApplicationInfo app {};
	app.apiVersion = VK_API_VERSION_1_3;
	vk::InstanceCreateInfo instance_info {};
	instance_info.pApplicationInfo = &app;
	vk::Instance instance;
	Check(vk::createInstance(&instance_info, nullptr, &instance), "instance");
	VULKAN_HPP_DEFAULT_DISPATCHER.init(instance);
	uint32_t           one = 1;
	vk::PhysicalDevice physical;
	(void)instance.enumeratePhysicalDevices(&one, &physical);
	if (!physical) Fail("no GPU");
	vk::PhysicalDeviceProperties properties {};
	physical.getProperties(&properties);

	vk::PhysicalDeviceVulkan13Features f13 {};
	vk::PhysicalDeviceVulkan12Features f12 {};
	vk::PhysicalDeviceVulkan11Features f11 {};
	vk::PhysicalDeviceFeatures2        f2 {};
	f2.pNext  = &f13;
	f13.pNext = &f12;
	f12.pNext = &f11;
	physical.getFeatures2(&f2);
	vk::PhysicalDeviceVulkan13Properties p13 {};
	vk::PhysicalDeviceProperties2        p2 {};
	p2.pNext = &p13;
	physical.getProperties2(&p2);
	std::printf("%s, surucu %x: float16=%d int8=%d dot=%d (4x8 hizli=%d) depolama_bicimleri=%d bicimsiz_yazma=%d is_grubu=%u\n",
	            properties.deviceName.data(), properties.driverVersion, f12.shaderFloat16, f12.shaderInt8,
	            f13.shaderIntegerDotProduct, p13.integerDotProduct4x8BitPackedSignedAccelerated,
	            f2.features.shaderStorageImageExtendedFormats, f2.features.shaderStorageImageWriteWithoutFormat,
	            properties.limits.maxComputeWorkGroupInvocations);
	if (!f12.shaderFloat16 || !f12.shaderInt8 || !f13.shaderIntegerDotProduct) Fail("missing features");

	const float               priority = 1.0f;
	vk::DeviceQueueCreateInfo queue_info {};
	queue_info.queueCount       = 1;
	queue_info.pQueuePriorities = &priority;
	const char*          extensions[] = {VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
	                                     VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME};
	vk::DeviceCreateInfo device_info {};
	device_info.pNext                   = &f2;
	device_info.queueCreateInfoCount    = 1;
	device_info.pQueueCreateInfos       = &queue_info;
	device_info.enabledExtensionCount   = 1;
	uint32_t extension_count = 0;
	(void)physical.enumerateDeviceExtensionProperties(nullptr, &extension_count, nullptr);
	std::vector<vk::ExtensionProperties> available(extension_count);
	(void)physical.enumerateDeviceExtensionProperties(nullptr, &extension_count, available.data());
	if (std::getenv("NPU") != nullptr && std::ranges::any_of(available, [](const auto& e) {
		    return std::string_view(e.extensionName.data()) == VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME;
	    })) {
		device_info.enabledExtensionCount = 3;
	}
	device_info.ppEnabledExtensionNames = extensions;
	vk::Device device;
	Check(physical.createDevice(&device_info, nullptr, &device), "device");
	VULKAN_HPP_DEFAULT_DISPATCHER.init(device);
	vk::Queue queue;
	device.getQueue(0, 0, &queue);

	Fsr4Network network;
	const auto  start = std::chrono::steady_clock::now();
	const char* npu_folder = std::getenv("NPU");
	Libs::Graphics::Fsr4Npu npu; // NPU=<folder> runs the network there
	std::vector<double> npu_times;
	vk::Semaphore       first_done;
	uint64_t            first_value = 0;
	if (npu_folder != nullptr) {
		const auto why = npu.Open(device, npu_folder);
		if (!why.empty()) {
			std::printf("HATA: NPU: %s\n", why.c_str());
			return 1;
		}
		vk::SemaphoreTypeCreateInfo type {};
		type.semaphoreType = vk::SemaphoreType::eTimeline;
		vk::SemaphoreCreateInfo semaphore {};
		semaphore.pNext = &type;
		Check(device.createSemaphore(&semaphore, nullptr, &first_done), "semaphore");
	}
	const auto  error = network.Create(physical, device, {reinterpret_cast<const uint8_t*>(pack.data()), pack.size()}, npu_folder != nullptr ? &npu.Memory() : nullptr);
	if (npu_folder != nullptr) std::printf("NPU bellegi: %s\n", network.SharedInput() == nullptr ? "ortak" : "kopyali");
	if (!error.empty()) Fail(error.c_str());
	std::printf("kurulum %.0f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());

	Memory memory;
	memory.device = device;
	physical.getMemoryProperties(&memory.types);
	const auto host = vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent;
	const auto make_buffer = [&](vk::DeviceSize size, vk::BufferUsageFlags usage, void** bytes) {
		vk::BufferCreateInfo info {};
		info.size  = size;
		info.usage = usage;
		vk::Buffer buffer;
		Check(device.createBuffer(&info, nullptr, &buffer), "buffer");
		vk::MemoryRequirements need {};
		device.getBufferMemoryRequirements(buffer, &need);
		const auto bound = memory.Get(need, host);
		Check(device.bindBufferMemory(buffer, bound, 0), "bind");
		Check(device.mapMemory(bound, 0, VK_WHOLE_SIZE, {}, bytes), "map");
		return buffer;
	};
	struct Target {
		vk::Image     image;
		vk::ImageView view;
	};
	const auto make_image = [&](vk::Format format) {
		vk::ImageCreateInfo info {};
		info.imageType   = vk::ImageType::e2D;
		info.format      = format;
		info.extent      = vk::Extent3D {width, height, 1};
		info.mipLevels   = 1;
		info.arrayLayers = 1;
		info.samples     = vk::SampleCountFlagBits::e1;
		info.usage       = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
		Target t;
		Check(device.createImage(&info, nullptr, &t.image), "image");
		vk::MemoryRequirements need {};
		device.getImageMemoryRequirements(t.image, &need);
		Check(device.bindImageMemory(t.image, memory.Get(need, vk::MemoryPropertyFlagBits::eDeviceLocal), 0), "bind");
		vk::ImageViewCreateInfo view {};
		view.image            = t.image;
		view.viewType         = vk::ImageViewType::e2D;
		view.format           = format;
		view.subresourceRange = vk::ImageSubresourceRange {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		Check(device.createImageView(&view, nullptr, &t.view), "view");
		return t;
	};
	const Target color  = make_image(vk::Format::eR16G16B16A16Sfloat);
	const Target depth  = make_image(vk::Format::eR32Sfloat);
	const Target motion = make_image(vk::Format::eR32G32Sfloat);
	void *       color_bytes, *depth_bytes, *motion_bytes, *out_bytes;
	const size_t pixels       = static_cast<size_t>(width) * height;
	const auto   color_upload = make_buffer(pixels * 8, vk::BufferUsageFlagBits::eTransferSrc, &color_bytes);
	const auto   depth_upload = make_buffer(pixels * 4, vk::BufferUsageFlagBits::eTransferSrc, &depth_bytes);
	const auto motion_upload  = make_buffer(pixels * 8, vk::BufferUsageFlagBits::eTransferSrc, &motion_bytes);
	const auto out            = make_buffer(1920ull * 1080 * 8, vk::BufferUsageFlagBits::eTransferDst, &out_bytes);

	const char* dump       = std::getenv("DUMP"); // file for the last frame's network input and output
	void*       dump_bytes = nullptr;
	const bool  dump_all    = std::getenv("DUMP_ALL") != nullptr;
	const vk::DeviceSize dump_size = Fsr4Network::NetworkSize * 2 + (dump_all ? Fsr4Network::ModelPasses * Fsr4Network::ScratchSize : 0);
	const auto  dump_buffer = make_buffer(dump_size, vk::BufferUsageFlagBits::eTransferDst, &dump_bytes);

	vk::CommandPoolCreateInfo pool_info {};
	pool_info.flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer;
	vk::CommandPool pool;
	Check(device.createCommandPool(&pool_info, nullptr, &pool), "pool");
	vk::CommandBufferAllocateInfo command_info {};
	command_info.commandPool        = pool;
	command_info.commandBufferCount = 1;
	vk::CommandBuffer command;
	Check(device.allocateCommandBuffers(&command_info, &command), "command buffer");
	vk::QueryPoolCreateInfo query_info {};
	query_info.queryType  = vk::QueryType::eTimestamp;
	query_info.queryCount = 4;
	vk::QueryPool queries;
	Check(device.createQueryPool(&query_info, nullptr, &queries), "queries");


	std::vector<Rgb>    low(pixels);
	std::vector<double> times[3];
	const float         sx = 1920.0f / static_cast<float>(width), sy = 1080.0f / static_cast<float>(height);
	for (int frame = 0; frame < frames; frame++) {
		const uint32_t phase = static_cast<uint32_t>(frame) % 32 + 1;
		const float    jx = Halton(phase, 2) - 0.5f, jy = Halton(phase, 3) - 0.5f;
		const float    shift = pan * static_cast<float>(frame); // the content moves right
		Rows(height, [&](uint32_t first, uint32_t last) {
		for (uint32_t y = first; y < last; y++) {
			for (uint32_t x = 0; x < width; x++) {
				const size_t i = static_cast<size_t>(y) * width + x;
				low[i] = Scene((static_cast<float>(x) + 0.5f - jx) * sx - shift, (static_cast<float>(y) + 0.5f - jy) * sy);
				auto* c = static_cast<uint16_t*>(color_bytes) + i * 4;
				c[0]    = Half(low[i].r);
				c[1]    = Half(low[i].g);
				c[2]    = Half(low[i].b);
				c[3]    = Half(1.0f);
				static_cast<float*>(depth_bytes)[i]          = 0.1f;
				static_cast<float*>(motion_bytes)[i * 2]     = pan / 1920.0f; // previous to current
				static_cast<float*>(motion_bytes)[i * 2 + 1] = 0.0f;
			}
		}
		});
		vk::CommandBufferBeginInfo begin {};
		Check(command.begin(&begin), "begin");
		command.resetQueryPool(queries, 0, 4);
		const auto upload = [&](const Target& t, vk::Buffer from) {
			vk::ImageMemoryBarrier barrier {};
			barrier.newLayout           = vk::ImageLayout::eTransferDstOptimal;
			barrier.dstAccessMask       = vk::AccessFlagBits::eTransferWrite;
			barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.image                                             = t.image;
			barrier.subresourceRange = vk::ImageSubresourceRange {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
			command.pipelineBarrier(vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eTransfer, {}, 0, nullptr, 0, nullptr, 1, &barrier);
			vk::BufferImageCopy copy {};
			copy.imageSubresource = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
			copy.imageExtent      = vk::Extent3D {width, height, 1};
			command.copyBufferToImage(from, t.image, vk::ImageLayout::eTransferDstOptimal, 1, &copy);
			barrier.oldLayout     = vk::ImageLayout::eTransferDstOptimal;
			barrier.newLayout     = vk::ImageLayout::eShaderReadOnlyOptimal;
			barrier.srcAccessMask = vk::AccessFlagBits::eTransferWrite;
			barrier.dstAccessMask = vk::AccessFlagBits::eShaderRead;
			command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eComputeShader, {}, 0, nullptr, 0, nullptr, 1, &barrier);
		};
		upload(color, color_upload);
		upload(depth, depth_upload);
		upload(motion, motion_upload);
		Fsr4Network::Input input;
		const auto read = vk::ImageLayout::eShaderReadOnlyOptimal;
		input.color     = {nullptr, color.view, read};
		input.depth     = {nullptr, depth.view, read};
		input.reversed  = std::getenv("FWD") == nullptr;
		input.motion    = {nullptr, motion.view, read};
		input.width     = width;
		input.height    = height;
		static const float sign = std::getenv("JITTER_SIGN") != nullptr ? std::strtof(std::getenv("JITTER_SIGN"), nullptr) : 1.0f;
		input.jitter[0] = jx * sign; // -1 or 0 must score worse, or the convention is wrong
		input.jitter[1] = jy * sign;
		input.motion_scale[0] = input.motion_scale[1] = -1.0f;
		input.reset                                   = frame == 0;
		if (dump != nullptr && frame == frames - 1) { // the network's input and output, for checking another engine
			const auto save = [&](vk::DeviceSize to, vk::DeviceSize size = Fsr4Network::NetworkSize) {
				const vk::BufferCopy copy {0, to, size};
				command.copyBuffer(network.Scratch(), dump_buffer, 1, &copy);
				vk::MemoryBarrier done {};
				done.srcAccessMask = vk::AccessFlagBits::eTransferWrite;
				done.dstAccessMask = vk::AccessFlagBits::eHostRead | vk::AccessFlagBits::eShaderWrite;
				command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eHost | vk::PipelineStageFlagBits::eComputeShader, {}, 1, &done, 0, nullptr, 0, nullptr);
			};
			for (uint32_t q = 0; q < 4; q++) command.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, queries, q);
			network.RecordFirst(command, input);
			save(0);
			network.RecordNetwork(command);
			save(Fsr4Network::NetworkSize);
			for (uint32_t pass = 1; pass <= Fsr4Network::ModelPasses && dump_all; pass++) { // the scratch buffer after each pass
				network.RecordFirst(command, input);
				network.RecordNetwork(command, pass);
				save(Fsr4Network::NetworkSize * 2 + (pass - 1) * Fsr4Network::ScratchSize, Fsr4Network::ScratchSize);
			}
			network.RecordLast(command, input);
		} else if (npu_folder != nullptr) { // as TemporalUpscaler does it
			for (uint32_t q = 0; q < 4; q++) command.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, queries, q);
			network.RecordFirst(command, input);
			Check(command.end(), "end");
			first_value++;
			vk::TimelineSemaphoreSubmitInfo values {};
			values.signalSemaphoreValueCount = 1;
			values.pSignalSemaphoreValues    = &first_value;
			vk::SubmitInfo half {};
			half.pNext                = &values;
			half.commandBufferCount   = 1;
			half.pCommandBuffers      = &command;
			half.signalSemaphoreCount = 1;
			half.pSignalSemaphores    = &first_done;
			Check(queue.submit(1, &half, nullptr), "submit");
			const auto            done = npu.Queue(first_done, first_value, network.SharedInput(), network.SharedOutput());
			const vk::Semaphore   semaphore = npu.Done();
			vk::SemaphoreWaitInfo wait {};
			wait.semaphoreCount = 1;
			wait.pSemaphores    = &semaphore;
			wait.pValues        = &done;
			Check(device.waitSemaphores(&wait, UINT64_MAX), "wait for the NPU");
			if (!npu.Working()) {
				std::printf("HATA: NPU\n");
				return 1;
			}
			npu_times.push_back(npu.LastMicroseconds() / 1000.0);
			Check(queue.waitIdle(), "wait");
			Check(command.begin(&begin), "begin");
			network.RecordLast(command, input);
		} else {
			network.Record(command, input, queries, 0);
		}
		if (frame == frames - 1) {
			vk::BufferImageCopy copy {};
			copy.imageSubresource = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
			copy.imageExtent      = vk::Extent3D {1920, 1080, 1};
			command.copyImageToBuffer(network.OutputImage(), vk::ImageLayout::eGeneral, out, 1, &copy);
			vk::MemoryBarrier done {};
			done.srcAccessMask = vk::AccessFlagBits::eTransferWrite;
			done.dstAccessMask = vk::AccessFlagBits::eHostRead;
			command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eHost, {}, 1, &done, 0, nullptr, 0, nullptr);
		}
		Check(command.end(), "end");
		vk::SubmitInfo submit {};
		submit.commandBufferCount = 1;
		submit.pCommandBuffers    = &command;
		Check(queue.submit(1, &submit, nullptr), "submit");
		Check(queue.waitIdle(), "wait");
		uint64_t stamps[4] {};
		Check(device.getQueryPoolResults(queries, 0, 4, sizeof(stamps), stamps, 8, vk::QueryResultFlagBits::e64), "timestamps");
		for (int i = 0; i < 3; i++) {
			times[i].push_back(static_cast<double>(stamps[i + 1] - stamps[i]) * properties.limits.timestampPeriod / 1e6);
		}
	}
	double total = 0.0;
	for (auto& t: times) {
		std::sort(t.begin(), t.end());
		total += t[t.size() / 2];
	}
	if (!npu_times.empty()) {
		std::sort(npu_times.begin(), npu_times.end());
		std::printf("NPU ms: ortanca %.2f, en cok %.2f\n", npu_times[npu_times.size() / 2], npu_times.back());
	}
	std::printf("GPU ms (ortanca): ilk %.2f + model %.2f + son %.2f = %.2f\n", times[0][times[0].size() / 2],
	            times[1][times[1].size() / 2], times[2][times[2].size() / 2], total);

	if (dump != nullptr) {
		std::ofstream(dump, std::ios::binary).write(static_cast<const char*>(dump_bytes), static_cast<std::streamsize>(dump_size));
	}

	const float         shift = pan * static_cast<float>(frames - 1);
	const uint32_t      phase = static_cast<uint32_t>(frames - 1) % 32 + 1;
	const float         jx = Halton(phase, 2) - 0.5f, jy = Halton(phase, 3) - 0.5f;
	std::vector<uint8_t> rows[3];
	double              error_fsr = 0.0, error_linear = 0.0;
	size_t              bad = 0;
	std::vector<Rgb> truths(1920u * 1080u);
	Rows(1080, [&](uint32_t first, uint32_t last) {
	for (uint32_t y = first; y < last; y++) {
		for (uint32_t x = 0; x < 1920; x++) {
			Rgb truth {};
			for (int s = 0; s < 16; s++) {
				const Rgb c = Scene(static_cast<float>(x) + (static_cast<float>(s % 4) + 0.5f) / 4.0f - shift,
				                    static_cast<float>(y) + (static_cast<float>(s / 4) + 0.5f) / 4.0f);
				truth = {truth.r + c.r / 16, truth.g + c.g / 16, truth.b + c.b / 16};
			}
			truths[static_cast<size_t>(y) * 1920 + x] = truth;
		}
	}
	});
	for (uint32_t y = 0; y < 1080; y++) {
		for (uint32_t x = 0; x < 1920; x++) {
			const Rgb truth = truths[static_cast<size_t>(y) * 1920 + x];
			const float px = std::clamp((static_cast<float>(x) + 0.5f) / sx - 0.5f + jx, 0.0f, static_cast<float>(width - 1));
			const float py = std::clamp((static_cast<float>(y) + 0.5f) / sy - 0.5f + jy, 0.0f, static_cast<float>(height - 1));
			const auto  x0 = static_cast<uint32_t>(px), y0 = static_cast<uint32_t>(py);
			const auto  x1 = std::min(x0 + 1, width - 1), y1 = std::min(y0 + 1, height - 1);
			const float fx = px - static_cast<float>(x0), fy = py - static_cast<float>(y0);
			const auto  lerp = [&](float Rgb::*m) {
                const float a = low[y0 * width + x0].*m * (1 - fx) + low[y0 * width + x1].*m * fx;
                const float b = low[y1 * width + x0].*m * (1 - fx) + low[y1 * width + x1].*m * fx;
                return a * (1 - fy) + b * fy;
			};
			const auto* o       = static_cast<const uint16_t*>(out_bytes) + (static_cast<size_t>(y) * 1920 + x) * 4;
			const float fsr[3]  = {Full(o[0]), Full(o[1]), Full(o[2])};
			const float want[3] = {truth.r, truth.g, truth.b};
			const float easy[3] = {lerp(&Rgb::r), lerp(&Rgb::g), lerp(&Rgb::b)};
			for (int k = 0; k < 3; k++) {
				if (!std::isfinite(fsr[k])) bad++;
				const float t = Display(want[k]);
				error_fsr += std::pow(Display(fsr[k]) - t, 2.0);
				error_linear += std::pow(Display(easy[k]) - t, 2.0);
				rows[0].push_back(static_cast<uint8_t>(Display(fsr[k]) * 255.0f + 0.5f));
				rows[1].push_back(static_cast<uint8_t>(Display(easy[k]) * 255.0f + 0.5f));
				rows[2].push_back(static_cast<uint8_t>(t * 255.0f + 0.5f));
			}
		}
	}
	const double samples = 1920.0 * 1080.0 * 3.0;
	const double psnr = -10.0 * std::log10(error_fsr / samples), linear = -10.0 * std::log10(error_linear / samples);
	const bool   good = bad == 0 && psnr >= linear + 1.0;
	std::printf("PSNR: FSR4 %.2f dB, bilinear %.2f dB, gecersiz %zu -> %s\n", psnr, linear, bad, good ? "GECTI" : "KALDI");
	for (int k = -2; k <= 2; k++) { // a result that fits better when shifted has a wrong offset
		double error = 0.0;
		for (size_t y = 8; y < 1072; y++) {
			for (size_t x = 8; x < 1912; x++) {
				const size_t a = (y * 1920 + x) * 3, b = (y * 1920 + x + static_cast<size_t>(k)) * 3;
				error += std::pow((rows[0][b + 1] - rows[2][a + 1]) / 255.0, 2.0);
			}
		}
		std::printf("kayma %+d: %.2f dB  ", k, -10.0 * std::log10(error / (1064.0 * 1904.0)));
	}
	std::printf("\n");
	if (argc > 6) {
		const char* names[3] = {"fsr4", "bilinear", "gercek"};
		for (int i = 0; i < 3; i++) {
			std::ofstream image(std::string(argv[6]) + names[i] + ".ppm", std::ios::binary);
			image << "P6\n1920 1080\n255\n";
			image.write(reinterpret_cast<const char*>(rows[i].data()), static_cast<std::streamsize>(rows[i].size()));
		}
	}
	(void)device.waitIdle();
	return good ? 0 : 1;
}
