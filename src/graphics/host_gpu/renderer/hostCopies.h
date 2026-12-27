#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HOSTCOPIES_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HOSTCOPIES_H_

#include "common/uniqueFunction.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>

namespace Libs::Graphics {

// Copies into upload memory that only have to be finished when the command buffer that reads them is
// handed to the driver. One thread runs them in order, so the recorder goes on meanwhile. The thread
// starts with the first copy.
class HostCopies {
public:
	HostCopies() = default;
	~HostCopies();
	HostCopies(const HostCopies&)            = delete;
	HostCopies& operator=(const HostCopies&) = delete;

	void Queue(Common::UniqueFunction<void>&& copy); // recorder only
	// The copies queued so far. Recorder only.
	[[nodiscard]] uint64_t Queued() const noexcept { return m_queued; }
	// Until the first `count` copies are done. Any thread.
	void Wait(uint64_t count);

private:
	void Run();

	std::thread                              m_thread;
	std::mutex                               m_mutex;
	std::condition_variable                  m_available;
	std::condition_variable                  m_finished;
	std::deque<Common::UniqueFunction<void>> m_copies;
	uint64_t                                 m_queued = 0; // written by the recorder only
	uint64_t                                 m_done   = 0;
	bool                                     m_stop   = false;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HOSTCOPIES_H_
