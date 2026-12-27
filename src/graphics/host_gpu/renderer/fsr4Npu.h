#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FSR4NPU_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FSR4NPU_H_

#include "graphics/host_gpu/renderer/fsr4Network.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace Libs::Graphics {

// Runs FSR 4's network (Fsr4Network::RecordNetwork) on a neural processor instead of the GPU.
//
// The inference runtime is not part of this project. A folder on the device holds it together with
// libyasmin_npu.so (tests/manual/fsr4_npu_shim.cpp), which gives it the functions below.
class Fsr4Npu {
public:
	Fsr4Npu() = default;
	~Fsr4Npu() { Close(); }
	Fsr4Npu(const Fsr4Npu&)            = delete;
	Fsr4Npu& operator=(const Fsr4Npu&) = delete;

	// Empty on success, else what failed.
	[[nodiscard]] std::string Open(vk::Device device, const std::string& folder);
	// Finishes the queued runs first.
	void Close();

	// The network's own input and output memory, when the GPU may be able to use it.
	[[nodiscard]] const Fsr4Network::Outside& Memory() const { return m_memory; }

	// Starts one run when `after` reaches `value`. Returns the value Done() has once the output
	// is written. Null pointers: they are in Memory(). A run that fails signals it too, and clears Working().
	uint64_t Queue(vk::Semaphore after, uint64_t value, const int8_t* input, int8_t* output);

	[[nodiscard]] vk::Semaphore Done() const { return m_done; }
	[[nodiscard]] bool     Working() const { return m_working.load(std::memory_order_acquire); }
	[[nodiscard]] uint32_t LastMicroseconds() const { return m_last_us.load(std::memory_order_relaxed); }

private:
	struct Job {
		vk::Semaphore after;
		uint64_t      value  = 0;
		uint64_t      done   = 0;
		const int8_t* input  = nullptr;
		int8_t*       output = nullptr;
	};
	void Work();

	using OpenFunction  = void* (*)(const char* folder, char* error, size_t error_size);
	using RunFunction   = int (*)(void* network, const int8_t* input, int8_t* output);
	using CloseFunction = void (*)(void* network);
	// fd, offset and size of the input, then of the output. 0 on success.
	using MemoryFunction = int (*)(void* network, int64_t values[6]);

	vk::Device              m_device;
	vk::Semaphore           m_done;
	Fsr4Network::Outside    m_memory;
	void*                   m_network = nullptr;
	RunFunction             m_run     = nullptr;
	CloseFunction           m_close   = nullptr;
	std::thread             m_thread;
	std::mutex              m_mutex;
	std::condition_variable m_available;
	std::deque<Job>         m_jobs;
	uint64_t                m_queued = 0;
	bool                    m_stop   = false;
	std::atomic_bool        m_working = false;
	std::atomic<uint32_t>   m_last_us = 0;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FSR4NPU_H_
