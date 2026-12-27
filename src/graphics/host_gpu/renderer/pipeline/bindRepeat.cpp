#include "graphics/host_gpu/renderer/pipeline/bindRepeat.h"

#include "common/logging/log.h"
#include "graphics/host_gpu/renderer/liveKnobs.h"

#include <cstdlib>
#include <fmt/format.h>
#include <unordered_map>
#include <vector>
#include <xxhash.h>

namespace Libs::Graphics::BindRepeat {

namespace {

using ShaderRecompiler::IR::DescriptorValue;

uint64_t Hash(const std::vector<DescriptorValue>& values, uint64_t seed) {
	static_assert(sizeof(DescriptorValue) == 9 * sizeof(uint32_t)); // no padding to hash
	return XXH3_64bits_withSeed(values.data(), values.size() * sizeof(DescriptorValue), seed);
}

uint64_t Hash(const std::vector<uint32_t>& values, uint64_t seed) {
	return XXH3_64bits_withSeed(values.data(), values.size() * sizeof(uint32_t), seed);
}

// The keys of one kind: in which frame each was last seen.
struct Kind {
	std::unordered_map<uint64_t, uint64_t> seen;
	std::unordered_map<const void*, uint64_t> last; // the program's previous key
	uint64_t previous_frame = 0;
	uint64_t this_frame     = 0;
	uint64_t previous_use   = 0;

	void Note(const void* program, uint64_t key, uint64_t frame) {
		auto& use = last[program];
		if (use == key) previous_use++;
		use                     = key;
		const auto [it, is_new] = seen.try_emplace(key, frame);
		if (!is_new) {
			if (it->second == frame) this_frame++;
			else if (it->second + 1 == frame) previous_frame++;
			it->second = frame;
		}
	}
	std::string Take(const char* name, double frames) {
		auto text = fmt::format(" {}: earlier_this_frame={:.0f} previous_frame={:.0f} programs_last={:.0f}", name,
		                        this_frame / frames, previous_frame / frames, previous_use / frames);
		previous_frame = this_frame = previous_use = 0;
		if (seen.size() > 400000) seen.clear();
		return text;
	}
};

} // namespace

bool Enabled() {
	static const int64_t start = [] {
		const char* value = std::getenv("KYTY_BIND_REPEAT");
		return value != nullptr ? std::strtoll(value, nullptr, 10) : 0ll;
	}();
	return LiveKnobs::Int("bind_repeat", start) != 0;
}

void Note(const void* program, const ShaderRecompiler::IR::ResourceSnapshot& resources, uint64_t frame) {
	static Kind     images, buffers, all;
	static uint64_t first_frame = frame;
	static uint64_t stages      = 0;
	static uint64_t image_count = 0;
	constexpr uint64_t kFrames = 30;
	if (frame >= first_frame + kFrames) {
		const auto frames = static_cast<double>(frame - first_frame);
		Log::WriteToConsoleAndLog(fmt::format("[BIND_REPEAT] per frame: stages={:.0f} images={:.0f} |{} |{} |{}\n",
		                                      stages / frames, image_count / frames, images.Take("images", frames),
		                                      buffers.Take("buffers", frames), all.Take("all", frames)));
		first_frame = frame;
		stages = image_count = 0;
	}
	stages++;
	image_count += resources.images.size();
	const auto seed   = reinterpret_cast<uintptr_t>(program);
	const auto image  = Hash(resources.samplers, Hash(resources.images, seed));
	const auto buffer = Hash(resources.buffers, seed);
	images.Note(program, image, frame);
	buffers.Note(program, buffer, frame);
	all.Note(program, Hash(resources.flattened_srt, Hash(resources.user_data, image ^ (buffer * 0x9e3779b97f4a7c15ull))),
	         frame);
}

} // namespace Libs::Graphics::BindRepeat
