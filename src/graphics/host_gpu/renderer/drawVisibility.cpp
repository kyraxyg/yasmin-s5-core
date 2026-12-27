#include "graphics/host_gpu/renderer/drawVisibility.h"

#include <algorithm>

namespace Libs::Graphics {

namespace {
// A key that was not drawn for this many frames starts anew: it may stand elsewhere now.
constexpr uint32_t kForgetFrames = 2;
// Results that do not come back within this many frames are given up.
constexpr uint32_t kLostFrames = 32;
constexpr uint32_t kPurgeEvery = 512;
} // namespace

DrawVisibility& DrawVisibility::Instance() {
	static DrawVisibility instance;
	return instance;
}

void DrawVisibility::ResetTotals() noexcept {
	m_totals = {};
}

void DrawVisibility::Deliver(const std::vector<Result>& results) {
	if (results.empty()) return;
	const std::lock_guard lock(m_mutex);
	m_delivered.insert(m_delivered.end(), results.begin(), results.end());
}

void DrawVisibility::Apply(const Result& result) {
	const auto found = m_entries.find(result.key);
	if (found == m_entries.end()) return;
	auto& entry = found->second;
	if (entry.wanted == 0 || entry.asked != result.frame) return;
	entry.known++;
	entry.most = std::max(entry.most, result.samples);
}

void DrawVisibility::BeginFrame(uint32_t frame) {
	m_frame   = frame;
	m_started = true;
	{
		const std::lock_guard lock(m_mutex);
		m_taken.swap(m_delivered);
	}
	for (const auto& result: m_taken) Apply(result);
	m_taken.clear();
	if (frame % kPurgeEvery == 0) {
		std::erase_if(m_entries, [&](const auto& item) { return frame - item.second.seen > kPurgeEvery; });
	}
}

DrawVisibility::Answer DrawVisibility::Ask(uint64_t key, uint32_t frame, const Policy& policy, Kind kind,
                                           uint64_t elements) {
	if (!m_started || frame != m_frame) BeginFrame(frame);
	auto& totals = m_totals[static_cast<size_t>(kind)];
	totals.draws++;
	totals.elements += elements;

	auto& entry = m_entries[key];
	if (entry.seen == 0 || frame - entry.seen > kForgetFrames) entry = {};
	entry.seen = frame;

	const auto count = [&](bool first) {
		if (first) {
			entry.asked  = frame;
			entry.wanted = 0;
			entry.known  = 0;
			entry.most   = 0;
		}
		entry.wanted++;
		totals.sampled++;
		return Answer {.skip = false, .sample = true};
	};
	// All draws of a key are counted in the same frame: one of them alone says nothing of the others.
	if (entry.wanted != 0 && entry.asked == frame) return count(false);

	if (entry.wanted != 0 && entry.known >= entry.wanted) {
		if (entry.most <= policy.samples) {
			entry.hidden++;
		} else {
			if (entry.hidden >= policy.confirm) totals.revealed++;
			entry.hidden = 0;
		}
		entry.result = entry.asked;
		entry.judged = true;
		entry.wanted = 0;
	} else if (entry.wanted != 0 && frame - entry.asked > kLostFrames) {
		entry = {.seen = frame};
	}

	const bool hidden = entry.judged && entry.hidden >= policy.confirm;
	if (entry.wanted == 0) {
		// Spread over the frames, so that not everything is counted in the same one.
		const uint32_t spread = static_cast<uint32_t>(key >> 40u);
		const uint32_t wait   = !entry.judged     ? 0
		                        : hidden          ? policy.every + spread % (policy.every / 2u + 1u)
		                        : entry.hidden != 0 ? 1
		                                          : policy.visible + spread % (policy.visible / 2u + 1u);
		if (!entry.judged || frame - entry.result >= wait) return count(true);
	}
	if (!hidden) return {};
	totals.hidden++;
	totals.hidden_elements += elements;
	return {.skip = policy.drop, .sample = false};
}

} // namespace Libs::Graphics
