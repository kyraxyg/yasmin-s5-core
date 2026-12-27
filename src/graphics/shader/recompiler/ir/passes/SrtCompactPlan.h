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
	// A value and everything it always needs, in the order the recursive evaluation finishes them.
	struct Step {
		enum class Do : uint8_t {
			Compute,  // a node whose operands are all earlier steps or constants
			Evaluate, // a node with its own rules (selects, conjunctions, original instructions)
			SkipIf,   // go to `next` when `node` (a read) already has its value
		};
		uint32_t node   = 0;
		uint32_t parent = NoRef; // the step that asked for it; the root has none
		uint32_t next   = 0;
		Do       action = Do::Compute;
	};
	struct Tape {
		uint32_t begin = 0;
		uint32_t end   = 0;
	};

	std::vector<Node>       nodes;
	std::vector<uint64_t>   constants;
	std::vector<Descriptor> descriptors; // by descriptor source
	std::vector<uint32_t>   conditions;  // by control-flow block; NoRef = none
	std::vector<uint32_t>   slots;       // by srt_reads slot; NoRef = clean or not a value
	std::vector<Step>       steps;
	std::vector<Tape>       tapes;       // by node; empty = none. No tapes for a plan with a Phi.

	[[nodiscard]] bool Empty() const { return nodes.empty(); }
};

// Built last (FinishResourcePlan); leaves the plan without a table when a value has no slot.
void CompileSrtCompactPlan(ResourcePlan& program);

} // namespace Libs::Graphics::ShaderRecompiler::IR
