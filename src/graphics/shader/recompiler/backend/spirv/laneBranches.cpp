#include "graphics/shader/recompiler/backend/spirv/laneBranches.h"

#include "graphics/shader/recompiler/frontend/decode/ShaderDecoder.h"
#include "graphics/shader/recompiler/frontend/cfg/ShaderCFG.h"
#include "graphics/shader/recompiler/ir/ShaderIR.h"
#include "graphics/shader/recompiler/ir/passes/DeadCodeElimination.h"

#include "common/logging/log.h"

#include <cinttypes>
#include <cstdlib>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::Spirv {

namespace {

using IR::Block;
using IR::Inst;
using IR::Value;
using IR::ValueOpcode;

Inst* InstOf(Value value) {
	return value.IsEmpty() ? nullptr : value.Resolve().TryInstruction();
}

bool IsSelect(ValueOpcode op) {
	return op == ValueOpcode::SelectU32 || op == ValueOpcode::SelectF32 ||
	       op == ValueOpcode::SelectU1;
}

// Operations whose result for one lane depends on other lanes' registers or on lanes the
// region would no longer run (explicit lane reads, DPP/swizzles, implicit derivatives).
bool CrossesLanes(const IR::Program& program, const Inst& inst) {
	if (IsSubgroupReductionOpcode(inst.GetOpcode())) {
		return true;
	}
	switch (inst.GetOpcode()) {
		case ValueOpcode::ReadLane:
		case ValueOpcode::WriteLane:
		case ValueOpcode::Permlane16U32:
		case ValueOpcode::PermuteU32:
		case ValueOpcode::BpermuteU32:
		case ValueOpcode::DppMoveU32:
		case ValueOpcode::DppUpdateU32:
		case ValueOpcode::SwizzleU32:
		case ValueOpcode::Barrier: return true;
		case ValueOpcode::ImageSampleRaw: {
			if (program.stage != ShaderType::Pixel) return false;
			const auto& mem   = program.memory_info.at(inst.Flags<IR::MemoryFlags>().index);
			const auto  flags = mem.image_sample_flags;
			return (flags & (Decoder::ImageSampleFlagDerivative | Decoder::ImageSampleFlagLod |
			                 Decoder::ImageSampleFlagLevelZero)) == 0u;
		}
		default: return false;
	}
}

class Converter {
public:
	Converter(IR::Program& program, uint32_t allowed_hazards)
	    : m_program(program), m_allowed_hazards(allowed_hazards) {}

	void Run() {
		for (auto* block: m_program.blocks) {
			m_stats.converted += TryConvert(*block) ? 1u : 0u;
		}
		if (LoopsEnabled()) {
			for (auto* block: m_program.blocks) {
				if (block->terminator.loop_header) m_stats.loops += TryConvertLoop(*block) ? 1u : 0u;
			}
		}
		// Only after every proof: they read the predicates this replaces.
		for (const auto& [predicate, blocks]: m_folds) FoldPredicate(predicate, blocks);
		if (!m_folds.empty()) IR::RemoveIdentities(m_program); // the emitter takes no Identity
	}

private:
	// The per-lane EXEC predicate an exec-zero/nonzero vote branch tests, or nullptr.
	struct VoteBranch {
		Value predicate;     // P: the lane is active in the guarded region
		Value not_predicate; // !P when it already exists
		Block* region = nullptr;
	};

	bool ResolveVote(const Block& block, VoteBranch& out) const {
		const auto& term = block.terminator;
		if (term.loop_header || term.merge_block == nullptr || !ResolveCondition(block, out)) {
			return false;
		}
		const Block* skip = out.region == term.true_block ? term.false_block : term.true_block;
		return skip == term.merge_block && out.region != term.merge_block;
	}

	// The predicate of a two-way branch on an exec/vcc vote; `region` is the edge active lanes take.
	bool ResolveCondition(const Block& block, VoteBranch& out) const {
		const auto& term = block.terminator;
		if (term.kind != CFG::TerminatorKind::ConditionalBranch || term.true_block == nullptr ||
		    term.false_block == nullptr || block.condition.IsEmpty()) {
			return false;
		}
		bool  negated = false;
		Inst* inst    = InstOf(block.condition);
		while (inst != nullptr && inst->GetOpcode() == ValueOpcode::LogicalNot) {
			negated = !negated;
			inst    = InstOf(inst->Arg(0));
		}
		if (inst == nullptr || inst->GetOpcode() != ValueOpcode::ConditionRef) return false;
		const auto kind = inst->Flags<CFG::BranchCondition>();
		const auto arg  = inst->Arg(0).Resolve();
		// The vote is true when EXEC is zero (ExecZero) or nonzero (ExecNonZero).
		bool vote_means_active;
		if (kind == CFG::BranchCondition::ExecZero || kind == CFG::BranchCondition::VccZero) {
			const auto* not_inst = InstOf(arg);
			if (not_inst == nullptr || not_inst->GetOpcode() != ValueOpcode::LogicalNot) return false;
			out.predicate     = not_inst->Arg(0).Resolve();
			out.not_predicate = arg;
			vote_means_active = false;
		} else if (kind == CFG::BranchCondition::ExecNonZero || kind == CFG::BranchCondition::VccNonZero) {
			out.predicate     = arg;
			vote_means_active = true;
		} else {
			return false;
		}
		// The condition is true when (vote == vote_means_active) != negated.
		const bool true_is_active = vote_means_active != negated;
		out.region = true_is_active ? term.true_block : term.false_block;
		return true;
	}

	// Blocks reachable from the region entry before the merge; false if the region has another
	// exit or another entry.
	bool CollectRegion(const Block& branch, Block* entry, const Block* merge,
	                   std::unordered_set<const Block*>& region) const {
		std::vector<Block*> pending {entry};
		region.insert(entry);
		while (!pending.empty()) {
			auto* block = pending.back();
			pending.pop_back();
			for (auto* succ: block->ImmSuccessors()) {
				if (succ == merge || region.contains(succ)) continue;
				if (succ == &branch) return false;
				region.insert(succ);
				pending.push_back(succ);
			}
		}
		for (const auto* block: region) {
			for (const auto* succ: block->ImmSuccessors()) {
				if (succ != merge && !region.contains(succ)) return false;
			}
			for (const auto* pred: block->ImmPredecessors()) {
				if (!region.contains(pred) && !(block == entry && pred == &branch)) return false;
			}
		}
		for (const auto* pred: merge->ImmPredecessors()) {
			if (pred != &branch && !region.contains(pred)) return false;
		}
		return true;
	}

	// Whether `condition` is false wherever `predicate` is: a chain of ANDs containing P, ORs and
	// selects whose every leaf implies P, or a region Phi whose incoming values all do (a Phi
	// already being proved is assumed: region Phis only carry values of this region visit, so
	// induction over the iterations holds; a Phi outside the region may carry an older P).
	bool Implies(Value condition, Value predicate) const {
		std::unordered_set<const Inst*> proving;
		return Implies(condition, predicate, proving, 0);
	}

	bool Implies(Value condition, Value predicate, std::unordered_set<const Inst*>& proving,
	             int depth) const {
		condition = condition.Resolve();
		if (condition == predicate) return true;
		if (condition.IsImmediate()) {
			return condition.GetType() == IR::Type::U1 && !condition.U1();
		}
		if (depth > 32) return false;
		auto* inst = InstOf(condition);
		if (inst == nullptr) return false;
		switch (inst->GetOpcode()) {
			case ValueOpcode::LogicalAnd:
				return Implies(inst->Arg(0), predicate, proving, depth + 1) ||
				       Implies(inst->Arg(1), predicate, proving, depth + 1);
			case ValueOpcode::LogicalOr:
				return Implies(inst->Arg(0), predicate, proving, depth + 1) &&
				       Implies(inst->Arg(1), predicate, proving, depth + 1);
			case ValueOpcode::SelectU1:
				return Implies(inst->Arg(1), predicate, proving, depth + 1) &&
				       Implies(inst->Arg(2), predicate, proving, depth + 1);
			case ValueOpcode::Phi: {
				if (m_region == nullptr || !m_region->contains(inst->Parent())) return false;
				if (proving.contains(inst)) return true;
				proving.insert(inst);
				bool all = inst->NumArgs() != 0;
				for (size_t i = 0; all && i < inst->NumArgs(); i++) {
					all = Implies(inst->Arg(i), predicate, proving, depth + 1);
				}
				proving.erase(inst);
				return all;
			}
			default: return false;
		}
	}

	// A store, atomic or export in the region must be gated (last operand) by EXEC within P: a
	// write under a wider EXEC restored inside the region would lose its inactive lanes.
	bool SideEffectGuarded(const Inst& inst, Value predicate) const {
		const auto op = inst.GetOpcode();
		if (!inst.MayHaveSideEffects() || op == ValueOpcode::Reference ||
		    op == ValueOpcode::ReferenceU32) {
			return true;
		}
		if (inst.NumArgs() == 0) return false;
		const auto guard = inst.Arg(inst.NumArgs() - 1).Resolve();
		return guard.GetType() == IR::Type::U1 && Implies(guard, predicate);
	}

	// Lanes outside the predicate leave the region with `skip`: the region value is `skip`
	// itself or a chain of predicate-gated selects / region Phis that falls back to it.
	bool Guarded(Value value, Value skip, Value predicate,
	             const std::unordered_set<const Block*>& region,
	             std::unordered_set<const Inst*>& visiting) const {
		value = value.Resolve();
		if (value == skip.Resolve()) return true;
		auto* inst = InstOf(value);
		if (inst == nullptr || !region.contains(inst->Parent())) return false;
		const auto op = inst->GetOpcode();
		if (IsSelect(op)) {
			return Implies(inst->Arg(0), predicate) &&
			       Guarded(inst->Arg(2), skip, predicate, region, visiting);
		}
		// A narrower EXEC (P && x) is false for the inactive lanes, like a skip value that
		// implies P.
		if (op == ValueOpcode::LogicalAnd && Implies(value, predicate) &&
		    Implies(skip, predicate)) {
			return true;
		}
		if (op == ValueOpcode::Phi) {
			if (!visiting.insert(inst).second) return true;
			for (size_t i = 0; i < inst->NumArgs(); i++) {
				if (!Guarded(inst->Arg(i), skip, predicate, region, visiting)) return false;
			}
			return true;
		}
		return false;
	}

	// Whether a lane-mask operand (vote, ballot, READFIRSTLANE) only counts lanes within P. A
	// vote on a zero kind receives the inverted mask.
	bool MaskWithin(const Inst& inst, Value predicate) const {
		switch (inst.GetOpcode()) {
			case ValueOpcode::Ballot: return Implies(inst.Arg(0), predicate);
			case ValueOpcode::ReadFirstLane: return Implies(inst.Arg(1), predicate);
			case ValueOpcode::ConditionRef: {
				const auto kind = inst.Flags<CFG::BranchCondition>();
				if (kind == CFG::BranchCondition::ExecNonZero ||
				    kind == CFG::BranchCondition::VccNonZero) {
					return Implies(inst.Arg(0), predicate);
				}
				if (kind == CFG::BranchCondition::ExecZero || kind == CFG::BranchCondition::VccZero) {
					const auto* not_inst = InstOf(inst.Arg(0));
					return not_inst != nullptr && not_inst->GetOpcode() == ValueOpcode::LogicalNot &&
					       Implies(not_inst->Arg(0), predicate);
				}
				// SCC and scalar-instruction conditions are wave-uniform values; masks they
				// derive from ballots inside the region are checked at the ballot.
				return true;
			}
			default: return true;
		}
	}

	// Hazard bits of one region instruction (0 when lane-local), or UINT32_MAX for a construct
	// that can never become a per-lane branch.
	uint32_t InstHazards(const Inst& inst, Value predicate) const {
		if (CrossesLanes(m_program, inst) || !SideEffectGuarded(inst, predicate)) return UINT32_MAX;
		const bool pixel = m_program.stage == ShaderType::Pixel;
		uint32_t   hazards = 0;
		switch (inst.GetOpcode()) {
			case ValueOpcode::SetAttribute:
				if (pixel && m_program.export_info.at(inst.Flags<IR::ExportFlags>().index).vm) {
					hazards |= LaneBranchHazardValidMask;
				}
				break;
			case ValueOpcode::ImageQueryLod:
				if (pixel) hazards |= LaneBranchHazardDerivative;
				break;
			case ValueOpcode::Ballot:
			case ValueOpcode::ReadFirstLane:
			case ValueOpcode::ConditionRef:
				if (!MaskWithin(inst, predicate)) hazards |= LaneBranchHazardWideMask;
				break;
			default: break;
		}
		return hazards;
	}

	// KYTY_LANE_BRANCHES_LOG=1: one line per converted region (diagnostic).
	static bool LogRegions() {
		static const bool enabled = [] {
			const char* value = std::getenv("KYTY_LANE_BRANCHES_LOG");
			return value != nullptr && value[0] != '\0' && value[0] != '0';
		}();
		return enabled;
	}

	// KYTY_LANE_BRANCHES_REGION_SKIP=<n>[-<m>][:...]: keep the vote branch for the convertible
	// regions with these ordinals (program block order, counted per shader; bisecting aid).
	static bool RegionSkipped(uint32_t ordinal) {
		static const std::vector<std::pair<uint32_t, uint32_t>> ranges = [] {
			std::vector<std::pair<uint32_t, uint32_t>> result;
			const char* spec = std::getenv("KYTY_LANE_BRANCHES_REGION_SKIP");
			while (spec != nullptr && *spec != '\0') {
				char* end   = nullptr;
				const auto lo = static_cast<uint32_t>(std::strtoul(spec, &end, 10));
				auto       hi = lo;
				if (end != nullptr && *end == '-') hi = static_cast<uint32_t>(std::strtoul(end + 1, &end, 10));
				if (end == spec) break;
				result.emplace_back(lo, hi);
				spec = (end != nullptr && *end == ':') ? end + 1 : end;
				if (spec != nullptr && *spec != '\0' && *spec != ':' && (*spec < '0' || *spec > '9')) break;
			}
			return result;
		}();
		for (const auto& [lo, hi]: ranges) {
			if (ordinal >= lo && ordinal <= hi) return true;
		}
		return false;
	}

	void LogRegion(const Block& branch, const Block& merge, const VoteBranch& vote,
	               const std::unordered_set<const Block*>& region, uint32_t ordinal,
	               bool skipped) const {
		std::string blocks;
		uint32_t    loops = 0, votes = 0, ballots = 0, samples = 0, loads = 0, writes = 0, phis = 0;
		for (const auto* block: m_program.blocks) {
			if (!region.contains(block)) continue;
			blocks += " " + std::to_string(block->id);
			loops += block->terminator.loop_header ? 1u : 0u;
			for (const auto& inst: *block) {
				const auto op = inst.GetOpcode();
				votes += op == ValueOpcode::ConditionRef ? 1u : 0u;
				ballots += op == ValueOpcode::Ballot || op == ValueOpcode::ReadFirstLane ? 1u : 0u;
				samples += op == ValueOpcode::ImageSampleRaw ? 1u : 0u;
				loads += IR::BufferAccessOf(op) == IR::BufferAccess::Read ? 1u : 0u;
				writes += inst.MayHaveSideEffects() && op != ValueOpcode::Reference &&
				                  op != ValueOpcode::ReferenceU32
				              ? 1u
				              : 0u;
				phis += op == ValueOpcode::Phi ? 1u : 0u;
			}
		}
		uint32_t merge_phis = 0;
		for (const auto& inst: merge) merge_phis += inst.GetOpcode() == ValueOpcode::Phi ? 1u : 0u;
		const auto* predicate = InstOf(vote.predicate);
		LOGF("lane branch hash=0x%016" PRIx64 " #%u%s branch=%u merge=%u pred=%s blocks=[%s ] loops=%u "
		     "votes=%u ballots=%u samples=%u loads=%u writes=%u phis=%u merge_phis=%u\n",
		     m_program.shader_hash, ordinal, skipped ? " (skipped)" : "", branch.id, merge.id,
		     predicate != nullptr ? std::string(IR::ValueOpcodeName(predicate->GetOpcode())).c_str()
		                          : "imm",
		     blocks.c_str(), loops, votes, ballots, samples, loads, writes, phis, merge_phis);
	}

	bool TryConvert(Block& branch) {
		VoteBranch vote;
		if (!ResolveVote(branch, vote)) return false;
		auto* merge = branch.terminator.merge_block;
		std::unordered_set<const Block*> region;
		if (!CollectRegion(branch, vote.region, merge, region)) return false;
		m_region = &region;
		const bool convertible = Convertible(branch, *merge, vote, region);
		m_region = nullptr;
		if (!convertible) return false;
		const uint32_t ordinal = m_candidates++;
		const bool     skipped = RegionSkipped(ordinal);
		if (LogRegions()) LogRegion(branch, *merge, vote, region, ordinal, skipped);
		if (skipped) return false;
		const bool region_is_true = branch.terminator.true_block == vote.region;
		if (region_is_true) {
			branch.condition = vote.predicate;
		} else {
			if (vote.not_predicate.IsEmpty()) {
				vote.not_predicate =
				    Value(&branch.AppendNewInst(ValueOpcode::LogicalNot, {vote.predicate}));
			}
			branch.condition = vote.not_predicate;
		}
		m_folds.emplace_back(vote.predicate, std::move(region));
		return true;
	}

	// KYTY_LANE_LOOPS=0 keeps the vote on loop exits.
	static bool LoopsEnabled() {
		static const bool enabled = [] {
			const char* value = std::getenv("KYTY_LANE_LOOPS");
			return value == nullptr || value[0] != '0';
		}();
		return enabled;
	}

	bool LoopRefused(const Block& header, const char* reason) const {
		if (LogRegions()) {
			LOGF("lane loop hash=0x%016" PRIx64 " header=%u kept: %s\n", m_program.shader_hash, header.id, reason);
		}
		return false;
	}

	// A loop that ends when no lane is left: `P = active && ...; if (none of P) break;` becomes
	// `if (!P) break;`. Required for that:
	//  - the exit test is the loop's only exit and is reached from the header through straight-line
	//    blocks without side effects (the "head"),
	//  - P stays false once it is false: it implies a header Phi whose next value implies P,
	//  - everything used after the loop keeps its value in the iterations a lane would no longer
	//    run: header Phis whose next value falls back to themselves when P is false, and values
	//    that imply P (false at the exit either way),
	//  - the usual lane-local checks for every block of the loop.
	bool TryConvertLoop(Block& header) {
		auto* merge = header.terminator.merge_block;
		if (merge == nullptr || header.terminator.continue_block == nullptr) {
			return LoopRefused(header, "no merge");
		}
		std::unordered_set<const Block*> head {&header};
		Block* exit = &header;
		while (exit->terminator.kind == CFG::TerminatorKind::Branch) {
			auto* next = exit->terminator.true_block;
			if (next == nullptr || next == merge || next->ImmPredecessors().size() != 1u ||
			    !head.insert(next).second) {
				return LoopRefused(header, "no exit test");
			}
			exit = next;
		}
		VoteBranch vote;
		if (!ResolveCondition(*exit, vote)) return LoopRefused(header, "exit is not a vote");
		auto* leave = vote.region == exit->terminator.true_block ? exit->terminator.false_block
		                                                         : exit->terminator.true_block;
		// ... directly, or through a block that only branches to the merge.
		if (leave != merge) {
			if (leave->terminator.kind != CFG::TerminatorKind::Branch ||
			    leave->terminator.true_block != merge || leave->ImmPredecessors().size() != 1u ||
			    !leave->empty()) {
				return LoopRefused(header, "first test does not leave the loop");
			}
		}
		// The body: everything after the exit test up to the header.
		std::unordered_set<const Block*> body;
		std::vector<Block*>              pending {vote.region};
		while (!pending.empty()) {
			auto* block = pending.back();
			pending.pop_back();
			if (block == &header) continue;
			if (block == merge || head.contains(block)) return LoopRefused(header, "another exit");
			if (!body.insert(block).second) continue;
			for (auto* next: block->ImmSuccessors()) pending.push_back(next);
		}
		for (const auto* block: body) {
			for (const auto* pred: block->ImmPredecessors()) {
				if (!body.contains(pred) && pred != exit) return LoopRefused(header, "another entry");
			}
		}
		for (const auto* pred: merge->ImmPredecessors()) {
			if (body.contains(pred)) return LoopRefused(header, "another exit");
		}
		const auto predicate = vote.predicate;
		if (const auto* inst = InstOf(predicate); inst == nullptr || !head.contains(inst->Parent())) {
			return LoopRefused(header, "test is not computed in the head");
		}
		m_region           = &body;
		const bool proved  = LoopConvertible(header, *exit, predicate, head, body);
		m_region           = nullptr;
		if (!proved) return false;
		if (exit->terminator.true_block == vote.region) {
			exit->condition = predicate;
		} else {
			if (vote.not_predicate.IsEmpty()) {
				vote.not_predicate = Value(&exit->AppendNewInst(ValueOpcode::LogicalNot, {predicate}));
			}
			exit->condition = vote.not_predicate;
		}
		if (LogRegions()) {
			LOGF("lane loop hash=0x%016" PRIx64 " header=%u converted, body blocks=%zu\n", m_program.shader_hash,
			     header.id, body.size());
		}
		m_folds.emplace_back(predicate, std::move(body));
		return true;
	}

	bool LoopConvertible(const Block& header, const Block& exit, Value predicate,
	                     const std::unordered_set<const Block*>& head,
	                     const std::unordered_set<const Block*>& body) const {
		// Header Phis by what happens to them while P is false.
		std::unordered_set<const Inst*> stable;
		Value                           active; // the Phi that keeps P false
		for (const auto& inst: header) {
			if (inst.GetOpcode() != ValueOpcode::Phi) continue;
			const Value self(const_cast<Inst*>(&inst));
			bool        keeps = true, narrows = inst.GetType() == IR::Type::U1 && Implies(predicate, self);
			for (size_t i = 0; i < inst.NumArgs(); i++) {
				if (!body.contains(inst.PhiBlock(i))) continue;
				std::unordered_set<const Inst*> visiting;
				keeps   = keeps && Guarded(inst.Arg(i), self, predicate, body, visiting);
				narrows = narrows && Implies(inst.Arg(i), predicate);
			}
			if (keeps) stable.insert(&inst);
			if (narrows && active.IsEmpty()) active = self;
		}
		if (active.IsEmpty()) return LoopRefused(header, "the test may become true again");
		const auto survives = [&](const Inst& inst) {
			if (stable.contains(&inst)) return true;
			const Value value(const_cast<Inst*>(&inst));
			if (inst.GetType() == IR::Type::U1 && (Implies(value, predicate))) return true;
			return inst.GetOpcode() == ValueOpcode::LogicalNot && Implies(inst.Arg(0), predicate);
		};
		const auto inside = [&](const Block* block) { return head.contains(block) || body.contains(block); };
		for (const auto* blocks: {&head, &body}) {
			const bool in_head = blocks == &head;
			for (const auto* block: *blocks) {
				const auto kind = block->terminator.kind;
				if (kind != CFG::TerminatorKind::Branch && kind != CFG::TerminatorKind::ConditionalBranch) {
					return LoopRefused(header, "terminator");
				}
				for (const auto& inst: *block) {
					const auto op = inst.GetOpcode();
					if (in_head) {
						if (CrossesLanes(m_program, inst) || op == ValueOpcode::ImageQueryLod ||
						    (inst.MayHaveSideEffects() && op != ValueOpcode::Reference &&
						     op != ValueOpcode::ReferenceU32)) {
							return LoopRefused(header, "head instruction");
						}
						if (!MaskWithin(inst, predicate) && !MaskWithin(inst, active)) {
							return LoopRefused(header, "head mask");
						}
					} else if (InstHazards(inst, predicate) != 0u) {
						return LoopRefused(header, IR::ValueOpcodeName(op).data());
					}
					for (const auto& use: inst.Uses()) {
						const auto* user = use.user->Parent();
						// A Phi reads its operand at the end of the incoming block.
						if (inside(user) || op == ValueOpcode::Identity) continue;
						if (use.user->GetOpcode() == ValueOpcode::Void) continue;
						if (!survives(inst)) return LoopRefused(header, "value used after the loop");
					}
				}
			}
		}
		for (const auto* block: m_program.blocks) {
			if (inside(block)) continue;
			for (const auto& value: {block->condition, block->indirect_target}) {
				const auto* inst = InstOf(value);
				if (inst != nullptr && inside(inst->Parent()) && !survives(*inst)) {
					return LoopRefused(header, "value tested after the loop");
				}
			}
		}
		(void)exit;
		return true;
	}

	// Inside the blocks only lanes with P run, so P (and every term of its conjunction) reads as
	// true there; the driver folds the selects. Branch conditions keep the value itself.
	void FoldPredicate(Value predicate, const std::unordered_set<const Block*>& blocks) {
		std::unordered_set<const Inst*> known;
		std::vector<Value>              pending {predicate};
		while (!pending.empty()) {
			const auto* inst = InstOf(pending.back());
			pending.pop_back();
			if (inst == nullptr || blocks.contains(inst->Parent()) || !known.insert(inst).second) continue;
			if (inst->GetOpcode() == ValueOpcode::LogicalAnd) {
				pending.push_back(inst->Arg(0));
				pending.push_back(inst->Arg(1));
			}
		}
		if (known.empty()) return;
		for (auto* block: m_program.blocks) {
			const bool in_region = blocks.contains(block);
			for (auto& inst: *block) {
				const auto op = inst.GetOpcode();
				// A Phi outside (the merge, the loop header) reads its operand at the end of the
				// incoming block.
				if (!in_region && op != ValueOpcode::Phi) continue;
				if (op != ValueOpcode::Phi && op != ValueOpcode::LogicalAnd && op != ValueOpcode::LogicalOr &&
				    op != ValueOpcode::LogicalNot && !IsSelect(op)) {
					continue;
				}
				for (size_t i = 0; i < inst.NumArgs(); i++) {
					if (op == ValueOpcode::Phi && !blocks.contains(inst.PhiBlock(i))) continue;
					const auto* arg = InstOf(inst.Arg(i));
					if (arg != nullptr && known.contains(arg)) {
						inst.SetArg(i, Value(true));
						Simplify(inst);
					}
				}
			}
		}
	}

	// Drops an operation a constant predicate decided, and then those of its users it decides.
	// Later code looks through selects on the lane's own EXEC (a sample's texel offset), so a
	// Select(true, a, b) left behind would hide a constant `a`.
	static void Simplify(Inst& first) {
		std::vector<Inst*> pending {&first};
		const auto constant = [](const Inst& inst, size_t i, bool value) {
			const auto arg = inst.Arg(i).Resolve();
			return arg.IsImmediate() && arg.GetType() == IR::Type::U1 && arg.U1() == value;
		};
		while (!pending.empty()) {
			auto& inst = *pending.back();
			pending.pop_back();
			const auto op = inst.GetOpcode();
			Value      result;
			if (IsSelect(op)) {
				if (constant(inst, 0, true)) result = inst.Arg(1).Resolve();
				if (constant(inst, 0, false)) result = inst.Arg(2).Resolve();
			} else if (op == ValueOpcode::LogicalNot) {
				if (constant(inst, 0, true)) result = Value(false);
				if (constant(inst, 0, false)) result = Value(true);
			} else if (op == ValueOpcode::LogicalAnd || op == ValueOpcode::LogicalOr) {
				const bool neutral = op == ValueOpcode::LogicalAnd;
				for (size_t i = 0; i < 2 && result.IsEmpty(); i++) {
					if (constant(inst, i, neutral)) result = inst.Arg(1 - i).Resolve();
					if (constant(inst, i, !neutral)) result = Value(!neutral);
				}
			}
			if (result.IsEmpty() || result.TryInstruction() == &inst) continue;
			for (const auto& use: inst.Uses()) {
				if (use.user != &inst) pending.push_back(use.user);
			}
			inst.ReplaceUsesWith(result);
		}
	}

	bool Convertible(const Block& branch, const Block& merge, const VoteBranch& vote,
	                 const std::unordered_set<const Block*>& region) {
		uint32_t hazards = 0;
		for (const auto* block: region) {
			const auto kind = block->terminator.kind;
			if (kind == CFG::TerminatorKind::Return) {
				hazards |= LaneBranchHazardReturn;
			} else if (kind != CFG::TerminatorKind::Branch &&
			           kind != CFG::TerminatorKind::ConditionalBranch) {
				return false;
			}
			for (const auto& inst: *block) {
				const auto inst_hazards = InstHazards(inst, vote.predicate);
				if (inst_hazards == UINT32_MAX) return false;
				hazards |= inst_hazards;
			}
		}
		for (const auto& inst: merge) {
			if (inst.GetOpcode() != ValueOpcode::Phi) continue;
			Value skip;
			for (size_t i = 0; i < inst.NumArgs(); i++) {
				if (inst.PhiBlock(i) == &branch) skip = inst.Arg(i);
			}
			if (skip.IsEmpty()) return false;
			for (size_t i = 0; i < inst.NumArgs(); i++) {
				if (inst.PhiBlock(i) == &branch) continue;
				std::unordered_set<const Inst*> visiting;
				if (!Guarded(inst.Arg(i), skip, vote.predicate, region, visiting)) return false;
			}
		}
		for (uint32_t bit = 0; bit < LaneBranchHazardCount; bit++) {
			if ((hazards & (1u << bit)) != 0u) m_stats.hazard_regions[bit]++;
		}
		return (hazards & ~m_allowed_hazards) == 0u;
	}

public:
	[[nodiscard]] const LaneBranchStats& Stats() const { return m_stats; }

private:
	IR::Program&                            m_program;
	uint32_t                                m_allowed_hazards = 0;
	uint32_t                                m_candidates      = 0;
	const std::unordered_set<const Block*>* m_region          = nullptr;
	// Converted regions: the predicate that is true in all of their blocks.
	std::vector<std::pair<Value, std::unordered_set<const Block*>>> m_folds;
	LaneBranchStats                         m_stats;
};

} // namespace

LaneBranchStats ConvertExecVoteBranches(IR::Program& program, uint32_t allowed_hazards) {
	if (program.dispatcher_fallback) return {};
	Converter converter(program, allowed_hazards);
	converter.Run();
	return converter.Stats();
}

} // namespace Libs::Graphics::ShaderRecompiler::Spirv
