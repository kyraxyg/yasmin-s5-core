#include "graphics/host_gpu/renderer/fsr4Npu.h"

#include <array>
#include <chrono>

#if defined(__ANDROID__)
#include <dlfcn.h>
#endif

namespace Libs::Graphics {

std::string Fsr4Npu::Open(vk::Device device, const std::string& folder) {
#if defined(__ANDROID__)
	// Never unloaded: the runtime keeps threads and per-process state of its own.
	void* library = dlopen((folder + "/libyasmin_npu.so").c_str(), RTLD_NOW | RTLD_LOCAL);
	if (library == nullptr) {
		const char* why = dlerror();
		return why != nullptr ? why : "dlopen";
	}
	const auto open = reinterpret_cast<OpenFunction>(dlsym(library, "yasmin_npu_open"));
	m_run           = reinterpret_cast<RunFunction>(dlsym(library, "yasmin_npu_run"));
	m_close         = reinterpret_cast<CloseFunction>(dlsym(library, "yasmin_npu_close"));
	if (open == nullptr || m_run == nullptr || m_close == nullptr) return "libyasmin_npu.so lacks a function";

	vk::SemaphoreTypeCreateInfo type {};
	type.semaphoreType = vk::SemaphoreType::eTimeline;
	vk::SemaphoreCreateInfo info {};
	info.pNext = &type;
	if (device.createSemaphore(&info, nullptr, &m_done) != vk::Result::eSuccess) return "semaphore";
	m_device = device;

	std::array<char, 512> error {};
	m_network = open(folder.c_str(), error.data(), error.size());
	if (m_network == nullptr) {
		error.back() = '\0';
		Close();
		return error[0] != '\0' ? error.data() : "the network does not open";
	}
	const auto memory = reinterpret_cast<MemoryFunction>(dlsym(library, "yasmin_npu_memory"));
	int64_t    m[6]   = {};
	if (memory != nullptr && memory(m_network, m) == 0) {
		const auto size = [](int64_t v) { return static_cast<vk::DeviceSize>(v); };
		m_memory.input  = {static_cast<int>(m[0]), size(m[1]), size(m[2])};
		m_memory.output = {static_cast<int>(m[3]), size(m[4]), size(m[5])};
	}
	m_stop = false;
	m_working.store(true, std::memory_order_release);
	m_thread = std::thread([this] { Work(); });
	return {};
#else
	static_cast<void>(device);
	static_cast<void>(folder);
	return "only on Android";
#endif
}

void Fsr4Npu::Close() {
	if (m_thread.joinable()) {
		{
			const std::lock_guard lock(m_mutex);
			m_stop = true;
		}
		m_available.notify_one();
		m_thread.join();
	}
	m_working.store(false, std::memory_order_release);
	if (m_network != nullptr) m_close(m_network);
	m_network = nullptr;
	if (m_device != nullptr) m_device.destroySemaphore(m_done, nullptr);
	m_done   = nullptr;
	m_device = nullptr;
}

uint64_t Fsr4Npu::Queue(vk::Semaphore after, uint64_t value, const int8_t* input, int8_t* output) {
	uint64_t done = 0;
	{
		const std::lock_guard lock(m_mutex);
		done = ++m_queued;
		m_jobs.push_back({after, value, done, input, output});
	}
	m_available.notify_one();
	return done;
}

void Fsr4Npu::Work() {
	for (;;) {
		Job job;
		{
			std::unique_lock lock(m_mutex);
			m_available.wait(lock, [this] { return m_stop || !m_jobs.empty(); });
			if (m_jobs.empty()) return;
			job = m_jobs.front();
			m_jobs.pop_front();
		}
		vk::SemaphoreWaitInfo wait {};
		wait.semaphoreCount = 1;
		wait.pSemaphores    = &job.after;
		wait.pValues        = &job.value;
		if (m_device.waitSemaphores(&wait, UINT64_MAX) == vk::Result::eSuccess && Working()) {
			const auto began = std::chrono::steady_clock::now();
			if (m_run(m_network, job.input, job.output) != 0) {
				m_working.store(false, std::memory_order_release);
			}
			m_last_us.store(static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(
			                                          std::chrono::steady_clock::now() - began)
			                                          .count()),
			                std::memory_order_relaxed);
		} else {
			m_working.store(false, std::memory_order_release);
		}
		// Always: a GPU submission waits for it.
		vk::SemaphoreSignalInfo signal {};
		signal.semaphore = m_done;
		signal.value     = job.done;
		static_cast<void>(m_device.signalSemaphore(&signal));
	}
}

} // namespace Libs::Graphics
