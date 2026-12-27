#include "graphics/host_gpu/renderer/primCounter.h"

#include "common/logging/log.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/liveKnobs.h"
#include "graphics/host_gpu/renderer/masterSemaphore.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdlib>
#include <cstring>

namespace Libs::Graphics {

namespace {
std::atomic<bool> g_supported {false};
} // namespace

void PrimCounter::SetSupported(bool supported) {
	g_supported.store(supported, std::memory_order_relaxed);
	if (!supported) Log::PrintfAlways("[gpu-prims] the device has no pipeline statistics queries\n");
}

PrimCounter::PrimCounter(GraphicContext& graphics, MasterSemaphore& master): m_graphics(graphics), m_master(master) {}

PrimCounter::~PrimCounter() {
	for (const auto pool: m_all) m_graphics.device.destroyQueryPool(pool, nullptr);
}

bool PrimCounter::Requested() {
	static const bool requested = [] {
		const char* value = std::getenv("KYTY_GPU_PRIMS");
		return value != nullptr && std::strcmp(value, "1") == 0;
	}();
	return requested;
}

void PrimCounter::Begin(vk::CommandBuffer buffer) {
	if (!Requested() || !g_supported.load(std::memory_order_relaxed)) return;
	Collect();
	if (LiveKnobs::Int("gpu_prims", 1) == 0) return;
	vk::QueryPool pool = nullptr;
	if (!m_free.empty()) {
		pool = m_free.back();
		m_free.pop_back();
	} else if (m_all.size() < 64u) {
		vk::QueryPoolCreateInfo info {};
		info.queryType          = vk::QueryType::ePipelineStatistics;
		info.queryCount         = Queries;
		info.pipelineStatistics = vk::QueryPipelineStatisticFlagBits::eInputAssemblyPrimitives |
		                          vk::QueryPipelineStatisticFlagBits::eClippingInvocations |
		                          vk::QueryPipelineStatisticFlagBits::eClippingPrimitives |
		                          vk::QueryPipelineStatisticFlagBits::eFragmentShaderInvocations;
		if (m_graphics.device.createQueryPool(&info, nullptr, &pool) != vk::Result::eSuccess) return;
		m_all.push_back(pool);
	}
	if (pool == nullptr) return;
	buffer.resetQueryPool(pool, 0, Queries);
	m_current      = {};
	m_current.pool = pool;
}

bool PrimCounter::BeginDraw(vk::CommandBuffer buffer, const Draw& draw) {
	if (m_current.pool == nullptr) return false;
	if (m_current.draws.size() == Queries) {
		m_skipped++;
		return false;
	}
	buffer.beginQuery(m_current.pool, static_cast<uint32_t>(m_current.draws.size()), {});
	m_current.draws.push_back(draw);
	return true;
}

void PrimCounter::EndDraw(vk::CommandBuffer buffer) {
	buffer.endQuery(m_current.pool, static_cast<uint32_t>(m_current.draws.size() - 1u));
}

void PrimCounter::Submitted(uint64_t tick) {
	if (m_current.pool == nullptr) return;
	m_current.tick = tick;
	m_pending.push_back(std::move(m_current));
	m_current = {};
}

void PrimCounter::Collect() {
	std::vector<std::array<uint64_t, Values>> values;
	while (!m_pending.empty() && m_master.IsFree(m_pending.front().tick)) {
		auto& recording = m_pending.front();
		values.resize(recording.draws.size());
		if (!values.empty() &&
		    m_graphics.device.getQueryPoolResults(recording.pool, 0, static_cast<uint32_t>(values.size()),
		                                          values.size() * sizeof(values[0]), values.data(), sizeof(values[0]),
		                                          vk::QueryResultFlagBits::e64) == vk::Result::eSuccess) {
			for (size_t i = 0; i < values.size(); i++) {
				const auto& draw = recording.draws[i];
				const auto [triangles, clip_in, clip_out, pixels] = values[i];
				auto& sum = m_sums[{draw.vertex_shader, draw.width, draw.height, draw.colors}];
				sum.draws++;
				sum.instances += draw.instances;
				sum.triangles += triangles;
				sum.clip_in += clip_in;
				sum.clip_out += clip_out;
				sum.pixels += pixels;
				if (clip_out == 0) {
					sum.unseen_draws++;
					sum.unseen_triangles += triangles;
				}
			}
		}
		m_free.push_back(recording.pool);
		m_pending.pop_front();
	}
	Report();
}

void PrimCounter::Report() {
	const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
	                     std::chrono::steady_clock::now().time_since_epoch())
	                     .count();
	if (m_reported_ns == 0) m_reported_ns = now;
	if (now - m_reported_ns < 5'000'000'000ll) return;
	const double seconds = static_cast<double>(now - m_reported_ns) / 1e9;
	m_reported_ns        = now;
	Sum total;
	std::vector<std::pair<std::tuple<uint64_t, uint32_t, uint32_t, uint32_t>, Sum>> order(m_sums.begin(), m_sums.end());
	m_sums.clear();
	for (const auto& [key, sum]: order) {
		total.draws += sum.draws;
		total.triangles += sum.triangles;
		total.clip_in += sum.clip_in;
		total.clip_out += sum.clip_out;
		total.unseen_draws += sum.unseen_draws;
		total.unseen_triangles += sum.unseen_triangles;
	}
	if (total.draws == 0) return;
	Log::PrintfAlways("[gpu-prims] %.1f s: draws=%" PRIu64 " triangles=%" PRIu64 " clip_in=%" PRIu64 " clip_out=%" PRIu64
	                  " unseen_draws=%" PRIu64 " unseen_triangles=%" PRIu64 " not_counted=%" PRIu64 "\n",
	                  seconds, total.draws, total.triangles, total.clip_in, total.clip_out, total.unseen_draws,
	                  total.unseen_triangles, m_skipped);
	m_skipped = 0;
	std::ranges::sort(order, [](const auto& a, const auto& b) { return a.second.triangles > b.second.triangles; });
	for (size_t i = 0; i < order.size() && i < 30u; i++) {
		const auto& [shader, width, height, colors] = order[i].first;
		const auto& sum                             = order[i].second;
		Log::PrintfAlways("[gpu-prims] vs=%016" PRIx64 " %ux%u c%u draws=%" PRIu64 " instances=%" PRIu64 " triangles=%" PRIu64
		                  " clip_in=%" PRIu64 " clip_out=%" PRIu64 " pixels=%" PRIu64 " unseen_draws=%" PRIu64
		                  " unseen_triangles=%" PRIu64 "\n",
		                  shader, width, height, colors, sum.draws, sum.instances, sum.triangles, sum.clip_in,
		                  sum.clip_out, sum.pixels, sum.unseen_draws, sum.unseen_triangles);
	}
}

} // namespace Libs::Graphics
