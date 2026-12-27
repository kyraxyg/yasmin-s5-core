#include "graphics/host_gpu/renderer/autoLod.h"

#include "common/logging/log.h"
#include "graphics/host_gpu/renderer/cache/bufferCache.h"
#include "graphics/host_gpu/renderer/cache/streamBuffer.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/liveKnobs.h"
#include "graphics/host_gpu/renderer/meshDecimate.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "kernel/addressFold.h"
#include "kernel/memory.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(__linux__)
#include <sys/resource.h>
#endif

namespace Libs::Graphics::AutoLod {

namespace {

// Every granule holds the clock value of its latest write. A list made at clock C is good while no
// granule of its data is newer than C; granules that share a slot only cost a needless refresh.
constexpr uint32_t GranuleBits = 14;
constexpr uint64_t Slots       = uint64_t {1} << 17u;

std::array<std::atomic<uint32_t>, Slots> g_written {};
std::atomic<uint32_t>                    g_clock {1};
std::atomic<uint32_t>                    g_flips {0};

bool WrittenSince(uint64_t address, uint64_t size, uint32_t clock) {
	if (size == 0) return false;
	const auto first = address >> GranuleBits, last = (address + size - 1) >> GranuleBits;
	if (last - first >= Slots) return true;
	for (auto granule = first; granule <= last; granule++) {
		if (g_written[granule & (Slots - 1)].load(std::memory_order_relaxed) > clock) return true;
	}
	return false;
}

int64_t Setting(const char* environment, int64_t fallback) {
	const char* text = std::getenv(environment);
	return text != nullptr && text[0] != '\0' ? std::strtoll(text, nullptr, 10) : fallback;
}

struct SourceHash {
	size_t operator()(const Source& s) const {
		uint64_t h = s.index_address;
		for (const uint64_t v: {uint64_t {s.index_count}, s.position_address, uint64_t {s.position_stride},
		                        uint64_t {static_cast<uint32_t>(s.vertex_offset)}, uint64_t {s.shadow},
		                        uint64_t {s.reorder}}) {
			h = (h ^ v) * 0x9e3779b97f4a7c15ull;
			h ^= h >> 29u;
		}
		return static_cast<size_t>(h);
	}
};

struct Job {
	Source                source;
	MeshDecimate::Options options;
	uint32_t              generation = 0;
	// Results.
	std::vector<uint32_t> indices;
	uint64_t              vertex_begin = 0; // guest bytes the positions came from
	uint64_t              vertex_bytes = 0;
	bool                  readable     = false;
	float                 runs_before  = 0; // reorder: vertex shader runs per triangle
	float                 runs_after   = 0;
};

uint32_t IndexBytes(vk::IndexType type) { return type == vk::IndexType::eUint16 ? 2u : 4u; }

void Run(Job& job) {
	const auto& source = job.source;
	const auto  width  = IndexBytes(source.index_type);
	std::vector<uint8_t> raw(size_t {source.index_count} * width);
	if (!LibKernel::Memory::TryReadBacking(source.index_address, raw.data(), raw.size())) return;
	std::vector<uint32_t> indices(source.index_count);
	uint32_t              low = UINT32_MAX, high = 0;
	for (uint32_t i = 0; i < source.index_count; i++) {
		std::memcpy(&indices[i], raw.data() + size_t {i} * width, width);
		low  = std::min(low, indices[i]);
		high = std::max(high, indices[i]);
	}
	if (source.reorder) {
		constexpr uint32_t CacheSize = 24;
		if (high - low > (1u << 20u)) return;
		const auto count = high - low + 1u;
		for (auto& index: indices) index -= low;
		job.readable    = true;
		job.indices     = MeshDecimate::Reorder(indices, count, CacheSize);
		job.runs_before = MeshDecimate::CacheMissRatio(indices, count, CacheSize);
		job.runs_after  = MeshDecimate::CacheMissRatio(job.indices, count, CacheSize);
		if (job.runs_after > job.runs_before * 0.95f) job.indices.clear();
		for (auto& index: job.indices) index += low;
		return;
	}
	const auto first = int64_t {low} + source.vertex_offset, last = int64_t {high} + source.vertex_offset;
	if (first < 0 || last >= source.position_count || high - low > (1u << 20u)) return;
	const auto count = high - low + 1u;
	job.vertex_begin = source.position_address + static_cast<uint64_t>(first) * source.position_stride;
	job.vertex_bytes = uint64_t {count - 1u} * source.position_stride + sizeof(MeshDecimate::Position);
	raw.resize(job.vertex_bytes);
	if (!LibKernel::Memory::TryReadBacking(job.vertex_begin, raw.data(), raw.size())) return;
	std::vector<MeshDecimate::Position> positions(count);
	for (uint32_t i = 0; i < count; i++) {
		std::memcpy(&positions[i], raw.data() + size_t {i} * source.position_stride, sizeof(positions[i]));
	}
	for (auto& index: indices) index -= low;
	job.readable = true;
	job.indices  = MeshDecimate::Decimate(indices, positions, job.options);
	// A list that hardly shrank is not worth a second index buffer.
	if (job.indices.size() * 10 > size_t {source.index_count} * 9) job.indices.clear();
	for (auto& index: job.indices) index += low;
}

} // namespace

void NoteWrite(uint64_t address, uint64_t size) noexcept {
	if (size == 0) return;
	const auto clock = g_clock.fetch_add(1, std::memory_order_acq_rel) + 1u;
	const auto first = address >> GranuleBits;
	const auto last  = std::min((address + size - 1) >> GranuleBits, first + Slots - 1);
	for (auto granule = first; granule <= last; granule++) {
		g_written[granule & (Slots - 1)].store(clock, std::memory_order_release);
	}
}

void NoteFlip() noexcept { g_flips.fetch_add(1, std::memory_order_relaxed); }

int64_t Mode() {
	static const auto fallback = Setting("KYTY_AUTO_LOD", 0);
	return LiveKnobs::Int("auto_lod", fallback);
}

struct Cache::Impl {
	enum class State : uint8_t { Waiting, Working, Reduced, Full };

	struct Entry {
		State    state   = State::Waiting;
		uint8_t  changes = 0; // times the data was written after a reduction started
		uint32_t retry   = 0; // Waiting: not before this flip
		uint32_t clock   = 0;
		uint64_t vertex_begin = 0;
		uint64_t vertex_bytes = 0;
		Reduced  reduced;
	};

	struct Chunk {
		std::unique_ptr<Buffer> buffer;
		uint64_t                used = 0;
	};

	static constexpr uint64_t ChunkBytes = 8u << 20u;
	static constexpr size_t   MaxChunks  = 24;
	static constexpr size_t   MaxQueued  = 256;
	static constexpr uint8_t  MaxChanges = 3;

	std::unordered_map<Source, Entry, SourceHash> entries;
	std::unordered_set<uint64_t>                  whole; // folded position addresses
	std::vector<Chunk>                            chunks;
	std::vector<std::pair<uint64_t, std::vector<Chunk>>> retired; // with the tick that last used them
	std::array<int64_t, 3>                        settings {-1, -1, -1};
	uint32_t                                      generation = 0;
	uint32_t                                      flip       = 0;
	uint32_t                                      reported   = 0;
	uint64_t                                      drawn = 0, original = 0, draws = 0;
	double                                        sorted = 0, runs_before = 0, runs_after = 0; // triangles, runs

	std::mutex              mutex;
	std::condition_variable wake;
	std::deque<Job>         queue;
	std::vector<Job>        done;
	bool                    stop = false;
	std::thread             worker;

	Impl() {
		worker = std::thread([this] {
#if defined(__linux__)
			(void)setpriority(PRIO_PROCESS, 0, 10);
#endif
			std::unique_lock lock(mutex);
			for (;;) {
				wake.wait(lock, [this] { return stop || !queue.empty(); });
				if (stop) return;
				auto job = std::move(queue.front());
				queue.pop_front();
				lock.unlock();
				Run(job);
				lock.lock();
				done.push_back(std::move(job));
			}
		});
	}

	~Impl() {
		{
			const std::lock_guard lock(mutex);
			stop = true;
		}
		wake.notify_all();
		worker.join();
	}

	void Reset(RenderContext& context) {
		entries.clear();
		generation++;
		if (!chunks.empty()) {
			retired.emplace_back(context.GetCommandScheduler().CurrentTick(), std::move(chunks));
			chunks.clear();
		}
		const std::lock_guard lock(mutex);
		queue.clear();
	}

	bool Store(RenderContext& context, Entry& entry, const Job& job) {
		const auto width = IndexBytes(job.source.index_type);
		const auto bytes = job.indices.size() * width;
		if (bytes > ChunkBytes) return false;
		if (chunks.empty() || chunks.back().used + bytes > ChunkBytes) {
			if (chunks.size() == MaxChunks) return false;
			chunks.push_back({std::make_unique<Buffer>(context.GetGraphics(), context.GetCommandScheduler(),
			                                           MemoryUsage::Upload, 0,
			                                           vk::BufferUsageFlagBits::eIndexBuffer, ChunkBytes),
			                  0});
		}
		auto& chunk = chunks.back();
		auto* out   = chunk.buffer->Mapped().data() + chunk.used;
		for (size_t i = 0; i < job.indices.size(); i++) std::memcpy(out + i * width, &job.indices[i], width);
		chunk.buffer->Flush(chunk.used, bytes);
		entry.reduced = {chunk.buffer->Handle(), chunk.used, static_cast<uint32_t>(job.indices.size())};
		chunk.used += (bytes + 63u) & ~uint64_t {63u};
		return true;
	}

	// Between two frames, so that the depth and the colour pass of one frame agree.
	void NextFrame(RenderContext& context, uint32_t now) {
		flip = now;
		std::erase_if(retired, [&](const auto& old) { return context.GetCommandScheduler().IsFree(old.first); });
		static const auto error  = Setting("KYTY_AUTO_LOD_ERROR", 30);
		static const auto shadow = Setting("KYTY_AUTO_LOD_SHADOW_ERROR", 100);
		static const auto edge   = Setting("KYTY_AUTO_LOD_EDGE", 100);
		const std::array<int64_t, 3> wanted {LiveKnobs::Int("lod_err", error), LiveKnobs::Int("lod_shadow_err", shadow),
		                                     LiveKnobs::Int("lod_edge", edge)};
		if (wanted != settings) {
			settings = wanted;
			Reset(context);
		}
		std::vector<Job> ready;
		{
			const std::lock_guard lock(mutex);
			ready.swap(done);
		}
		for (const auto& job: ready) {
			const auto found = entries.find(job.source);
			if (job.generation != generation || found == entries.end()) continue;
			auto& entry        = found->second;
			if (job.source.reorder && job.readable) {
				const auto triangles = job.source.index_count / 3.0;
				sorted += triangles;
				runs_before += triangles * job.runs_before;
				runs_after += triangles * (job.indices.empty() ? job.runs_before : job.runs_after);
			}
			entry.vertex_begin = job.vertex_begin;
			entry.vertex_bytes = job.vertex_bytes;
			entry.state = job.readable && !job.indices.empty() && Store(context, entry, job) ? State::Reduced : State::Full;
		}
		if (now - reported >= 300u) {
			reported = now;
			size_t reduced = 0, full = 0;
			for (const auto& [source, entry]: entries) {
				reduced += entry.state == State::Reduced;
				full += entry.state == State::Full;
			}
			Log::PrintfAlways("[AUTO_LOD] lists=%zu reduced=%zu full=%zu chunks=%zu draws=%llu indices=%llu of %llu\n",
			                  entries.size(), reduced, full, chunks.size(), static_cast<unsigned long long>(draws),
			                  static_cast<unsigned long long>(drawn), static_cast<unsigned long long>(original));
			drawn = original = draws = 0;
			if (sorted > 0) {
				Log::PrintfAlways("[AUTO_LOD] sorted %.0f triangles, vertex runs per triangle %.3f -> %.3f\n", sorted,
				                  runs_before / sorted, runs_after / sorted);
			}
		}
	}

	bool Changed(const Source& source, const Entry& entry) const {
		return WrittenSince(source.index_address, uint64_t {source.index_count} * IndexBytes(source.index_type),
		                    entry.clock) ||
		       WrittenSince(entry.vertex_begin, entry.vertex_bytes, entry.clock);
	}

	void Start(RenderContext& context, const Source& source, Entry& entry) {
		entry.retry = flip + 30u;
		// The clock first: a write after this line is newer, a write before it shows as modified.
		const auto clock = g_clock.load(std::memory_order_acquire);
		auto&      cache = context.GetBufferCache();
		const auto clean = [&](uint64_t address, uint64_t size) {
			return !cache.IsRegionCpuModified(address, size) && !cache.IsRegionGpuModified(address, size);
		};
		if (!clean(source.index_address, uint64_t {source.index_count} * IndexBytes(source.index_type)) ||
		    (!source.reorder && !clean(source.position_address,
		           uint64_t {source.position_count - 1u} * source.position_stride + sizeof(MeshDecimate::Position)))) {
			return;
		}
		{
			const std::lock_guard lock(mutex);
			if (queue.size() >= MaxQueued) return;
			queue.push_back({.source     = source,
			                 .options    = {.relative_error = static_cast<float>(settings[source.shadow ? 1 : 0]) / 10000.0f,
			                                .edge_error     = static_cast<float>(settings[2]) / 100.0f},
			                 .generation = generation});
		}
		wake.notify_one();
		entry.clock = clock;
		entry.state = State::Working;
	}
};

Cache::Cache()  = default;
Cache::~Cache() = default;

void Cache::KeepWhole(uint64_t position_address) {
	if (!m_impl) m_impl = std::make_unique<Impl>();
	auto& whole = m_impl->whole;
	if (whole.size() >= 65536) whole.clear(); // streamed levels; the next frame fills it again
	whole.insert(Kernel::AddressFold::Fold(position_address));
}

Reduced Cache::Find(RenderContext& context, const Source& guest) {
	static const auto minimum = Setting("KYTY_AUTO_LOD_MIN", 600);
	if (guest.index_count < LiveKnobs::Int("lod_min", minimum) || guest.index_count % 3 != 0 ||
	    (!guest.reorder &&
	     (guest.position_count == 0 || guest.position_stride < sizeof(MeshDecimate::Position)))) {
		return {};
	}
	if (!m_impl) m_impl = std::make_unique<Impl>();
	auto& impl = *m_impl;
	if (const auto now = g_flips.load(std::memory_order_relaxed); now != impl.flip || impl.settings[0] < 0) {
		impl.NextFrame(context, now);
	}
	auto source             = guest;
	source.index_address    = Kernel::AddressFold::Fold(source.index_address);
	if (!source.reorder) source.position_address = Kernel::AddressFold::Fold(source.position_address);
	if (!source.reorder && !source.shadow && impl.whole.contains(source.position_address)) return {};
	auto& entry             = impl.entries[source];
	impl.draws++;
	impl.original += source.index_count;
	impl.drawn += source.index_count;
	using State = Impl::State;
	if (entry.state == State::Waiting) {
		if (static_cast<int32_t>(impl.flip - entry.retry) >= 0 || entry.retry == 0) impl.Start(context, source, entry);
		return {};
	}
	if (entry.state != State::Reduced) return {};
	if (impl.Changed(source, entry)) {
		// Data that keeps changing is left alone.
		entry.state = ++entry.changes >= Impl::MaxChanges ? State::Full : State::Waiting;
		entry.retry = impl.flip + 30u;
		return {};
	}
	impl.drawn -= source.index_count - entry.reduced.count;
	return entry.reduced;
}

} // namespace Libs::Graphics::AutoLod
