#pragma once

#include "graphics/shader/recompiler/ir/opcodes/ValueOpcodes.h"

#include <array>
#include <cstdint>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::IR {

class Inst;
struct ResourcePlan;

// The planning values of one plan in one contiguous table, indexed by evaluation slot. The walker's
// own graph is a list of instructions: finding an operand there costs a cache miss or two, and an
// Astro Bot frame evaluates a few hundred thousand of them. This only decodes operands: memo slots,
// unknown values, the order of reads and every reader stay the walker's (SrtWalker::EvaluateRef).
// Immutable once the plan is finished, so concurrent walks share it.
struct SrtCompactPlan {
	static constexpr uint32_t NoRef        = UINT32_MAX;     // evaluates to "unknown"
	static constexpr uint32_t NoMask       = UINT32_MAX - 1; // no active mask; never an operand
	static constexpr uint32_t ConstantBit  = 0x80000000u;    // the rest indexes `constants`

	enum class Kind : uint8_t {
		Original, // evaluated from the instruction (Phi, ReadFirstLane, vector reads, ...)
		Pure,     // EvaluatePure on the operands
		UserData,
		ShaderBase,
		Alias,        // args[0]
		ExtractU64,   // one half of args[0]
		ExtractCarry, // sum or carry of args[0] + args[1]
		AddressRead,  // args: low, high, offset
		BufferRead,   // args: low, high, offset, records, word 3
		Select,
		And,
	};
	struct Node {
		const Inst*             inst   = nullptr;
		int64_t                 offset = 0; // the read's constant offset, or the user-data word
		std::array<uint32_t, 5> args {NoRef, NoRef, NoRef, NoRef, NoRef};
		ValueOpcode             op {};
		Kind                    kind         = Kind::Original;
		uint8_t                 component    = 0;
		bool                    flush_denorm = false;
		bool                    select       = false; // a three-operand select (the active-mask rule)
		bool                    mask_free    = false; // And: args[1] cannot reach args[0] (MayContain is false)
	};
	struct Descriptor {
		std::array<uint32_t, 8> words {};
	};

	std::vector<Node>       nodes;
	std::vector<uint64_t>   constants;
	std::vector<Descriptor> descriptors; // by descriptor source
	std::vector<uint32_t>   conditions;  // by control-flow block; NoRef = none
	std::vector<uint32_t>   slots;       // by srt_reads slot; NoRef = clean or not a value

	[[nodiscard]] bool Empty() const { return nodes.empty(); }
};

// Built last (FinishResourcePlan); leaves the plan without a table when a value has no slot.
void CompileSrtCompactPlan(ResourcePlan& program);

} // namespace Libs::Graphics::ShaderRecompiler::IR
