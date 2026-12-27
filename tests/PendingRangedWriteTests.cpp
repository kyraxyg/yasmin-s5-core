// QueryPendingRangedWrite (gpuPipeline.h): what a WAIT_REG_MEM on the front learns from the queued
// packets while dispatches with unknown writes are queued too.
// clang++ -std=c++20 -Isrc tests/PendingRangedWriteTests.cpp
#include "graphics/host_gpu/renderer/gpuPipeline.h"

#include <cstdio>

using namespace Libs::Graphics::GpuPipeline;

static int g_failed = 0;
#define CHECK(x) \
	do { \
		if (!(x)) { \
			std::printf("line %d: %s\n", __LINE__, #x); \
			++g_failed; \
		} \
	} while (false)

int main() {
	uint64_t value = 0;
	CHECK(QueryPendingRangedWrite(0x1000, 4, value) == PendingWriteQuery::None);

	PendingWriteTicket dispatch;
	dispatch.AddUnbounded();
	CHECK(QueryPendingWrite(0x1000, 4, value) == PendingWriteQuery::Unknown);
	CHECK(QueryPendingRangedWrite(0x1000, 4, value) == PendingWriteQuery::None);

	PendingWriteTicket label;
	label.AddImmediateRange(0x1000, 8, 0x200000001ull);
	PendingWriteTicket dispatch2;
	dispatch2.AddUnbounded();
	CHECK(QueryPendingRangedWrite(0x1000, 4, value) == PendingWriteQuery::ExactValue && value == 1);
	CHECK(QueryPendingRangedWrite(0x1004, 4, value) == PendingWriteQuery::ExactValue && value == 2);
	CHECK(QueryPendingRangedWrite(0x1000, 8, value) == PendingWriteQuery::ExactValue && value == 0x200000001ull);
	CHECK(QueryPendingRangedWrite(0x1008, 4, value) == PendingWriteQuery::None);

	// The newest write counts, and a copy's bytes are not known.
	PendingWriteTicket copy;
	copy.AddRange(0xf00, 0x200);
	CHECK(QueryPendingRangedWrite(0x1000, 4, value) == PendingWriteQuery::Unknown);
	PendingWriteTicket reset;
	reset.AddImmediateRange(0x1000, 4, 7);
	CHECK(QueryPendingRangedWrite(0x1000, 4, value) == PendingWriteQuery::ExactValue && value == 7);
	CHECK(QueryPendingRangedWrite(0x1000, 8, value) == PendingWriteQuery::Unknown);

	reset.Release();
	CHECK(QueryPendingRangedWrite(0x1000, 4, value) == PendingWriteQuery::None);

	// More queued writes than the ring holds: nothing is known until they are done.
	PendingWriteTicket many;
	for (uint32_t i = 0; i <= kPendingRingSize; i++) many.AddRange(0x100000 + i * 16ull, 4);
	CHECK(QueryPendingRangedWrite(0x1000, 4, value) == PendingWriteQuery::Unknown);
	many.Release();
	CHECK(QueryPendingRangedWrite(0x1000, 4, value) == PendingWriteQuery::None);

	std::printf(g_failed == 0 ? "all passed\n" : "%d failed\n", g_failed);
	return g_failed != 0;
}
