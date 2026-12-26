#pragma once
// Forced into another test's source (program_codec_* targets): every plan that test extracts takes
// the disk round trip first, so its assertions check a decoded plan.
#include "graphics/shader/recompiler/ir/ProgramCodec.h"

#include <cstdio>
#include <cstdlib>

namespace Libs::Graphics::ShaderRecompiler::IR {

inline ResourcePlan RoundTripResourcePlan(const Program& program) {
	const auto fail = [](const char* text) {
		std::fprintf(stderr, "ProgramCodec round trip: %s\n", text);
		std::abort();
	};
	const auto           plan = ExtractResourcePlan(program);
	std::vector<uint8_t> bytes;
	EncodeResourcePlan(plan, bytes);
	ResourcePlan decoded;
	if (!DecodeResourcePlan(bytes, decoded)) fail("decode failed");
	std::vector<uint8_t> again;
	EncodeResourcePlan(decoded, again);
	if (again != bytes) fail("the second encoding differs");
	// What the decoder derived instead of reading.
	if (decoded.evaluation_value_count != plan.evaluation_value_count ||
	    decoded.resource_user_data_mask != plan.resource_user_data_mask ||
	    decoded.srt_has_nested_address != plan.srt_has_nested_address ||
	    decoded.srt_native_snapshot != plan.srt_native_snapshot ||
	    decoded.srt_native_leaf_slots != plan.srt_native_leaf_slots ||
	    decoded.srt_deferred_leaf_slots != plan.srt_deferred_leaf_slots ||
	    decoded.srt_direct_reads.size() != plan.srt_direct_reads.size() ||
	    decoded.srt_arithmetic.nodes.size() != plan.srt_arithmetic.nodes.size() ||
	    (decoded.srt_code == nullptr) != (plan.srt_code == nullptr) ||
	    (decoded.sole_write_descriptor.inst == nullptr) != (plan.sole_write_descriptor.inst == nullptr) ||
	    decoded.sole_write_descriptor.relative != plan.sole_write_descriptor.relative)
		fail("a derived field differs");
	auto left = plan.value_storage.begin();
	for (const auto& inst: decoded.value_storage) {
		uint32_t unused = 0;
		if (inst.EvaluationIndex(unused) != (left++)->EvaluationIndex(unused)) fail("evaluation slots differ");
	}
	for (size_t i = 0; i < plan.srt_direct_reads.size(); ++i) {
		const auto& a = plan.srt_direct_reads[i];
		const auto& b = decoded.srt_direct_reads[i];
		if ((a.inst == nullptr) != (b.inst == nullptr) || a.relative != b.relative ||
		    a.user_pair != b.user_pair || a.result_slot != b.result_slot || a.run_length != b.run_length ||
		    a.clean_run_length != b.clean_run_length || a.low_slot != b.low_slot || a.high_slot != b.high_slot)
			fail("direct reads differ");
	}
	// A cut or altered file is refused, not trusted (the store also checks a hash).
	ResourcePlan cut;
	for (size_t size = 0; size < bytes.size(); size += bytes.size() / 13 + 1) {
		if (DecodeResourcePlan(std::span(bytes).first(size), cut)) fail("accepted a cut plan");
	}
	return decoded;
}

} // namespace Libs::Graphics::ShaderRecompiler::IR

#define ExtractResourcePlan RoundTripResourcePlan
