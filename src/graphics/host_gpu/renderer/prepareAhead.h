#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PREPAREAHEAD_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PREPAREAHEAD_H_

#include "common/uniqueFunction.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <pthread.h>

// KYTY_PREPARE_AHEAD=1 (live knob ahead), with KYTY_GPU_FAN only: a thread between the front and
// the record thread. The walk workers already read a draw's descriptors before the recorder needs
// them; this thread also turns them into the draw's programs and its own copy of the resources, so
// the recorder only checks that no GPU write came in between and records.
//
// The recorder never depends on it: a task it has not started is taken by the recorder, and a task
// it could not finish (a program to compile, a refused walk) is done again there.
//
// The program cache has one owner at a time, the holder of CacheMutex(): this thread for one item,
// or the record thread for an item it prepares itself. The front uses it only after a drain, when
// every task is resolved.
namespace Libs::Graphics::PrepareAhead {

class Task {
public:
	enum class Result : uint8_t {
		Late,   // not started: the recorder does it, the task never runs
		Failed, // ran, no usable result
		Ready
	};

	explicit Task(Common::UniqueFunction<bool>&& run): m_run(std::move(run)) {}
	Task(const Task&)            = delete;
	Task& operator=(const Task&) = delete;

	// The record thread, once. After it the task no longer touches the item.
	[[nodiscard]] Result Resolve();
	// The prepare thread. Does nothing if the recorder resolved it first.
	void Run();

private:
	enum class State : uint8_t { Queued, Running, Failed, Ready, Taken };
	Common::UniqueFunction<bool> m_run;
	std::atomic<State>           m_state {State::Queued};
	std::mutex                   m_mutex;
	std::condition_variable      m_done;
	bool                         m_waiting = false;
};

// Runs tasks in submission order.
class Thread {
public:
	Thread();
	~Thread(); // finishes the queued tasks
	Thread(const Thread&)            = delete;
	Thread& operator=(const Thread&) = delete;

	void Submit(std::shared_ptr<Task> task);

private:
	void         Run();
	static void* Entry(void* self);

	std::mutex                        m_mutex;
	std::condition_variable           m_work;
	std::deque<std::shared_ptr<Task>> m_tasks;
	std::atomic<uint32_t>             m_queued {0};
	bool                              m_sleeping = false;
	bool                              m_stop     = false;
	// SRT walks recurse deeply (a job this thread takes from the walk workers).
	static constexpr size_t           kStackBytes = 16u << 20u;
	pthread_t                         m_thread {};
};

// The process-wide thread, created on first use by the front.
[[nodiscard]] Thread& Instance();
[[nodiscard]] bool    Enabled();
[[nodiscard]] std::mutex& CacheMutex();

// True on the prepare thread.
inline std::atomic<uintptr_t> g_thread_pointer {0};
[[nodiscard]] bool OnThreadSlow() noexcept;
[[nodiscard]] inline bool OnThread() noexcept {
	const auto pointer = g_thread_pointer.load(std::memory_order_relaxed);
	if (__builtin_expect(pointer == 0u, 1)) return false;
#if defined(__aarch64__) && !defined(__APPLE__)
	return pointer == reinterpret_cast<uintptr_t>(__builtin_thread_pointer());
#else
	return OnThreadSlow();
#endif
}

// How the recorder got each item ("ahead:" in the report).
enum class Outcome : uint8_t { Ready, Late, Failed, Invalidated, Count };
void                   Note(Outcome outcome);
[[nodiscard]] uint64_t Take(Outcome outcome);

} // namespace Libs::Graphics::PrepareAhead

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PREPAREAHEAD_H_
