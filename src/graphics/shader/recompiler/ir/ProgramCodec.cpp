#include "graphics/shader/recompiler/ir/ProgramCodec.h"

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace Libs::Graphics::ShaderRecompiler::IR {

namespace {

// ---------------------------------------------------------------------------------------------
// Fields. Structured bindings fail to compile when the number of names differs from the number of
// fields, so a changed struct cannot be cached incompletely.

#define KYTY_CODEC_FIELDS(Type, ...)                                                                \
	template <typename Archive, typename T>                                                         \
	requires std::same_as<std::remove_const_t<T>, Type>                                             \
	void Fields(Archive& ar, T& object) {                                                           \
		auto& [__VA_ARGS__] = object;                                                               \
		ar.All(__VA_ARGS__);                                                                        \
	}

KYTY_CODEC_FIELDS(MemoryInfo, kind, resource, sampler, offset, secondary_offset, dmask, data_dwords,
                  data_bits, component_index, component_count, data_format, number_format,
                  image_sample_flags, image_dimension, image_address_components, address_is_full,
                  data_signed, typed, formatted, image_has_mip, image_r128, idxen, offen, coherent,
                  planning_only, scalar_glc, elided)
KYTY_CODEC_FIELDS(BufferResource, source, descriptor_index, first_use_pc, max_byte_extent,
                  written_begin, written_end, written_slack, written_dynamic, packed_stride,
                  descriptor_format, descriptor_swizzle, chunk_bytes, chunk_count, image_alias, read,
                  written, atomic, ordered_access, formatted, scalar, vector_access, scalar_glc,
                  scalar_dynamic_offset, uniform, live, producer_sampler_words, indirect_root,
                  indirect_mapping_offset, indirect_search_iterations, indirect_resources)
KYTY_CODEC_FIELDS(ImageResource, source, descriptor_index, first_use_pc, resource_class,
                  numeric_class, dimension, mip_mode, mip_count, conversion_format, shader_swizzle,
                  read, written, atomic, atomic64, unfiltered_access_only, texel_access,
                  depth_compare, cube, bindless, r128, indirect_root, indirect_mapping_offset,
                  indirect_search_iterations, indirect_resources)
KYTY_CODEC_FIELDS(SamplerResource, source, first_use_pc, snapshot_index, indirect_root,
                  indirect_mapping_offset, indirect_search_iterations, indirect_resources,
                  force_point_filtering, depth_compare, integer_border, gather_lod, bindless,
                  bindless_mapping_offset, producer_buffer, producer_slots)
KYTY_CODEC_FIELDS(SampledResourcePair, image, sampler, first_use_pc)
KYTY_CODEC_FIELDS(StageInput, kind, location, component_count, debug_name, per_vertex, pixel_sampling)
KYTY_CODEC_FIELDS(StageOutput, kind, index, location, debug_name)
KYTY_CODEC_FIELDS(EmulatedVarying, kind, source_location, location, flat, no_perspective, sampling)
KYTY_CODEC_FIELDS(PackedVarying, source_location, source_component, bit_offset, bit_count, format,
                  location, component, flat, no_perspective, sampling)
KYTY_CODEC_FIELDS(BarycentricEmulation, enabled, primitive_id, layer, varyings)
KYTY_CODEC_FIELDS(PreRasterOutputs, clip_distance_count, cull_distance_count, point_size, layer,
                  viewport_index, layer_viewport_location)
KYTY_CODEC_FIELDS(Bindings, descriptor_counts, descriptor_mask, push_data_start_dword,
                  dispatch_thread_dword, group_base_dword, memory_offset_dword, segmented_buffers)
KYTY_CODEC_FIELDS(ShaderInfo, buffers, images, samplers, sampled_pairs, inputs, outputs,
                  user_data_registers, vertex_fetch_components, vertex_offset_sgpr,
                  instance_offset_sgpr, has_bitwise_xor, uses_dma, bda_writes, uses_swizzle, uses_lds,
                  live_vertex_exec, uses_gds, uses_flattened_srt, uses_dispatch_threads, bvh,
                  subgroup_ballot, subgroup_vote, subgroup_barrier, subgroup_shuffle,
                  subgroup_arithmetic, subgroup_local_invocation_id, compute_derivatives,
                  image_gather_extended, function_lds, function_scratch, pixel_valid_mask,
                  buffer_int64_atomics, buffer_u8, buffer_u16, shared_int64_atomics, coherent_buffers,
                  group_pack, float64, mesh_emulation, barycentric_emulation, packed_varyings,
                  raster_outputs)
KYTY_CODEC_FIELDS(CompiledShaderInfo, stage, shader_hash, wave_size, user_data_base, user_data_count,
                  scratch_dwords, param_export_mask, has_address_writes, ds_canonical_period796,
                  ds_light_math_variant, ds_relight_site12_binding, ds_relight_site12_element, info,
                  bindings)

using Indirect = DescriptorSource::IndirectDescriptor;
KYTY_CODEC_FIELDS(Indirect::SelectorRead::CountedRows, source, stride)
KYTY_CODEC_FIELDS(Indirect::SelectorRead, source, stride, offset, maximum, bit_offset, bit_mask,
                  global, bitset, rows, byte_ranges)
KYTY_CODEC_FIELDS(Indirect::PointerTable, offset, stride, count, indexed)
KYTY_CODEC_FIELDS(Indirect, selector, table_maximum, pointer_table, table_source, table_offset,
                  table_immediate, table_stride, table_record_bytes, table_scalar, indexed, bindless,
                  signed_count, workgroup_axis, key_count, selector_first, selector_mask, sources)
KYTY_CODEC_FIELDS(DescriptorSource, dwords, dword_count, indirect_descriptor)
KYTY_CODEC_FIELDS(SrtRead, value, flat_offset)
KYTY_CODEC_FIELDS(ResourceBlock, condition, successors, sources, srt_reads)
KYTY_CODEC_FIELDS(ResourcePlan::SelectorKeys, source, values, resolved)
KYTY_CODEC_FIELDS(UniformFill, kind, resource, group_stride, words, value, bounded_elements)
KYTY_CODEC_FIELDS(UniformFillPlan, fill, values, pattern_size, element_count)

KYTY_CODEC_FIELDS(ResourceSpecialization::Buffer, chunk_bytes, chunk_count, packed_stride,
                  descriptor_format, descriptor_swizzle, zero_stride_oob, null_write_target,
                  scalar_empty, uniform, indirect_root, indirect_mapping_offset,
                  indirect_search_iterations, producer_sampler_words)
KYTY_CODEC_FIELDS(ResourceSpecialization::Image, numeric_class, dimension, mip_count,
                  conversion_format, shader_swizzle, indirect_root, indirect_mapping_offset,
                  indirect_search_iterations, cube, bindless, fmask)
KYTY_CODEC_FIELDS(ResourceSpecialization::Sampler, indirect_root, indirect_mapping_offset,
                  indirect_search_iterations, producer_buffer, producer_slots)
KYTY_CODEC_FIELDS(ResourceSpecialization, buffers, images, samplers)

#undef KYTY_CODEC_FIELDS

// ResourcePlan has constructors, so nothing counts its members: a new member that
// RestoreResourcePlan does not derive must be added here (ProgramCodecTests compares both kinds).
// value_storage and control_phi_predecessors are handled apart.
template <typename Archive, typename Plan>
void PlanFields(Archive& ar, Plan& p) {
	ar.All(p.stage, p.shader_hash, p.user_data_base, p.user_data_count, p.resource_uses_dispatch_counts,
	       p.memory_info, p.descriptor_sources, p.selector_groups, p.control_flow, p.ds_counter_gate,
	       p.srt_clean_slots, p.sole_write_buffer, p.producer_sampler_slots,
	       p.producer_sampler_slot_owner, p.sources_outside_blocks, p.srt_reads,
	       p.requires_specialization_memory, p.source_reads, p.capture_specialization_reads,
	       p.bindless_images, p.source_address_writes, p.srt_plan_complete,
	       p.resource_tracking_complete, p.uniform_buffer_limit, p.storage_buffer_chunk_bytes,
	       p.single_mode_alias_slots, p.info, p.uniform_fill, p.selector_keys);
}

// ---------------------------------------------------------------------------------------------

template <typename T>
struct IsStdArray: std::false_type {};
template <typename T, size_t N>
struct IsStdArray<std::array<T, N>>: std::true_type {};
template <typename T>
struct IsVector: std::false_type {};
template <typename T>
struct IsVector<std::vector<T>>: std::true_type {};
template <typename T>
struct IsOptional: std::false_type {};
template <typename T>
struct IsOptional<std::optional<T>>: std::true_type {};
template <typename T>
struct IsPair: std::false_type {};
template <typename A, typename B>
struct IsPair<std::pair<A, B>>: std::true_type {};

// Integers are LEB128: IR fields are mostly small, and SPIR-V shrinks by about half.
class Encoder {
public:
	explicit Encoder(std::vector<uint8_t>& out): m_out(out) {}

	std::unordered_map<const Inst*, uint32_t> insts;

	void Number(uint64_t value) {
		while (value >= 0x80u) {
			m_out.push_back(static_cast<uint8_t>(value) | 0x80u);
			value >>= 7u;
		}
		m_out.push_back(static_cast<uint8_t>(value));
	}

	template <typename... T>
	void All(const T&... values) {
		(Put(values), ...);
	}

	template <typename T>
	void Put(const T& value) {
		if constexpr (std::is_same_v<T, Value>) {
			PutValue(value);
		} else if constexpr (std::is_same_v<T, bool>) {
			Number(value ? 1u : 0u);
		} else if constexpr (std::is_enum_v<T>) {
			Number(static_cast<std::make_unsigned_t<std::underlying_type_t<T>>>(value));
		} else if constexpr (std::is_integral_v<T>) {
			Number(static_cast<std::make_unsigned_t<T>>(value));
		} else if constexpr (std::is_same_v<T, std::string>) {
			Number(value.size());
			m_out.insert(m_out.end(), value.begin(), value.end());
		} else if constexpr (IsStdArray<T>::value) {
			for (const auto& element: value) Put(element);
		} else if constexpr (IsVector<T>::value) {
			Number(value.size());
			for (const auto& element: value) Put(element);
		} else if constexpr (IsOptional<T>::value) {
			Put(value.has_value());
			if (value) Put(*value);
		} else if constexpr (IsPair<T>::value) {
			Put(value.first);
			Put(value.second);
		} else {
			Fields(*this, value);
		}
	}

private:
	void PutValue(const Value& value) {
		// Never resolves: the graph is stored as it is.
		if (value.IsEmpty()) return Put(Type::Void);
		if (const auto* inst = value.TryInstruction(); inst != nullptr) {
			Put(Type::Opaque);
			const auto found = insts.find(inst);
			EXIT_IF(found == insts.end()); // a plan owns every value it refers to
			return Number(found->second);
		}
		const auto type = value.GetType();
		Put(type);
		switch (type) {
			case Type::ScalarReg: return Put(value.ScalarRegister());
			case Type::VectorReg: return Put(value.VectorRegister());
			case Type::U1: return Put(value.U1());
			case Type::U8: return Put(value.U8());
			case Type::U16: return Put(value.U16());
			case Type::U32: return Put(value.U32());
			case Type::U64: return Put(value.U64());
			case Type::F16: return Put(value.F16Bits());
			case Type::F32: return Put(std::bit_cast<uint32_t>(value.F32Value()));
			default: EXIT("ProgramCodec: immediate of type %u\n", static_cast<uint32_t>(type));
		}
	}

	std::vector<uint8_t>& m_out;
};

class Decoder {
public:
	explicit Decoder(std::span<const uint8_t> in): m_in(in) {}

	std::vector<Inst*> insts;

	[[nodiscard]] bool Failed() const { return m_failed; }
	[[nodiscard]] bool Complete() const { return !m_failed && m_pos == m_in.size(); }
	void               Fail() { m_failed = true; }

	uint64_t Number() {
		uint64_t value = 0;
		for (uint32_t shift = 0; shift < 64u; shift += 7u) {
			if (m_pos >= m_in.size()) break;
			const auto byte = m_in[m_pos++];
			value |= static_cast<uint64_t>(byte & 0x7fu) << shift;
			if ((byte & 0x80u) == 0) return value;
		}
		Fail();
		return 0;
	}

	// An element count: every element takes at least one byte, so a larger one is corrupt.
	size_t Count() {
		const auto count = Number();
		if (count > m_in.size() - m_pos) {
			Fail();
			return 0;
		}
		return static_cast<size_t>(count);
	}

	template <typename... T>
	void All(T&... values) {
		(Get(values), ...);
	}

	template <typename T>
	void Get(T& value) {
		if (m_failed) return;
		if constexpr (std::is_same_v<T, Value>) {
			GetValue(value);
		} else if constexpr (std::is_same_v<T, bool>) {
			const auto raw = Number();
			if (raw > 1u) Fail();
			value = raw == 1u;
		} else if constexpr (std::is_enum_v<T>) {
			value = static_cast<T>(Integer<std::make_unsigned_t<std::underlying_type_t<T>>>());
		} else if constexpr (std::is_integral_v<T>) {
			value = static_cast<T>(Integer<std::make_unsigned_t<T>>());
		} else if constexpr (std::is_same_v<T, std::string>) {
			const auto count = Count();
			value.assign(reinterpret_cast<const char*>(m_in.data()) + m_pos, count);
			m_pos += count;
		} else if constexpr (IsStdArray<T>::value) {
			for (auto& element: value) Get(element);
		} else if constexpr (IsVector<T>::value) {
			value.clear();
			const auto count = Count();
			value.reserve(count);
			for (size_t i = 0; i < count && !m_failed; i++) Get(value.emplace_back());
		} else if constexpr (IsOptional<T>::value) {
			bool present = false;
			Get(present);
			value.reset();
			if (present) Get(value.emplace(typename T::value_type {}));
		} else if constexpr (IsPair<T>::value) {
			Get(value.first);
			Get(value.second);
		} else {
			Fields(*this, value);
		}
	}

private:
	template <typename T>
	T Integer() {
		const auto raw = Number();
		if (raw > std::numeric_limits<T>::max()) Fail();
		return static_cast<T>(raw);
	}

	void GetValue(Value& value) {
		auto type = Type::Void;
		Get(type);
		switch (type) {
			case Type::Void: value = Value(); return;
			case Type::Opaque: {
				const auto index = Number();
				if (m_failed || index >= insts.size()) return Fail();
				value = Value(insts[index]);
				return;
			}
			case Type::ScalarReg: value = Value(static_cast<ScalarReg>(Integer<uint16_t>())); return;
			case Type::VectorReg: value = Value(static_cast<VectorReg>(Integer<uint16_t>())); return;
			case Type::U1: value = Value(Integer<uint8_t>() != 0); return;
			case Type::U8: value = Value(Integer<uint8_t>()); return;
			case Type::U16: value = Value(Integer<uint16_t>()); return;
			case Type::U32: value = Value(Integer<uint32_t>()); return;
			case Type::U64: value = Value(Integer<uint64_t>()); return;
			case Type::F16: value = Value::F16(Integer<uint16_t>()); return;
			case Type::F32: value = Value::F32(std::bit_cast<float>(Integer<uint32_t>())); return;
			default: return Fail();
		}
	}

	std::span<const uint8_t> m_in;
	size_t                   m_pos    = 0;
	bool                     m_failed = false;
};

bool DecodePlan(Decoder& d, ResourcePlan& plan) {
	// Every instruction first: operands may refer to later ones (Phi).
	const auto count = d.Count();
	d.insts.reserve(count);
	std::vector<size_t> arities;
	arities.reserve(count);
	for (size_t i = 0; i < count; i++) {
		const auto opcode = d.Number();
		const auto flags  = d.Number();
		const auto arity  = d.Count();
		if (d.Failed() || opcode >= static_cast<uint64_t>(ValueOpcode::Count)) return false;
		auto& inst = plan.value_storage.emplace_back(static_cast<ValueOpcode>(opcode), flags);
		if (inst.GetOpcode() != ValueOpcode::Phi && inst.NumArgs() != arity) return false;
		d.insts.push_back(&inst);
		arities.push_back(arity);
	}
	for (size_t i = 0; i < count; i++) {
		auto& inst = *d.insts[i];
		for (size_t index = 0; index < arities[i]; index++) {
			Value value;
			d.Get(value);
			if (d.Failed()) return false;
			if (inst.GetOpcode() == ValueOpcode::Phi) {
				inst.AddPhiOperand(nullptr, value);
			} else {
				inst.SetArg(index, value);
			}
		}
	}
	const auto phis = d.Count();
	for (size_t i = 0; i < phis; i++) {
		const auto            index = d.Number();
		std::vector<uint32_t> predecessors;
		d.Get(predecessors);
		if (d.Failed() || index >= count) return false;
		plan.control_phi_predecessors.emplace(d.insts[index], std::move(predecessors));
	}
	PlanFields(d, plan);
	return d.Complete();
}

} // namespace

void EncodeResourcePlan(const ResourcePlan& plan, std::vector<uint8_t>& out) {
	Encoder  e(out);
	uint32_t index = 0;
	for (const auto& inst: plan.value_storage) e.insts.emplace(&inst, index++);
	e.Number(plan.value_storage.size());
	for (const auto& inst: plan.value_storage) {
		e.Number(static_cast<uint64_t>(inst.GetOpcode()));
		e.Number(inst.Flags<uint64_t>());
		e.Number(inst.NumArgs());
	}
	for (const auto& inst: plan.value_storage) {
		for (size_t arg = 0; arg < inst.NumArgs(); arg++) e.Put(inst.Arg(arg));
	}
	e.Number(plan.control_phi_predecessors.size());
	// In storage order: equal plans give equal bytes.
	for (const auto& inst: plan.value_storage) {
		const auto found = plan.control_phi_predecessors.find(&inst);
		if (found == plan.control_phi_predecessors.end()) continue;
		e.Number(e.insts.at(&inst));
		e.Put(found->second);
	}
	PlanFields(e, plan);
}

bool DecodeResourcePlan(std::span<const uint8_t> bytes, ResourcePlan& plan) {
	plan = ResourcePlan {};
	Decoder decoder(bytes);
	if (!DecodePlan(decoder, plan)) {
		plan = ResourcePlan {};
		return false;
	}
	RestoreResourcePlan(plan);
	return true;
}

void EncodeSpecialization(const ResourceSpecialization& value, std::vector<uint8_t>& out) {
	Encoder(out).Put(value);
}

bool DecodeSpecialization(std::span<const uint8_t> bytes, ResourceSpecialization& value) {
	Decoder decoder(bytes);
	decoder.Get(value);
	return decoder.Complete();
}

void EncodeCompiledProgram(const CompiledShaderInfo& info, std::span<const uint32_t> spirv,
                           std::vector<uint8_t>& out) {
	Encoder encoder(out);
	encoder.Put(info);
	encoder.Number(spirv.size());
	for (const auto word: spirv) encoder.Number(word);
}

bool DecodeCompiledProgram(std::span<const uint8_t> bytes, CompiledShaderInfo& info,
                           std::vector<uint32_t>& spirv) {
	Decoder decoder(bytes);
	decoder.Get(info);
	decoder.Get(spirv);
	return decoder.Complete();
}

} // namespace Libs::Graphics::ShaderRecompiler::IR
