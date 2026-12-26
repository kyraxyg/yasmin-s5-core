#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_PACKEDVARYINGHINTS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_PACKEDVARYINGHINTS_H_

#include "graphics/host_gpu/renderer/liveKnobs.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

// Packed varyings: which vertex shader variant a (vertex, pixel) pair ends up with. The variant is
// only known once the pixel shader is, so every draw of such a pair used to request its programs
// twice, and the second vertex request walked its resources inline on the thread that records the
// frame. The hint lets the first request (and the front's walk jobs) ask for the right variant.
//
// A hint is only a guess: the caller compares it with the pixel shader it got (Matches) and falls
// back to the two-step request when it differs. Pairs that cannot use packed varyings are never
// remembered.
namespace Libs::Graphics::PackedVaryings {

// Live knob vary_hint=0 turns the hints off.
[[nodiscard]] inline bool HintsEnabled() { return LiveKnobs::Int("vary_hint", 1) != 0; }

// Whether `request` is what the pixel shader's `varyings` ask for (never for an empty list).
template <typename Request, typename Varyings>
[[nodiscard]] bool Matches(const Request& request, const Varyings& varyings) {
	if (varyings.empty() || request.count != varyings.size()) return false;
	for (std::size_t i = 0; i < varyings.size(); i++) {
		const auto& entry   = request.entries[i];
		const auto& varying = varyings[i];
		if (entry.source_location != varying.source_location ||
		    entry.source_component != varying.source_component ||
		    entry.bit_offset != varying.bit_offset || entry.bit_count != varying.bit_count ||
		    entry.format != static_cast<uint8_t>(varying.format) ||
		    entry.location != varying.location || entry.component != varying.component ||
		    (entry.flat != 0) != varying.flat) {
			return false;
		}
	}
	return true;
}

// Written by the thread that owns the program cache, read by it and by the front.
template <typename Request>
class Hints {
public:
	// Copies the pair's request to `out`; false (and `out` untouched) when none is known.
	[[nodiscard]] bool Find(uint64_t vertex_hash, uint64_t pixel_hash, Request& out) const {
		const std::shared_lock lock(m_mutex);
		const auto             it = m_requests.find(Key {vertex_hash, pixel_hash});
		if (it == m_requests.end()) return false;
		out.count = it->second.count;
		for (uint32_t i = 0; i < out.count; i++) out.entries[i] = it->second.entries[i];
		return true;
	}
	void Remember(uint64_t vertex_hash, uint64_t pixel_hash, const Request& request) {
		if (request.count == 0) return;
		const std::unique_lock lock(m_mutex);
		m_requests.insert_or_assign(Key {vertex_hash, pixel_hash}, request);
	}
	void Forget(uint64_t vertex_hash, uint64_t pixel_hash) {
		const std::unique_lock lock(m_mutex);
		m_requests.erase(Key {vertex_hash, pixel_hash});
	}

private:
	struct Key {
		uint64_t vertex = 0;
		uint64_t pixel  = 0;
		bool     operator==(const Key&) const = default;
	};
	struct KeyHash {
		std::size_t operator()(const Key& key) const {
			return static_cast<std::size_t>(key.vertex ^ (key.pixel * 0x9e3779b97f4a7c15ull));
		}
	};
	mutable std::shared_mutex                 m_mutex;
	std::unordered_map<Key, Request, KeyHash> m_requests;
};

} // namespace Libs::Graphics::PackedVaryings

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_PACKEDVARYINGHINTS_H_
