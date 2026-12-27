#include "graphics/host_gpu/renderer/prepareAhead.h"

#include "graphics/host_gpu/renderer/liveKnobs.h"
#include "graphics/host_gpu/renderer/pipeSpin.h"
#include "kernel/threadPlacement.h"

#include <array>
#include <cstdlib>
#include <cstring>

namespace Libs::Graphics::PrepareAhead {

namespace {

thread_local bool t_on_thread = false;

std::array<std::atomic<uint64_t>, static_cast<size_t>(Outcome::Count)> g_outcomes {};

} // namespace

Task::Result Task::Resolve() {
	auto state = State::Queued;
	if (m_state.compare_exchange_strong(state, State::Taken, std::memory_order_acq_rel)) {
		return Result::Late;
	}
	const auto finished = [this] {
		const auto now = m_state.load(std::memory_order_acquire);
		return now == State::Ready || now == State::Failed;
	};
	if (!PipeSpin::SpinFor(PipeSpin::Cached(), finished)) {
		std::unique_lock lock(m_mutex);
		m_waiting = true;
		m_done.wait(lock, finished);
	}
	return m_state.load(std::memory_order_acquire) == State::Ready ? Result::Ready : Result::Failed;
}

void Task::Run() {
	auto state = State::Queued;
	if (!m_state.compare_exchange_strong(state, State::Running, std::memory_order_acq_rel)) return;
	const bool ok = m_run();
	bool       waiting;
	{
		std::lock_guard lock(m_mutex);
		m_state.store(ok ? State::Ready : State::Failed, std::memory_order_release);
		waiting = m_waiting;
	}
	if (waiting) m_done.notify_all(); // the queue still holds the task
}

Thread::Thread() {
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, kStackBytes);
	if (pthread_create(&m_thread, &attr, Entry, this) != 0) {
		std::abort();
	}
	pthread_attr_destroy(&attr);
}

Thread::~Thread() {
	{
		std::lock_guard lock(m_mutex);
		m_stop = true;
	}
	m_work.notify_all();
	pthread_join(m_thread, nullptr);
}

void* Thread::Entry(void* self) {
	static_cast<Thread*>(self)->Run();
	return nullptr;
}

void Thread::Submit(std::shared_ptr<Task> task) {
	bool wake;
	{
		std::lock_guard lock(m_mutex);
		m_tasks.push_back(std::move(task));
		m_queued.store(static_cast<uint32_t>(m_tasks.size()), std::memory_order_release);
		wake = m_sleeping;
	}
	if (wake) m_work.notify_one();
}

void Thread::Run() {
#if defined(__APPLE__)
	pthread_setname_np("KytyAhead");
#else
	pthread_setname_np(pthread_self(), "KytyAhead");
#endif
	t_on_thread = true;
	Kernel::ThreadPlacement::RegisterCurrentThread(Kernel::ThreadPlacement::Role::Helper);
#if defined(__aarch64__) && !defined(__APPLE__)
	g_thread_pointer.store(reinterpret_cast<uintptr_t>(__builtin_thread_pointer()), std::memory_order_release);
#else
	g_thread_pointer.store(1u, std::memory_order_release); // any value but 0: OnThreadSlow decides
#endif
	for (;;) {
		(void)PipeSpin::SpinFor(PipeSpin::Cached(),
		                        [this] { return m_queued.load(std::memory_order_acquire) != 0; });
		std::shared_ptr<Task> task;
		{
			std::unique_lock lock(m_mutex);
			m_sleeping = true;
			m_work.wait(lock, [this] { return m_stop || !m_tasks.empty(); });
			m_sleeping = false;
			if (m_tasks.empty()) break;
			task = std::move(m_tasks.front());
			m_tasks.pop_front();
			m_queued.store(static_cast<uint32_t>(m_tasks.size()), std::memory_order_relaxed);
		}
		task->Run();
	}
	Kernel::ThreadPlacement::UnregisterCurrentThread();
	g_thread_pointer.store(0, std::memory_order_release);
}

Thread& Instance() {
	static auto* const thread = new Thread; // lives as long as the process
	return *thread;
}

bool Enabled() {
	static const bool start = [] {
		const char* value = std::getenv("KYTY_PREPARE_AHEAD");
		return value != nullptr && std::strcmp(value, "1") == 0;
	}();
	return LiveKnobs::Int("ahead", start ? 1 : 0) != 0;
}

std::mutex& CacheMutex() {
	static std::mutex mutex;
	return mutex;
}

bool OnThreadSlow() noexcept {
	return t_on_thread;
}

void Note(Outcome outcome) {
	g_outcomes[static_cast<size_t>(outcome)].fetch_add(1, std::memory_order_relaxed);
}

uint64_t Take(Outcome outcome) {
	return g_outcomes[static_cast<size_t>(outcome)].exchange(0, std::memory_order_relaxed);
}

} // namespace Libs::Graphics::PrepareAhead
