#include "graphics/host_gpu/renderer/upscaleProbe.h"

#include "common/perfWaits.h"
#include "graphics/host_gpu/renderer/colorRenderTarget.h"
#include "graphics/host_gpu/renderer/depthRenderTarget.h"
#include "graphics/host_gpu/renderer/pipeline/descriptors.h"
#include "graphics/host_gpu/renderer/upscaleProbePolicy.h"
#include "graphics/shader/shader.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fmt/format.h>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(__ANDROID__)
#include <dlfcn.h>
#endif

namespace Libs::Graphics::UpscaleProbe {

namespace {

constexpr size_t MaxDispatchWords = 512;
constexpr size_t MaxDrawWords     = 256;
constexpr size_t MaxCodeWords     = 16384;

struct State {
	std::mutex mutex;
	std::FILE* file        = std::fopen("_upscale_probe.txt", "w");
	size_t     file_bytes  = 0;
	size_t     shot_bytes  = 0;
	size_t     skipped     = 0;
	uint32_t   ordinal     = 0;
	std::unordered_map<uint64_t, std::vector<uint32_t>> code;
	std::unordered_set<uint64_t> used;    // shaders of recorded passes whose code is not written yet
	std::unordered_set<uint64_t> written;
	// Draws already listed in this flip: vertex shader, pixel shader, first target, depth.
	std::map<std::tuple<uint64_t, uint64_t, uint64_t, uint64_t>, uint32_t> draws;
};

std::atomic<uint64_t> g_flip {0};
std::atomic<uint32_t> g_shot {0};

State& Get() {
	static auto* state = new State; // used until the process ends
	return *state;
}

void Write(State& s, const std::string& text) {
	if (s.file == nullptr) return;
	std::fwrite(text.data(), 1, text.size(), s.file);
	s.file_bytes += text.size();
}

void WritePass(State& s, const std::string& text) {
	if (!Policy::MayWritePass(s.shot_bytes, s.file_bytes, text.size())) {
		s.skipped++;
		return;
	}
	Write(s, text);
	s.shot_bytes += text.size();
}

std::string Hex(std::span<const uint32_t> words) {
	std::string out;
	out.reserve(words.size() * 9);
	for (const auto word: words) fmt::format_to(std::back_inserter(out), "{:x} ", word);
	return out;
}

const char* StageName(ShaderType stage) {
	switch (stage) {
		case ShaderType::Compute: return "CS";
		case ShaderType::Pixel: return "PS";
		case ShaderType::Vertex: return "VS";
		case ShaderType::Mesh: return "MS";
		default: return "other";
	}
}

std::string Image(const char* kind, const TextureCache::ImageDesc& desc) {
	const auto& info = desc.info;
	return fmt::format("  {} addr={:x} size={:x} {}x{}x{} levels={} layers={} {}\n", kind, info.data.address,
	                   info.data.size, info.extent.width, info.extent.height, info.extent.depth,
	                   info.resources.levels, info.resources.layers, vk::to_string(info.pixel_format));
}

std::string Stage(const PreparedBindings& bindings, size_t max_words) {
	const auto& program  = *bindings.runtime->program;
	const auto& snapshot = *bindings.runtime->resources;
	std::string out      = fmt::format(" {} {:016x}\n", StageName(program.stage), program.shader_hash);
	for (const auto& image: bindings.images) {
		if (image.desc.info.data.address == 0) {
			out += "  empty\n";
			continue;
		}
		out += Image(image.desc.type == TextureCache::BindingType::Storage ? "storage" : "sampled", image.desc);
	}
	out += "  user " + Hex(bindings.shader_data) + "\n";
	const std::span<const uint32_t> constants(snapshot.flattened_srt);
	out += fmt::format("  const n={} native={} ", constants.size(), snapshot.native_srt != nullptr) +
	       Hex(constants.first(std::min(constants.size(), max_words))) + "\n";
	return out;
}

// The public FastRPC query of the vendor's libcdsprpc.so. Only asks; no code runs on the NPU.
std::string DescribeNpu() {
#if defined(__ANDROID__)
	void* library = dlopen("libcdsprpc.so", RTLD_NOW | RTLD_LOCAL);
	if (library == nullptr) {
		const char* error = dlerror();
		return fmt::format("npu: no access: {}\n", error != nullptr ? error : "unknown");
	}
	auto* control = reinterpret_cast<int (*)(uint32_t, void*, uint32_t)>(dlsym(library, "remote_handle_control"));
	if (control == nullptr) {
		return "npu: library without remote_handle_control\n";
	}
	struct Capability {
		uint32_t domain;
		uint32_t attribute;
		uint32_t value;
	};
	constexpr uint32_t GetDspInfo = 2;
	constexpr uint32_t ComputeDsp = 3;
	std::string        out        = "npu: library loaded;";
	for (uint32_t attribute = 0; attribute < 10; attribute++) {
		Capability query {ComputeDsp, attribute, 0};
		const int  result = control(GetDspInfo, &query, sizeof(query));
		out += fmt::format(" a{}={:x}({:x})", attribute, query.value, static_cast<uint32_t>(result));
	}
	return out + "\n"; // a1: unsigned modules allowed, a6: Hexagon version (79 on Snapdragon 8 Elite)
#else
	return "npu: not Android\n";
#endif
}

void WriteCode(State& s) {
	for (const auto hash: s.used) {
		if (s.written.contains(hash)) continue;
		const auto found = s.code.find(hash);
		if (found == s.code.end()) {
			Write(s, fmt::format("code {:016x} missing\n", hash));
			s.written.insert(hash);
			continue;
		}
		const auto text = fmt::format("code {:016x} words={} {}\n", hash, found->second.size(), Hex(found->second));
		if (!Policy::MayWriteCode(s.file_bytes, text.size())) continue;
		Write(s, text);
		s.written.insert(hash);
	}
	s.used.clear();
}

} // namespace

bool Enabled() {
	static const bool enabled = Policy::Wanted(std::getenv("KYTY_UPSCALE_PROBE"));
	return enabled;
}

void OnFlip() {
	if (!Enabled()) return;
	const auto flip   = g_flip.fetch_add(1, std::memory_order_relaxed) + 1;
	static Policy policy; // flips come from one thread
	static const auto start = std::chrono::steady_clock::now();
	const std::chrono::duration<double> seconds = std::chrono::steady_clock::now() - start;
	const auto shot   = policy.Shot(flip, seconds.count());
	const auto before = g_shot.load(std::memory_order_relaxed);
	if (flip != 1 && shot == 0 && before == 0) return;

	auto&           s = Get();
	std::lock_guard lock(s.mutex);
	if (flip == 1) {
		const auto npu = DescribeNpu();
		Write(s, npu);
		Common::PerfStats::EmitLine("[upscale-probe] " + npu.substr(0, npu.size() - 1));
	}
	for (const auto& [key, count]: s.draws) {
		if (count > 1) {
			WritePass(s, fmt::format("repeat VS={:016x} PS={:016x} rt={:x} depth={:x} draws={}\n", std::get<0>(key),
			                         std::get<1>(key), std::get<2>(key), std::get<3>(key), count));
		}
	}
	s.draws.clear();
	if (shot != 0) {
		if (shot != before) s.shot_bytes = 0;
		WritePass(s, fmt::format("== shot {} flip {} t={:.1f}s\n", shot, flip, seconds.count()));
		s.ordinal = 0;
	} else if (before != 0) {
		WriteCode(s);
		const auto line = fmt::format("[upscale-probe] shot {} done, {} KiB, {} passes over the size limit", before,
		                              s.file_bytes / 1024, s.skipped);
		Write(s, line + "\n");
		Common::PerfStats::EmitLine(line);
	}
	if (s.file != nullptr) std::fflush(s.file);
	g_shot.store(shot, std::memory_order_relaxed);
}

void RememberCode(uint64_t hash, std::span<const uint32_t> code) {
	if (!Enabled()) return;
	auto& s = Get();
	{
		std::lock_guard lock(s.mutex);
		if (s.code.contains(hash)) return;
	}
	// Reading guest memory can fault, and the fault handler waits for the record thread, which takes
	// this lock too: copy without it.
	const auto            kept = code.first(std::min(code.size(), MaxCodeWords));
	std::vector<uint32_t> copy(kept.begin(), kept.end());
	std::lock_guard       lock(s.mutex);
	s.code.try_emplace(hash, std::move(copy));
}

void OnDispatch(const PreparedBindings& bindings, uint32_t x, uint32_t y, uint32_t z) {
	if (!Enabled() || g_shot.load(std::memory_order_relaxed) == 0) return;
	auto&           s = Get();
	std::lock_guard lock(s.mutex);
	s.used.insert(bindings.runtime->program->shader_hash);
	WritePass(s, fmt::format("#{} dispatch {}x{}x{}\n", ++s.ordinal, x, y, z) + Stage(bindings, MaxDispatchWords));
}

void OnDraw(std::span<PreparedBindings* const> stages, std::span<const RenderColorInfo> colors,
            const RenderDepthInfo& depth, uint32_t vertices) {
	if (!Enabled() || g_shot.load(std::memory_order_relaxed) == 0) return;
	auto&           s = Get();
	std::lock_guard lock(s.mutex);
	uint64_t        vertex = 0;
	uint64_t        pixel  = 0;
	for (const auto* stage: stages) {
		const auto& program = *stage->runtime->program;
		s.used.insert(program.shader_hash);
		(program.stage == ShaderType::Pixel ? pixel : vertex) = program.shader_hash;
	}
	const auto target = colors.empty() ? 0 : colors[0].desc.info.data.address;
	const auto zbuf   = depth.desc.info.data.address;
	s.ordinal++;
	if (++s.draws[{vertex, pixel, target, zbuf}] != 1) return;
	std::string text = fmt::format("#{} draw vertices={}\n", s.ordinal, vertices);
	for (const auto& color: colors) {
		text += Image(fmt::format("target{}", color.target_slot).c_str(), color.desc);
	}
	if (zbuf != 0) text += Image(depth.depth_write_enable ? "depth-write" : "depth-read", depth.desc);
	for (const auto* stage: stages) text += Stage(*stage, MaxDrawWords);
	WritePass(s, text);
}

} // namespace Libs::Graphics::UpscaleProbe
