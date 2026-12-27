#include "graphics/host_gpu/renderer/pipeline/walkFan.h"
#include "common/fastTls.h"
#include "graphics/host_gpu/renderer/pipeSpin.h"
#include "kernel/threadPlacement.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <pthread.h>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <utility>
#include <vector>

namespace Libs::Graphics::WalkFan {

namespace {

std::atomic<const WalkContext*> g_context {nullptr};

std::array<std::atomic<uint64_t>, static_cast<size_t>(Outcome::Count)> g_outcomes {};
std::atomic<uint64_t> g_submitted {0};
std::atomic<uint64_t> g_stolen {0};
std::atomic<uint64_t> g_shadow_mismatch {0};

uint64_t NowNs() {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
	                                 std::chrono::steady_clock::now().time_since_epoch())
	                                 .count());
}

// Per-thread walk state, reused across jobs (the vectors keep their capacity).
IR::ResourcePlan::Scratch& ThreadScratch() {
	thread_local IR::ResourcePlan::Scratch scratch;
	return scratch;
}

} // namespace

void SetContext(const WalkContext* context) {
	g_context.store(context, std::memory_order_release);
}

const WalkContext* Context() {
	return g_context.load(std::memory_order_acquire);
}

void WalkJob::Run(const WalkContext& context) {
	const auto start = NowNs();
	IR::SrtRuntime base {
	    .user_data             = user_data,
	    .shader_base           = shader_base,
	    .mapped                = mapped,
	    .indirect_args_address = indirect_args_address,
	};
	if (has_workgroup_counts) base.workgroup_counts = workgroup_counts;
	base.serial_arithmetic = arithmetic;
	base.compact_plan      = compact >= 1;
	base.compact_steps     = compact >= 2;
	base.shared_memo       = compact >= 3;
	WalkReader::WorkerWalk walk(view, context.memory);
	walk.AdoptStorage(std::move(reads));
	{
		const auto guard = walk.ThreadReader();
		ok = IR::MaterializeResources(*plan, ThreadScratch(), walk.Runtime(base), resources, specialization);
	}
	view_generation = walk.Generation();
	reads           = walk.TakeReads();
	walk_ns         = NowNs() - start;
	if (RepeatEnabled()) NoteRepeat(*this, context.memory);
	Finish();
}

bool WalkJob::TryClaim() {
	auto expected = State::Queued;
	return m_state.compare_exchange_strong(expected, State::Running, std::memory_order_acq_rel);
}

void WalkJob::Finish() {
	bool waiting = false;
	{
		std::lock_guard lock(m_mutex);
		m_state.store(State::Done, std::memory_order_release);
		waiting = m_waiters != 0;
	}
	// Bionic's condition variables make a futex syscall per notify, waiter or not (~965 jobs per
	// Astro Bot frame): only wake a recorder that sleeps.
	if (waiting) {
		m_done.notify_all();
	}
}

bool WalkJob::TakeOrWait(const WalkContext& context) {
	if (TryClaim()) {
		Run(context);
		return true;
	}
	// KYTY_PIPE_SPIN: a running walk usually finishes within microseconds.
	if (!PipeSpin::SpinFor(PipeSpin::Cached(), [this] { return Done(); })) {
		std::unique_lock lock(m_mutex);
		++m_waiters;
		m_done.wait(lock, [this] { return m_state.load(std::memory_order_acquire) == State::Done; });
		--m_waiters;
	}
	return false;
}

void WalkJob::Reset() {
	plan  = nullptr;
	entry = nullptr;
	stage = 0;
	user_data.clear();
	shader_base           = 0;
	workgroup_counts      = {};
	has_workgroup_counts  = false;
	arithmetic            = false;
	compact               = 0;
	indirect_args_address = 0;
	mapped                = nullptr;
	view.reset();
	reads.Clear();
	view_generation = 0;
	ok              = false;
	walk_ns         = 0;
	m_waiters       = 0;
	m_state.store(State::Queued, std::memory_order_relaxed);
}

std::shared_ptr<WalkJob> JobRecycler::Take() {
	std::shared_ptr<WalkJob> job;
	{
		std::lock_guard lock(m_mutex);
		// The oldest one: a worker that lost the race for it (TryClaim) has let go by now.
		if (!m_jobs.empty() && m_jobs.front().use_count() == 1) {
			job = std::move(m_jobs.front());
			m_jobs.pop_front();
		}
	}
	if (!job) return std::make_shared<WalkJob>();
	// Pairs with the release of the last other holder's reference.
	std::atomic_thread_fence(std::memory_order_acquire);
	job->Reset();
	return job;
}

void JobRecycler::Give(std::shared_ptr<WalkJob>&& job) {
	if (!job) return;
	{
		std::lock_guard lock(m_mutex);
		if (m_jobs.size() < MaxKept) {
			m_jobs.push_back(std::move(job));
			return;
		}
	}
	job.reset();
}

size_t JobRecycler::Kept() const {
	std::lock_guard lock(m_mutex);
	return m_jobs.size();
}

JobRecycler& Recycler() {
	static JobRecycler recycler;
	return recycler;
}

Outcome Accept(const WalkJob& job, const WalkContext& context) {
	// A refused read also fails the walk: report the refusal, not the failure.
	if (job.reads.Refused()) {
		switch (job.reads.first_refusal) {
			case WalkReader::Reads::Refusal::GpuModified: return Outcome::RefusedGpuModified;
			case WalkReader::Reads::Refusal::NoBacking: return Outcome::RefusedNoBacking;
			default: return Outcome::RefusedInvalid;
		}
	}
	if (!job.ok) return Outcome::Failed;
	if (context.journal == nullptr) return Outcome::Invalidated;
	return WalkReader::StillValid(job.reads, job.view_generation, *context.journal) ? Outcome::Accepted
	                                                                                : Outcome::Invalidated;
}

void PrewalkList::SubmitPending() {
	if (m_pending.empty()) return;
	Pool().SubmitBatch(m_pending);
	m_pending.clear();
}

void PrewalkList::Push(std::shared_ptr<WalkJob> job, Outcome inline_reason) {
	m_jobs.push_back({std::move(job), inline_reason});
}

std::shared_ptr<WalkJob> PrewalkList::Next(Outcome& reason) {
	if (m_next >= m_jobs.size()) {
		reason = Outcome::Rerequest;
		return nullptr;
	}
	auto& slot = m_jobs[m_next++];
	reason     = slot.reason;
	return std::move(slot.job);
}

WalkPool::WalkPool(uint32_t workers) {
	Resize(workers);
}

WalkPool::~WalkPool() {
	Quiesce();
	for (auto& thread: m_threads) thread->RequestStop();
	m_work.notify_all();
	m_threads.clear(); // joins
}

void WalkPool::Submit(std::shared_ptr<WalkJob> job) {
	uint32_t sleepers = 0;
	{
		std::lock_guard lock(m_mutex);
		m_queue.push_back(std::move(job));
		m_queued_hint.store(static_cast<uint32_t>(m_queue.size()), std::memory_order_release);
		sleepers = m_sleepers;
	}
	if (sleepers != 0) {
		m_work.notify_one();
	}
}

void WalkPool::SubmitBatch(std::vector<std::shared_ptr<WalkJob>>& jobs) {
	if (jobs.empty()) return;
	uint32_t sleepers = 0;
	{
		std::lock_guard lock(m_mutex);
		for (auto& job: jobs) m_queue.push_back(job);
		m_queued_hint.store(static_cast<uint32_t>(m_queue.size()), std::memory_order_release);
		sleepers = m_sleepers;
	}
	if (sleepers == 0) {
		return; // every worker is busy or spinning: it sees the jobs without a wake-up
	}
	if (jobs.size() == 1 || sleepers == 1) {
		m_work.notify_one();
	} else {
		m_work.notify_all();
	}
}

void WalkPool::Resize(uint32_t workers) {
	workers = std::clamp<uint32_t>(workers, 1u, kMaxWorkers);
	if (workers == m_threads.size()) return;
	while (m_threads.size() > workers) {
		m_threads.back()->RequestStop();
		m_work.notify_all();
		m_threads.pop_back(); // joins after it finishes its job
	}
	while (m_threads.size() < workers) {
		const auto index = static_cast<uint32_t>(m_threads.size());
		m_threads.push_back(std::make_unique<Worker>(*this, index));
	}
	m_workers.store(workers, std::memory_order_relaxed);
}

size_t WalkPool::Queued() const {
	std::lock_guard lock(m_mutex);
	return m_queue.size();
}

uint32_t WalkPool::Running() const {
	std::lock_guard lock(m_mutex);
	return m_running;
}

uint32_t WalkPool::Workers() const {
	return m_workers.load(std::memory_order_relaxed);
}

void WalkPool::Quiesce() {
	std::unique_lock lock(m_mutex);
	++m_idle_waiters;
	m_idle.wait(lock, [this] { return m_queue.empty() && m_running == 0; });
	--m_idle_waiters;
}

WalkPool::Worker::Worker(WalkPool& pool, uint32_t index): m_pool(pool), m_index(index) {
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, kWorkerStackBytes);
	if (pthread_create(&m_thread, &attr, Entry, this) != 0) {
		std::abort(); // no walk worker: the fan-out cannot run
	}
	pthread_attr_destroy(&attr);
}

WalkPool::Worker::~Worker() {
	m_stop.request_stop();
	m_pool.m_work.notify_all();
	pthread_join(m_thread, nullptr);
}

void* WalkPool::Worker::Entry(void* self) {
	auto* worker = static_cast<Worker*>(self);
	worker->m_pool.Run(worker->m_index, worker->m_stop.get_token());
	return nullptr;
}

void WalkPool::Run(uint32_t index, const std::stop_token& stop) {
	char name[16];
	std::snprintf(name, sizeof(name), "KytyWalk%u", index);
#if defined(__APPLE__)
	pthread_setname_np(name);
#else
	pthread_setname_np(pthread_self(), name);
#endif
	struct FastSlot {
		uint32_t index;
		explicit FastSlot(uint32_t i): index(i) {
			Common::FastTls::RegisterWorkerThread(i);
			Kernel::ThreadPlacement::RegisterCurrentThread(Kernel::ThreadPlacement::Role::Helper);
		}
		~FastSlot() {
			Kernel::ThreadPlacement::UnregisterCurrentThread();
			Common::FastTls::UnregisterWorkerThread(index);
		}
	} const fast_slot {index};
	for (;;) {
		std::shared_ptr<WalkJob> job;
		// KYTY_PIPE_SPIN: the front submits the next item's jobs within microseconds.
		(void)PipeSpin::SpinFor(PipeSpin::Cached(), [&] {
			return m_queued_hint.load(std::memory_order_acquire) != 0 || stop.stop_requested();
		});
		{
			std::unique_lock lock(m_mutex);
			++m_sleepers;
			const bool got = m_work.wait(lock, stop, [this] { return !m_queue.empty(); });
			--m_sleepers;
			if (!got) return;
			job = std::move(m_queue.front());
			m_queue.pop_front();
			m_queued_hint.store(static_cast<uint32_t>(m_queue.size()), std::memory_order_relaxed);
			m_running++;
		}
		// The recorder may have taken it already (TakeOrWait); then there is nothing to do.
		if (job->TryClaim()) {
			const auto* context = Context();
			if (context != nullptr) {
				job->Run(*context);
			} else {
				job->ok = false;
				job->Finish();
			}
		}
		bool idle_waiters = false;
		{
			std::lock_guard lock(m_mutex);
			m_running--;
			idle_waiters = m_idle_waiters != 0;
		}
		if (idle_waiters) {
			m_idle.notify_all();
		}
	}
}

namespace {
std::atomic<bool> g_journal_active {false};
} // namespace

WalkReader::ViewPublisher& Publisher() {
	static WalkReader::ViewPublisher publisher;
	return publisher;
}

WalkReader::WriteJournal& Journal() {
	static WalkReader::WriteJournal journal;
	return journal;
}

void SetJournalActive() {
	g_journal_active.store(true, std::memory_order_release);
}

void NoteBackingWrite(uint64_t host_address, uint64_t size) {
	if (size != 0 && g_journal_active.load(std::memory_order_acquire)) {
		Journal().Note(host_address, host_address + size);
	}
}

WalkPool& Pool() {
	static WalkPool pool([] {
		const char* value = std::getenv("KYTY_GPU_FAN_WORKERS");
		const int   n     = value != nullptr ? std::atoi(value) : 2;
		return static_cast<uint32_t>(n > 0 ? n : 2);
	}());
	return pool;
}

void Count(Outcome outcome) {
	g_outcomes[static_cast<size_t>(outcome)].fetch_add(1, std::memory_order_relaxed);
}
void CountSubmitted() {
	g_submitted.fetch_add(1, std::memory_order_relaxed);
}
void CountStolen() {
	g_stolen.fetch_add(1, std::memory_order_relaxed);
}
namespace {
std::atomic<bool>                                      g_repeat_enabled {false};
std::mutex                                             g_repeat_mutex;
RepeatCounts                                           g_repeat;        // under g_repeat_mutex
std::unordered_map<uint64_t, uint64_t>                 g_repeat_inputs; // inputs -> bytes read last
std::unordered_set<uint64_t>                           g_repeat_values;
struct PlanCost {
	uint64_t    walks = 0, ns = 0, ranges = 0;
	uint64_t    shader = 0;
	size_t      srt_reads = 0, clean = 0, control_flow = 0, sources = 0, values = 0;
	const char* reject = "";
};
std::unordered_map<const IR::ResourcePlan*, PlanCost>  g_plan_costs;
constexpr size_t                                       kRepeatKept = size_t {1} << 18u;

uint64_t MixWord(uint64_t hash, uint64_t word) {
	hash = (hash ^ word) * 0x9e3779b97f4a7c15ull;
	return hash ^ (hash >> 32u);
}
} // namespace

void SetRepeatEnabled(bool enabled) {
	g_repeat_enabled.store(enabled, std::memory_order_relaxed);
}

bool RepeatEnabled() {
	return g_repeat_enabled.load(std::memory_order_relaxed);
}

void NoteRepeat(const WalkJob& job, const WalkReader::Memory& memory) {
	if (!job.ok || job.reads.Refused() || memory.read_backing == nullptr) return;
	uint64_t inputs = MixWord(0xcbf29ce484222325ull, reinterpret_cast<uintptr_t>(job.plan));
	uint64_t values = inputs;
	for (size_t i = 0; i < job.user_data.size(); ++i) {
		if (i < 64u && ((job.plan->resource_user_data_mask >> i) & 1u) == 0) continue;
		inputs = MixWord(inputs, (uint64_t {i} << 32u) | job.user_data[i]);
	}
	inputs = MixWord(inputs, job.shader_base);
	if (job.has_workgroup_counts) {
		for (const auto count: job.workgroup_counts) inputs = MixWord(inputs, count);
		inputs = MixWord(inputs, job.indirect_args_address);
	}
	uint64_t              total = 0;
	uint64_t              bytes = inputs;
	std::vector<uint32_t> data;
	for (const auto& range: job.reads.ranges) {
		const auto size = range.end - range.begin;
		data.assign((size + 3u) / 4u, 0u);
		if (!memory.read_backing(range.begin, data.data(), size)) return;
		total += size;
		bytes = MixWord(MixWord(bytes, range.begin), size);
		for (const auto word: data) {
			bytes  = MixWord(bytes, word);
			values = MixWord(values, word);
		}
	}
	std::lock_guard lock(g_repeat_mutex);
	if (g_repeat_inputs.size() >= kRepeatKept) g_repeat_inputs.clear();
	if (g_repeat_values.size() >= kRepeatKept) g_repeat_values.clear();
	g_repeat.walks++;
	g_repeat.ranges += job.reads.ranges.size();
	g_repeat.bytes += total;
	auto& cost = g_plan_costs[job.plan];
	if (cost.walks++ == 0) {
		cost.shader       = job.plan->shader_hash;
		cost.srt_reads    = job.plan->srt_reads.size();
		cost.clean        = static_cast<size_t>(std::ranges::count_if(job.plan->srt_clean_slots, [](auto c) { return c != 0; }));
		cost.control_flow = job.plan->control_flow.size();
		cost.sources      = job.plan->descriptor_sources.size();
		cost.values       = job.plan->evaluation_value_count;
#if !KYTY_HOST_X86
		cost.reject = job.plan->srt_code_reject;
#endif
	}
	cost.ns += job.walk_ns;
	cost.ranges += job.reads.ranges.size();
	const auto [entry, added] = g_repeat_inputs.try_emplace(inputs, bytes);
	if (!added) {
		g_repeat.same_inputs++;
		if (entry->second == bytes) g_repeat.same_bytes++;
		entry->second = bytes;
	}
	if (!g_repeat_values.insert(values).second) g_repeat.same_values++;
}

RepeatCounts TakeRepeat() {
	std::lock_guard lock(g_repeat_mutex);
	return std::exchange(g_repeat, {});
}

std::string TakeCostliestPlans(size_t count) {
	std::unordered_map<const IR::ResourcePlan*, PlanCost> costs;
	{
		std::lock_guard lock(g_repeat_mutex);
		costs.swap(g_plan_costs);
	}
	std::vector<PlanCost> order;
	uint64_t              total = 0;
	for (const auto& [plan, cost]: costs) {
		order.push_back(cost);
		total += cost.ns;
	}
	std::ranges::sort(order, std::greater {}, &PlanCost::ns);
	std::string out;
	char        line[256];
	for (size_t i = 0; i < order.size() && i < count; ++i) {
		const auto& c = order[i];
		std::snprintf(line, sizeof(line),
		              "[walk-cost] %016llx share=%.1f%% walks=%llu us=%.1f ranges=%.1f reads=%zu clean=%zu flow=%zu "
		              "sources=%zu values=%zu slow=%s\n",
		              static_cast<unsigned long long>(c.shader), 100.0 * static_cast<double>(c.ns) / static_cast<double>(std::max<uint64_t>(total, 1)),
		              static_cast<unsigned long long>(c.walks), static_cast<double>(c.ns) / 1e3 / static_cast<double>(c.walks),
		              static_cast<double>(c.ranges) / static_cast<double>(c.walks), c.srt_reads, c.clean, c.control_flow,
		              c.sources, c.values, c.reject[0] == 0 ? "no" : c.reject);
		out += line;
	}
	return out;
}

void CountShadowMismatch() {
	g_shadow_mismatch.fetch_add(1, std::memory_order_relaxed);
}
uint64_t TakeCount(Outcome outcome) {
	return g_outcomes[static_cast<size_t>(outcome)].exchange(0, std::memory_order_relaxed);
}
uint64_t TakeSubmitted() {
	return g_submitted.exchange(0, std::memory_order_relaxed);
}
uint64_t TakeStolen() {
	return g_stolen.exchange(0, std::memory_order_relaxed);
}
uint64_t TakeShadowMismatch() {
	return g_shadow_mismatch.exchange(0, std::memory_order_relaxed);
}

std::vector<std::pair<uint64_t, uint64_t>> ReadCoverage(std::vector<std::pair<uint64_t, uint64_t>> reads) {
	std::ranges::sort(reads);
	std::vector<std::pair<uint64_t, uint64_t>> merged;
	for (const auto& [address, size]: reads) {
		if (merged.empty() || address > merged.back().first + merged.back().second) {
			merged.emplace_back(address, size);
		} else {
			merged.back().second = std::max(merged.back().second, address + size - merged.back().first);
		}
	}
	return merged;
}

bool SameResult(const IR::ResourceSnapshot& a, const IR::ResourceSpecialization& as,
                const IR::ResourceSnapshot& b, const IR::ResourceSpecialization& bs) {
	return as == bs && a.buffers == b.buffers && a.images == b.images && a.samplers == b.samplers &&
	       a.flattened_srt == b.flattened_srt && a.user_data == b.user_data &&
	       (a.specialization_reads == b.specialization_reads ||
	        ReadCoverage(a.specialization_reads) == ReadCoverage(b.specialization_reads)) &&
	       a.uniform_fill == b.uniform_fill;
}

} // namespace Libs::Graphics::WalkFan
