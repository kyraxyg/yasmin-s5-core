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
#include <bit>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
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
		                        uint64_t {s.reorder}, uint64_t {s.snorm16}}) {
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
	uint64_t              hash         = 0; // of the corners' positions; scene lists
	// The lists of one surface; the fields above stay unused, except hash: the expected one.
	std::vector<Source>                group;
	std::vector<std::vector<uint32_t>> group_indices;
	MeshDecimate::Options              far_options;
	bool                               want_far = false;
	std::vector<std::vector<uint32_t>> far_indices;
};

struct Coverage {
	uint64_t key     = 0;
	uint32_t frame   = 0;
	uint64_t samples = 0;
};
std::mutex            g_coverage_mutex;
std::vector<Coverage> g_coverage;

uint32_t IndexBytes(vk::IndexType type) { return type == vk::IndexType::eUint16 ? 2u : 4u; }

uint32_t PositionBytes(const Source& source) { return source.snorm16 ? 8u : 12u; }

MeshDecimate::Position ReadPosition(const Source& source, const uint8_t* data) {
	if (source.snorm16) {
		std::array<int16_t, 3> v {};
		std::memcpy(v.data(), data, sizeof(v));
		const auto value = [](int16_t x) { return std::max(static_cast<float>(x) / 32767.0f, -1.0f); };
		return {value(v[0]), value(v[1]), value(v[2])};
	}
	MeshDecimate::Position p;
	std::memcpy(&p, data, sizeof(p));
	return {p.x + 0.0f, p.y + 0.0f, p.z + 0.0f};
}

// The list and the position of every corner; false if the guest data cannot be used.
bool ReadCorners(const Source& source, std::vector<uint32_t>& indices, std::vector<MeshDecimate::Position>& corners,
                 uint64_t& vertex_begin, uint64_t& vertex_bytes) {
	const auto           width = IndexBytes(source.index_type);
	std::vector<uint8_t> raw(size_t {source.index_count} * width);
	if (!LibKernel::Memory::TryReadBacking(source.index_address, raw.data(), raw.size())) return false;
	indices.assign(source.index_count, 0);
	uint32_t low = UINT32_MAX, high = 0;
	for (uint32_t i = 0; i < source.index_count; i++) {
		std::memcpy(&indices[i], raw.data() + size_t {i} * width, width);
		low  = std::min(low, indices[i]);
		high = std::max(high, indices[i]);
	}
	const auto first = int64_t {low} + source.vertex_offset, last = int64_t {high} + source.vertex_offset;
	if (first < 0 || last >= source.position_count || high - low > (1u << 20u)) return false;
	vertex_begin = source.position_address + static_cast<uint64_t>(first) * source.position_stride;
	vertex_bytes = uint64_t {high - low} * source.position_stride + PositionBytes(source);
	raw.resize(vertex_bytes);
	if (!LibKernel::Memory::TryReadBacking(vertex_begin, raw.data(), raw.size())) return false;
	corners.resize(indices.size());
	for (size_t i = 0; i < indices.size(); i++) {
		corners[i] = ReadPosition(source, raw.data() + size_t {indices[i] - low} * source.position_stride);
	}
	return true;
}

uint64_t HashCorners(const std::vector<MeshDecimate::Position>& corners) {
	uint64_t h = corners.size();
	for (const auto& p: corners) {
		for (const float v: {p.x, p.y, p.z}) {
			h = (h ^ std::bit_cast<uint32_t>(v)) * 0x9e3779b97f4a7c15ull;
			h ^= h >> 29u;
		}
	}
	return h;
}

void RunGroup(Job& job) {
	std::vector<std::vector<uint32_t>>  lists(job.group.size());
	std::vector<MeshDecimate::Position> corners;
	uint64_t                            begin = 0, bytes = 0;
	for (size_t i = 0; i < job.group.size(); i++) {
		if (!ReadCorners(job.group[i], lists[i], corners, begin, bytes) || HashCorners(corners) != job.hash) return;
	}
	job.readable      = true;
	job.group_indices = MeshDecimate::DecimateTogether(lists, corners, job.options);
	if (!job.group_indices.empty() && job.group_indices[0].size() * 10 > corners.size() * 9) job.group_indices.clear();
	if (!job.want_far) return;
	job.far_indices = MeshDecimate::DecimateTogether(lists, corners, job.far_options);
	const auto near = job.group_indices.empty() ? corners.size() : job.group_indices[0].size();
	if (!job.far_indices.empty() && job.far_indices[0].size() * 10 > near * 8) job.far_indices.clear();
}

void Run(Job& job) {
	if (!job.group.empty()) {
		RunGroup(job);
		return;
	}
	const auto& source = job.source;
	if (!source.shadow && !source.reorder) {
		// Scene lists only find out here which others draw the same surface.
		std::vector<uint32_t>               indices;
		std::vector<MeshDecimate::Position> corners;
		job.readable = ReadCorners(source, indices, corners, job.vertex_begin, job.vertex_bytes);
		if (job.readable) job.hash = HashCorners(corners);
		return;
	}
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
	job.vertex_bytes = uint64_t {count - 1u} * source.position_stride + PositionBytes(source);
	raw.resize(job.vertex_bytes);
	if (!LibKernel::Memory::TryReadBacking(job.vertex_begin, raw.data(), raw.size())) return;
	std::vector<MeshDecimate::Position> positions(count);
	for (uint32_t i = 0; i < count; i++) {
		positions[i] = ReadPosition(source, raw.data() + size_t {i} * source.position_stride);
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

void AddCoverage(uint64_t key, uint32_t frame, uint64_t samples) {
	const std::lock_guard lock(g_coverage_mutex);
	g_coverage.push_back({key, frame, samples});
}

void NoteFlip() noexcept { g_flips.fetch_add(1, std::memory_order_relaxed); }

int64_t Mode() {
	static const auto fallback = Setting("KYTY_AUTO_LOD", 0);
	return LiveKnobs::Int("auto_lod", fallback);
}

struct Cache::Impl {
	// Known: a scene list whose corners were hashed, Reduced with its group or not at all.
	enum class State : uint8_t { Waiting, Working, Known, Reduced, Full };

	struct Entry {
		State    state   = State::Waiting;
		uint8_t  changes = 0; // times the data was written after a reduction started
		uint32_t retry   = 0; // Waiting: not before this flip
		uint32_t clock   = 0;
		uint64_t vertex_begin = 0;
		uint64_t vertex_bytes = 0;
		uint64_t hash    = 0;
		uint32_t used    = 0; // flip of the last draw
		uint8_t  roles   = 0;
		Reduced  reduced;
		Reduced  coarse; // lod_far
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
	// Scene lists by size. Two passes over one surface have lists of one size, so what is not
	// settled for a size is not reduced at all.
	struct Size {
		std::vector<Source> lists;
		uint32_t            blocked = 0; // flip of the last draw of this size that cannot be reduced
		bool                has_blocked = false;
		bool                usable      = false;
	};
	struct Group {
		std::vector<Source> members;
		bool                working = false;
		// lod_far: draw the coarse lists; how many samples the best draw of the counted frame passed.
		bool                has_far = false;
		bool                far     = false;
		uint32_t            counted = 0; // the flip whose draws are counted
		uint32_t            open    = 0; // of them, results that are missing
		uint32_t            small   = 0; // counts in a row below the limit
		uint32_t            seen    = 0; // the flip of the last draw
		uint64_t            most    = 0;
	};
	static constexpr uint32_t CountEvery = 8;  // flips
	static constexpr uint32_t CountFar   = 4;  // flips, for a surface drawn with the coarse list
	static constexpr uint32_t CountLost  = 40; // flips
	// Two frames are counted, so that all draws of a surface are in it wherever the flip lies among them.
	static constexpr uint32_t CountFor   = 2;
	static constexpr uint32_t Alive = 120; // flips
	std::unordered_map<uint32_t, Size>            sizes;
	std::unordered_map<uint64_t, Group>           groups; // by hash
	uint32_t                                      planned = 0;
	bool                                          dirty   = false;
	std::vector<Chunk>                            chunks;
	std::vector<std::pair<uint64_t, std::vector<Chunk>>> retired; // with the tick that last used them
	std::array<int64_t, 6>                        settings {-1, -1, -1, 0, 0, 0};
	int64_t                                       far_samples = 0;
	uint64_t                                      returned = 0, finer = 0; // back to the finer list: came into view, counted
	uint64_t                                      finer_most = 0;
	uint32_t                                      scene_draws = 0, fewest = UINT32_MAX, most = 0; // per frame
	uint64_t                                      far_draws = 0;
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
		sizes.clear();
		groups.clear();
		generation++;
		if (!chunks.empty()) {
			retired.emplace_back(context.GetCommandScheduler().CurrentTick(), std::move(chunks));
			chunks.clear();
		}
		const std::lock_guard lock(mutex);
		queue.clear();
	}

	bool Store(RenderContext& context, Reduced& into, vk::IndexType type, const std::vector<uint32_t>& indices) {
		const auto width = IndexBytes(type);
		const auto bytes = indices.size() * width;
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
		for (size_t i = 0; i < indices.size(); i++) std::memcpy(out + i * width, &indices[i], width);
		chunk.buffer->Flush(chunk.used, bytes);
		into = {chunk.buffer->Handle(), chunk.used, static_cast<uint32_t>(indices.size())};
		chunk.used += (bytes + 63u) & ~uint64_t {63u};
		return true;
	}

	void FinishGroup(RenderContext& context, const Job& job) {
		const auto group = groups.find(job.hash);
		if (group == groups.end() || group->second.members != job.group) return;
		group->second.working = false;
		dirty                 = true;
		bool good             = job.readable;
		for (const auto& source: job.group) {
			const auto found = entries.find(source);
			good = good && found != entries.end() && found->second.state == State::Known && found->second.hash == job.hash;
		}
		for (size_t i = 0; i < job.group.size(); i++) {
			const auto found = entries.find(job.group[i]);
			if (found == entries.end()) continue;
			auto& entry   = found->second;
			entry.reduced = {};
			entry.coarse  = {};
			if (good && !job.group_indices.empty()) {
				good = Store(context, entry.reduced, job.group[i].index_type, job.group_indices[i]);
			}
			if (good && !job.far_indices.empty()) {
				good = Store(context, entry.coarse, job.group[i].index_type, job.far_indices[i]);
			}
			if (good) entry.state = State::Reduced; // a count of zero: the whole list, in every pass
		}
		group->second.has_far = good && !job.far_indices.empty();
		if (good) return;
		// Whole in every pass. The group stays, so that it is not tried again before its data changes.
		for (const auto& source: job.group) {
			const auto found = entries.find(source);
			if (found == entries.end() || found->second.state != State::Reduced) continue;
			found->second.state   = State::Known;
			found->second.reduced = {};
			found->second.coarse  = {};
		}
	}

	// Between two frames: which surfaces are so small on the screen that the coarse lists do.
	void ApplyCoverage() {
		std::vector<Coverage> results;
		{
			const std::lock_guard lock(g_coverage_mutex);
			results.swap(g_coverage);
		}
		if (settings[3] <= 0) return;
		for (const auto& result: results) {
			const auto found = groups.find(result.key);
			if (found == groups.end() || found->second.open == 0 || found->second.counted != result.frame) continue;
			auto& group = found->second;
			group.open--;
			group.most = std::max(group.most, result.samples);
			if (group.open != 0 || flip - group.counted < CountFor) continue;
			const double triangles = group.members[0].index_count / 3.0;
			const double ratio     = static_cast<double>(group.most) / triangles * 100.0;
			// Finer at once, coarser only after two counts.
			// The error limit is a share of the surface's size, so it only stays below a pixel when the surface
			// is small on the screen, however many triangles it has.
			const double slack = group.far ? 1.5 : 1.0;
			const bool   small = ratio < static_cast<double>(settings[3]) * slack &&
			                   static_cast<double>(group.most) <= static_cast<double>(far_samples) * slack;
			if (group.far && !small) {
				finer++;
				if (group.most != UINT64_MAX) finer_most = std::max(finer_most, group.most);
			}
			group.small = small ? group.small + 1u : 0u;
			group.far   = group.small >= 2u || (group.far && small);
		}
	}

	// Which sizes may be reduced in the next frame, and work for the groups that are new.
	void Plan() {
		dirty   = false;
		planned = flip;
		for (auto& [count, size]: sizes) {
			size.usable = false;
			if (size.has_blocked && flip - size.blocked < Alive) continue;
			std::unordered_map<uint64_t, std::pair<uint8_t, std::vector<Source>>> found;
			bool settled = !size.lists.empty();
			for (const auto& source: size.lists) {
				const auto& entry = entries.at(source);
				if (flip - entry.used >= Alive) continue;
				if (entry.state != State::Known && entry.state != State::Reduced) {
					settled = false;
					break;
				}
				auto& [roles, members] = found[entry.hash];
				roles |= entry.roles;
				members.push_back(source);
			}
			if (!settled) continue;
			// A pass without its partner: the partner has other positions or is not a list at all.
			for (const auto& [hash, value]: found) {
				const auto roles = value.first;
				if (((roles & RoleDepth) != 0 && (roles & (RoleColor | RoleEqual)) == 0) ||
				    ((roles & RoleEqual) != 0 && (roles & RoleDepth) == 0)) {
					settled = false;
				}
			}
			if (!settled) continue;
			size.usable = true;
			for (const auto& [hash, value]: found) {
				const auto& members = value.second;
				auto&       group   = groups[hash];
				const bool  covered = std::ranges::all_of(members, [&](const Source& source) {
					return std::ranges::find(group.members, source) != group.members.end();
				});
				if (covered) {
					size.usable = size.usable && !group.working;
					continue;
				}
				size.usable = false;
				if (group.working) continue;
				const std::lock_guard lock(mutex);
				if (queue.size() >= MaxQueued) {
					dirty = true;
					continue;
				}
				for (const auto& source: members) entries.at(source).state = State::Known;
				group = {.members = members, .working = true};
				Job job {.options    = {.relative_error = static_cast<float>(settings[0]) / 10000.0f,
				                        .edge_error     = static_cast<float>(settings[2]) / 100.0f},
				         .generation = generation};
				job.want_far    = settings[3] != 0;
				job.far_options = {.relative_error = static_cast<float>(settings[4]) / 10000.0f,
				                   .edge_error     = 100.0f,
				                   .piece_error    = 0.1f,
				                   .whole_piece    = 0.0f,
				                   .turn_cosine    = 0.25f,
				                   .drop_pieces    = static_cast<float>(settings[5]) / 100.0f};
				job.hash  = hash;
				job.group = members;
				queue.push_back(std::move(job));
				wake.notify_one();
			}
		}
	}

	// Between two frames, so that the depth and the colour pass of one frame agree.
	void NextFrame(RenderContext& context, uint32_t now) {
		flip = now;
		if (scene_draws != 0) {
			fewest = std::min(fewest, scene_draws);
			most   = std::max(most, scene_draws);
		}
		scene_draws = 0;
		std::erase_if(retired, [&](const auto& old) { return context.GetCommandScheduler().IsFree(old.first); });
		static const auto error  = Setting("KYTY_AUTO_LOD_ERROR", 30);
		static const auto shadow = Setting("KYTY_AUTO_LOD_SHADOW_ERROR", 100);
		static const auto edge   = Setting("KYTY_AUTO_LOD_EDGE", 100);
		static const auto far_limit = Setting("KYTY_AUTO_LOD_FAR", 0);
		const std::array<int64_t, 6> wanted {LiveKnobs::Int("lod_err", error), LiveKnobs::Int("lod_shadow_err", shadow),
		                                     LiveKnobs::Int("lod_edge", edge), LiveKnobs::Int("lod_far", far_limit),
		                                     LiveKnobs::Int("lod_far_err", 200),
		                                     std::clamp<int64_t>(LiveKnobs::Int("lod_far_drop", 0), 0, 90)};
		far_samples = LiveKnobs::Int("lod_far_px", 1000);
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
			if (job.generation != generation) continue;
			if (!job.group.empty()) {
				FinishGroup(context, job);
				continue;
			}
			const auto found = entries.find(job.source);
			if (found == entries.end()) continue;
			auto& entry        = found->second;
			if (job.source.reorder && job.readable) {
				const auto triangles = job.source.index_count / 3.0;
				sorted += triangles;
				runs_before += triangles * job.runs_before;
				runs_after += triangles * (job.indices.empty() ? job.runs_before : job.runs_after);
			}
			entry.vertex_begin = job.vertex_begin;
			entry.vertex_bytes = job.vertex_bytes;
			if (!job.source.shadow && !job.source.reorder) {
				entry.hash  = job.hash;
				entry.state = job.readable ? State::Known : State::Full;
				dirty       = true;
				continue;
			}
			entry.state = job.readable && !job.indices.empty() &&
			                      Store(context, entry.reduced, job.source.index_type, job.indices)
			                  ? State::Reduced
			                  : State::Full;
		}
		ApplyCoverage();
		if (dirty || flip - planned >= 30u) Plan();
		if (now - reported >= 300u) {
			reported = now;
			size_t reduced = 0, full = 0, usable = 0;
			for (const auto& [count, size]: sizes) usable += size.usable;
			for (const auto& [source, entry]: entries) {
				reduced += entry.state == State::Reduced;
				full += entry.state == State::Full;
			}
			Log::PrintfAlways("[AUTO_LOD] lists=%zu reduced=%zu full=%zu sizes=%zu usable=%zu groups=%zu chunks=%zu draws=%llu indices=%llu of %llu\n",
			                  entries.size(), reduced, full, sizes.size(), usable, groups.size(), chunks.size(), static_cast<unsigned long long>(draws),
			                  static_cast<unsigned long long>(drawn), static_cast<unsigned long long>(original));
			if (settings[3] != 0) {
				size_t with = 0, far = 0;
				for (const auto& [hash, group]: groups) with += group.has_far, far += group.has_far && group.far;
				Log::PrintfAlways("[AUTO_LOD] far: surfaces with a coarse list=%zu, small on the screen=%zu, coarse draws=%llu, finer again: came into view=%llu counted=%llu (most samples %llu), scene draws in a frame %u to %u\n",
				                  with, far, static_cast<unsigned long long>(far_draws), static_cast<unsigned long long>(returned),
				                  static_cast<unsigned long long>(finer), static_cast<unsigned long long>(finer_most), fewest, most);
				fewest = UINT32_MAX;
				most   = 0;
				far_draws = returned = finer = finer_most = 0;
			}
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
		           uint64_t {source.position_count - 1u} * source.position_stride + PositionBytes(source)))) {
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

namespace {

int64_t Minimum() {
	static const auto minimum = Setting("KYTY_AUTO_LOD_MIN", 600);
	return LiveKnobs::Int("lod_min", minimum);
}

} // namespace

void Cache::KeepWhole(uint32_t index_count) {
	if (index_count < Minimum()) return;
	if (!m_impl) m_impl = std::make_unique<Impl>();
	auto& size       = m_impl->sizes[index_count];
	size.blocked     = m_impl->flip;
	size.has_blocked = true;
	size.usable      = false;
}

Reduced Cache::Find(RenderContext& context, const Source& guest, Role role) {
	const bool scene = !guest.reorder && !guest.shadow;
	if (scene && (guest.index_count % 3 != 0 || guest.position_count == 0 ||
	              guest.position_stride < PositionBytes(guest))) {
		KeepWhole(guest.index_count);
		return {};
	}
	if (guest.index_count < Minimum() || guest.index_count % 3 != 0 ||
	    (!guest.reorder &&
	     (guest.position_count == 0 || guest.position_stride < PositionBytes(guest)))) {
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
	const auto [slot, added] = impl.entries.try_emplace(source);
	auto&      entry         = slot->second;
	Impl::Size* size         = scene ? &impl.sizes[source.index_count] : nullptr;
	if (scene) {
		// Not seen for a while, or in a new role: the plan did not count it.
		if (added) size->lists.push_back(source);
		if (added || (entry.roles & role) == 0 || impl.flip - entry.used >= Impl::Alive) {
			impl.dirty   = true;
			size->usable = false;
		}
		impl.scene_draws++;
		entry.roles |= role;
		entry.used = impl.flip;
	}
	impl.draws++;
	impl.original += source.index_count;
	impl.drawn += source.index_count;
	using State = Impl::State;
	if (entry.state == State::Waiting) {
		if (static_cast<int32_t>(impl.flip - entry.retry) >= 0 || entry.retry == 0) impl.Start(context, source, entry);
		return {};
	}
	if (entry.state != State::Reduced && entry.state != State::Known) return {};
	if (impl.Changed(source, entry)) {
		if (scene) {
			size->usable = false;
			impl.dirty   = true;
			impl.groups.erase(entry.hash);
		}
		// Data that keeps changing is left alone.
		entry.state = ++entry.changes >= Impl::MaxChanges ? State::Full : State::Waiting;
		entry.retry = impl.flip + 30u;
		return {};
	}
	if (scene && (!size->usable || entry.state != State::Reduced)) return {};
	auto result = entry.reduced;
	if (scene && entry.coarse.count != 0 && impl.settings[3] != 0) {
		const auto found = impl.groups.find(entry.hash);
		if (found != impl.groups.end()) {
			auto& group = found->second;
			// The first draw after a frame without one, before any pass chose a list: it may be anywhere now.
			if (impl.flip - group.seen >= 2u && group.far) {
				group.far   = false;
				group.small = 0;
				impl.returned++;
			}
			group.seen = impl.flip;
			if (group.far || impl.settings[3] < 0) {
				result = entry.coarse;
				impl.far_draws++;
			}
			// All draws of one frame are counted: one of them alone says nothing of the others. Its own depth
			// pass does not count, the colour is what is seen.
			if (impl.settings[3] > 0 && role != RoleDepth) {
				const uint32_t since = impl.flip - group.counted;
				if (group.counted == 0 || (group.open == 0 && since >= (group.far ? Impl::CountFar : Impl::CountEvery + entry.hash % 4u)) ||
				    since > Impl::CountLost) {
					group.counted = impl.flip;
					group.open    = 0;
					group.most    = 0;
				}
				if (impl.flip - group.counted < Impl::CountFor) {
					group.open++;
					result.coverage_key = entry.hash;
					result.coverage_frame = group.counted;
				}
			}
		}
	}
	if (result.count != 0) impl.drawn -= source.index_count - result.count;
	return result;
}

} // namespace Libs::Graphics::AutoLod
