// The per-lane loop exits of laneBranches.cpp: which loops change, and which must keep the vote.
#include "graphics/shader/recompiler/backend/spirv/laneBranches.h"
#include "graphics/shader/recompiler/frontend/cfg/ShaderCFG.h"
#include "graphics/shader/recompiler/ir/ShaderIR.h"

#include <cstdio>
#include <memory>

using namespace Libs::Graphics;
using namespace ShaderRecompiler;
using namespace ShaderRecompiler::IR;

namespace {

int g_failed = 0;

void Check(bool ok, const char* name) {
	std::printf("%s %s\n", ok ? "ok    " : "FAILED", name);
	g_failed += ok ? 0 : 1;
}

struct Loop {
	Program program {};
	Block * pre = nullptr, *header = nullptr, *body = nullptr, *leave = nullptr, *rest = nullptr,
	       *latch = nullptr, *merge = nullptr;
	Inst *counter = nullptr, *active = nullptr, *value = nullptr, *predicate = nullptr, *vote = nullptr;
	Inst* kept    = nullptr;

	Block* Add() {
		program.block_storage.push_back(std::make_unique<Block>());
		auto* block = program.block_storage.back().get();
		block->id   = static_cast<uint32_t>(program.blocks.size());
		program.blocks.push_back(block);
		return block;
	}
	static void Jump(Block* from, Block* to) {
		from->terminator.kind       = CFG::TerminatorKind::Branch;
		from->terminator.true_block = to;
		from->AddBranch(to);
	}
};

struct Options {
	bool gated       = true; // the value falls back to itself through EXEC
	bool monotone    = true; // EXEC of the next iteration is within this one's
	bool use_counter = false; // the scalar counter is read after the loop
	bool store_wide  = false; // a store in the body that EXEC does not gate
};

// for (i = 0;; i++) { P = active && i < n(lane); if (none of P) break; value = P ? value + 1 : value; }
std::unique_ptr<Loop> Make(const Options& options) {
	auto  owner = std::make_unique<Loop>();
	auto& l     = *owner;
	l.program.stage     = ShaderType::Vertex;
	l.program.wave_size = 64;
	l.pre    = l.Add();
	l.header = l.Add();
	l.body   = l.Add();
	l.leave  = l.Add();
	l.rest   = l.Add();
	l.latch  = l.Add();
	l.merge  = l.Add();
	auto& lane  = l.pre->AppendNewInst(ValueOpcode::LaneId);
	auto& start = l.pre->AppendNewInst(ValueOpcode::ULessThan32, {Value(&lane), Value(40u)});
	l.counter   = &l.header->AppendNewInst(ValueOpcode::Phi, {}, static_cast<uint64_t>(Type::U32));
	l.active    = &l.header->AppendNewInst(ValueOpcode::Phi, {}, static_cast<uint64_t>(Type::U1));
	l.value     = &l.header->AppendNewInst(ValueOpcode::Phi, {}, static_cast<uint64_t>(Type::U32));
	auto& less  = l.body->AppendNewInst(ValueOpcode::ULessThan32, {Value(l.counter), Value(&lane)});
	l.predicate = &l.body->AppendNewInst(ValueOpcode::LogicalAnd, {Value(l.active), Value(&less)});
	l.vote      = &l.body->AppendNewInst(ValueOpcode::ConditionRef, {Value(l.predicate)});
	l.vote->SetFlags(CFG::BranchCondition::ExecNonZero);
	auto& none = l.body->AppendNewInst(ValueOpcode::LogicalNot, {Value(l.vote)});
	auto& next = l.rest->AppendNewInst(ValueOpcode::IAdd32, {Value(l.value), Value(1u)});
	auto& kept = l.rest->AppendNewInst(ValueOpcode::SelectU32,
	                                   {options.gated ? Value(l.predicate) : Value(&less), Value(&next), Value(l.value)});
	l.kept     = &kept;
	auto& step = l.latch->AppendNewInst(ValueOpcode::IAdd32, {Value(l.counter), Value(1u)});
	if (options.store_wide) {
		l.rest->AppendNewInst(ValueOpcode::ReferenceU32, {Value(&next)});
		l.rest->AppendNewInst(ValueOpcode::Barrier);
	}
	l.counter->AddPhiOperand(l.pre, Value(0u));
	l.counter->AddPhiOperand(l.latch, Value(&step));
	l.active->AddPhiOperand(l.pre, Value(&start));
	l.active->AddPhiOperand(l.latch, options.monotone ? Value(l.predicate) : Value(&start));
	l.value->AddPhiOperand(l.pre, Value(7u));
	l.value->AddPhiOperand(l.latch, Value(&kept));
	l.merge->AppendNewInst(ValueOpcode::ReferenceU32, {Value(options.use_counter ? l.counter : l.value)});

	Loop::Jump(l.pre, l.header);
	Loop::Jump(l.header, l.body);
	l.header->terminator.loop_header    = true;
	l.header->terminator.merge_block    = l.merge;
	l.header->terminator.continue_block = l.latch;
	l.body->terminator.kind        = CFG::TerminatorKind::ConditionalBranch;
	l.body->terminator.true_block  = l.leave;
	l.body->terminator.false_block = l.rest;
	l.body->terminator.merge_block = l.rest;
	l.body->condition              = Value(&none);
	l.body->AddBranch(l.leave);
	l.body->AddBranch(l.rest);
	Loop::Jump(l.leave, l.merge);
	Loop::Jump(l.rest, l.latch);
	Loop::Jump(l.latch, l.header);
	return owner;
}

uint32_t Convert(Loop& loop) {
	return Spirv::ConvertExecVoteBranches(loop.program).loops;
}

} // namespace

int main() {
	{
		auto loop = Make({});
		Check(Convert(*loop) == 1u, "guarded loop converts");
		const auto* condition = loop->body->condition.Resolve().TryInstruction();
		Check(condition != nullptr && condition->GetOpcode() == ValueOpcode::LogicalNot &&
		          condition->Arg(0).Resolve() == Value(loop->predicate),
		      "the exit tests the lane's own predicate");
		const auto* carried = loop->value->Arg(1).Resolve().TryInstruction();
		Check(carried != nullptr && carried->GetOpcode() == ValueOpcode::IAdd32,
		      "the EXEC select is gone: the loop carries the new value itself");
		Check(loop->active->Arg(1).IsImmediate() && loop->active->Arg(1).U1(), "a lane that iterates is active");
		Check(loop->active->Arg(0).Resolve().TryInstruction() != nullptr, "the entry value of the Phi stays");
	}
	{
		auto loop = Make({.gated = false});
		Check(Convert(*loop) == 0u, "a value not gated by EXEC keeps the vote");
	}
	{
		auto loop = Make({.monotone = false});
		Check(Convert(*loop) == 0u, "EXEC that can come back keeps the vote");
	}
	{
		auto loop = Make({.use_counter = true});
		Check(Convert(*loop) == 0u, "a scalar read after the loop keeps the vote");
	}
	{
		auto loop = Make({.store_wide = true});
		Check(Convert(*loop) == 0u, "a cross-lane operation keeps the vote");
	}
	std::printf("%s\n", g_failed == 0 ? "LaneLoopTests: all passed" : "LaneLoopTests: FAILED");
	return g_failed == 0 ? 0 : 1;
}
