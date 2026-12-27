#include "graphics/host_gpu/renderer/hostCopies.h"

#include <utility>

#if defined(__ANDROID__) || defined(__linux__)
#include <pthread.h>
#endif

namespace Libs::Graphics {

HostCopies::~HostCopies() {
	if (!m_thread.joinable()) return;
	{
		const std::lock_guard lock(m_mutex);
		m_stop = true;
	}
	m_available.notify_one();
	m_thread.join();
}

void HostCopies::Queue(Common::UniqueFunction<void>&& copy) {
	if (!m_thread.joinable()) m_thread = std::thread([this] { Run(); });
	{
		const std::lock_guard lock(m_mutex);
		m_copies.push_back(std::move(copy));
	}
	m_queued++;
	m_available.notify_one();
}

void HostCopies::Wait(uint64_t count) {
	if (count == 0) return;
	std::unique_lock lock(m_mutex);
	m_finished.wait(lock, [this, count] { return m_done >= count; });
}

void HostCopies::Run() {
#if defined(__ANDROID__) || defined(__linux__)
	pthread_setname_np(pthread_self(), "KytyHostCopy");
#endif
	std::unique_lock lock(m_mutex);
	for (;;) {
		m_available.wait(lock, [this] { return m_stop || !m_copies.empty(); });
		if (m_copies.empty()) return; // everything queued is done first
		auto copy = std::move(m_copies.front());
		m_copies.pop_front();
		lock.unlock();
		copy();
		lock.lock();
		m_done++;
		m_finished.notify_all();
	}
}

} // namespace Libs::Graphics
