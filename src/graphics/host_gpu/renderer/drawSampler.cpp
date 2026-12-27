#include "graphics/host_gpu/renderer/drawSampler.h"

#include "common/logging/log.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/autoLod.h"
#include "graphics/host_gpu/renderer/liveKnobs.h"
#include "graphics/host_gpu/renderer/masterSemaphore.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace Libs::Graphics {

namespace {
thread_local VisibilityTicket t_ticket;

// Command buffers that still get a pool after the last draw that asked for one.
constexpr uint32_t kIdleBuffers = 64;
} // namespace

DrawSampler::Scope::Scope(const VisibilityTicket& ticket) noexcept: m_ticket(ticket) {
	if (ticket.Active()) t_ticket = ticket;
}

DrawSampler::Scope::~Scope() {
	if (!m_ticket.Active()) return;
	if (t_ticket.Active()) GiveUp(t_ticket);
	t_ticket = {};
}

VisibilityTicket DrawSampler::Take() noexcept {
	const auto ticket = t_ticket;
	if (ticket.Active()) t_ticket = {};
	return ticket;
}

void DrawSampler::GiveUp(const VisibilityTicket& ticket) {
	if (ticket.lod) {
		AutoLod::AddCoverage(ticket.key, ticket.frame, DrawVisibility::Unknown);
		return;
	}
	DrawVisibility::Instance().Deliver({{.key = ticket.key, .frame = ticket.frame, .samples = DrawVisibility::Unknown}});
	if (ticket.trace) DrawTrace::WriteSamples(ticket.frame, ticket.serial, DrawVisibility::Unknown);
}

DrawSampler::DrawSampler(GraphicContext& graphics, MasterSemaphore& master): m_graphics(graphics), m_master(master) {}

DrawSampler::~DrawSampler() {
	for (const auto pool: m_all) m_graphics.device.destroyQueryPool(pool, nullptr);
}

void DrawSampler::Begin(vk::CommandBuffer buffer) {
	if (!m_pending.empty()) Collect();
	if (m_idle >= kIdleBuffers) return;
	m_idle++;
	Pool pool;
	if (!m_free.empty()) {
		pool = m_free.back();
		m_free.pop_back();
	} else if (m_all.size() < MaxPools) {
		vk::QueryPoolCreateInfo info {};
		info.queryType  = vk::QueryType::eOcclusion;
		info.queryCount = Queries;
		if (m_graphics.device.createQueryPool(&info, nullptr, &pool.pool) != vk::Result::eSuccess) return;
		m_all.push_back(pool.pool);
	}
	if (!pool.pool) return;
	if (pool.used != 0) buffer.resetQueryPool(pool.pool, 0, pool.used);
	pool.used      = 0;
	m_current      = {};
	m_current.pool = pool;
}

bool DrawSampler::BeginDraw(vk::CommandBuffer buffer, const VisibilityTicket& ticket) {
	m_idle = 0;
	if (!m_current.pool.pool || m_current.draws.size() == Queries) {
		GiveUp(ticket);
		return false;
	}
	buffer.beginQuery(m_current.pool.pool, static_cast<uint32_t>(m_current.draws.size()),
	                  m_graphics.occlusion_query_precise_enabled ? vk::QueryControlFlags {vk::QueryControlFlagBits::ePrecise}
	                                                             : vk::QueryControlFlags {});
	m_current.draws.push_back(ticket);
	return true;
}

void DrawSampler::EndDraw(vk::CommandBuffer buffer) {
	buffer.endQuery(m_current.pool.pool, static_cast<uint32_t>(m_current.draws.size() - 1u));
}

void DrawSampler::Submitted(uint64_t tick) {
	if (!m_current.pool.pool) return;
	if (m_current.draws.empty()) {
		m_free.push_back(m_current.pool);
	} else {
		m_current.pool.used = static_cast<uint32_t>(m_current.draws.size());
		m_current.tick      = tick;
		m_pending.push_back(std::move(m_current));
	}
	m_current = {};
}

void DrawSampler::Collect() {
	std::vector<uint64_t>               samples;
	std::vector<DrawVisibility::Result> results;
	while (!m_pending.empty() && m_master.IsFree(m_pending.front().tick)) {
		auto& recording = m_pending.front();
		samples.assign(recording.draws.size(), 0);
		const bool read = m_graphics.device.getQueryPoolResults(
		                      recording.pool.pool, 0, static_cast<uint32_t>(samples.size()),
		                      samples.size() * sizeof(uint64_t), samples.data(), sizeof(uint64_t),
		                      vk::QueryResultFlagBits::e64) == vk::Result::eSuccess;
		for (size_t i = 0; i < samples.size(); i++) {
			const auto& ticket = recording.draws[i];
			const auto  count  = read ? samples[i] : DrawVisibility::Unknown;
			if (ticket.lod) {
				AutoLod::AddCoverage(ticket.key, ticket.frame, count);
				continue;
			}
			results.push_back({.key = ticket.key, .frame = ticket.frame, .samples = count});
			if (ticket.trace) DrawTrace::WriteSamples(ticket.frame, ticket.serial, count);
		}
		m_free.push_back(recording.pool);
		m_pending.pop_front();
	}
	DrawVisibility::Instance().Deliver(results);
}

namespace DrawTrace {

namespace {
struct Files {
	std::FILE* draws   = nullptr;
	std::FILE* samples = nullptr;
};

const char* Path() {
	static const char* path = [] {
		const char* value = std::getenv("KYTY_DRAW_TRACE");
		return value != nullptr && *value != '\0' ? value : nullptr;
	}();
	return path;
}

Files& Open() {
	static Files files = [] {
		Files       open;
		const auto  name = std::string(Path());
		open.draws       = std::fopen(name.c_str(), "wb");
		open.samples     = std::fopen((name + ".samples").c_str(), "wb");
		if (open.draws != nullptr) std::setvbuf(open.draws, nullptr, _IOFBF, 1u << 20u);
		Log::PrintfAlways("[draw-trace] %s: %s\n", name.c_str(),
		                  open.draws != nullptr && open.samples != nullptr ? "open" : "cannot be written");
		return open;
	}();
	return files;
}

std::mutex g_mutex; // the record thread writes; a second one only without the pipeline
} // namespace

bool Enabled() {
	return Path() != nullptr;
}

bool WantsFrame(uint32_t frame) {
	static int64_t  asked = 0;
	static uint32_t first = 0, end = 0;
	const auto      now   = LiveKnobs::Int("draw_trace", 0);
	if (now != asked) {
		asked = now;
		first = frame + 1u;
		end   = now > 0 ? first + static_cast<uint32_t>(std::min<int64_t>(now, 256)) : first;
	}
	return frame >= first && frame < end;
}

void Write(const Draw& draw, std::span<const Piece> pieces) {
	const std::lock_guard        lock(g_mutex);
	auto&                        files = Open();
	static std::vector<uint32_t> words;
	if (files.draws == nullptr) return;
	words.clear();
	const auto put   = [&](uint32_t value) { words.push_back(value); };
	const auto put64 = [&](uint64_t value) {
		put(static_cast<uint32_t>(value));
		put(static_cast<uint32_t>(value >> 32u));
	};
	put(0x31525444u); // "DTR1"
	put(0);           // words of the record, below
	put(draw.frame);
	put(draw.serial);
	put64(draw.vertex_shader);
	put64(draw.pixel_shader);
	put64(draw.index_address);
	put(draw.index_count);
	put(draw.instance_count);
	put(static_cast<uint32_t>(draw.vertex_offset));
	put(draw.first_instance);
	put64(draw.depth_address);
	put64(draw.color_address);
	put(draw.width);
	put(draw.height);
	put(draw.colors);
	put(draw.depth_flags);
	put(draw.kind);
	put(draw.depth_slice);
	put(draw.object_id);
	for (const float value: draw.viewport) {
		uint32_t bits = 0;
		std::memcpy(&bits, &value, sizeof(bits));
		put(bits);
	}
	put(static_cast<uint32_t>(pieces.size()));
	for (const auto& piece: pieces) {
		put(piece.kind);
		put64(piece.address);
		put(static_cast<uint32_t>(piece.words.size()));
		words.insert(words.end(), piece.words.begin(), piece.words.end());
	}
	words[1] = static_cast<uint32_t>(words.size());
	std::fwrite(words.data(), sizeof(uint32_t), words.size(), files.draws);
}

void WriteSamples(uint32_t frame, uint32_t serial, uint64_t samples) {
	const std::lock_guard lock(g_mutex);
	auto&                 files = Open();
	if (files.samples == nullptr) return;
	const std::array<uint32_t, 4> words {frame, serial, static_cast<uint32_t>(samples),
	                                     static_cast<uint32_t>(samples >> 32u)};
	std::fwrite(words.data(), sizeof(uint32_t), words.size(), files.samples);
	static uint32_t written = 0;
	if (++written % 2048u == 0) {
		std::fflush(files.samples);
		if (files.draws != nullptr) std::fflush(files.draws);
	}
}

} // namespace DrawTrace

} // namespace Libs::Graphics
