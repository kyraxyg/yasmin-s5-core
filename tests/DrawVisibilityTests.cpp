// DrawVisibility against a small world: objects that are seen or not per frame, draws that share a key,
// and results that come back some frames later, now and then not at all.
#include "graphics/host_gpu/renderer/drawVisibility.h"

#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <random>
#include <vector>

using Libs::Graphics::DrawVisibility;

namespace {

#define CHECK(condition)                                                                           \
	do {                                                                                           \
		if (!(condition)) {                                                                        \
			std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                   \
			std::exit(1);                                                                          \
		}                                                                                          \
	} while (false)

constexpr auto kColor = DrawVisibility::Kind::Color;

DrawVisibility::Policy Dropping(uint64_t samples = 0, uint32_t every = 8) {
	return {.samples = samples, .every = every, .visible = 4, .confirm = 2, .drop = true};
}

void HiddenDrawIsDroppedAndComesBack() {
	DrawVisibility table;
	const auto     policy  = Dropping();
	const uint64_t key     = 0x1234567890abcdefull;
	uint64_t       samples = 0;
	uint32_t       frame = 10, drawn = 0, dropped = 0;
	const auto     step = [&] {
        const auto answer = table.Ask(key, frame, policy, kColor, 3);
        CHECK(!(answer.skip && answer.sample));
        if (answer.sample) table.Deliver({{.key = key, .frame = frame, .samples = samples}});
        (answer.skip ? dropped : drawn)++;
        frame++;
        return answer;
	};
	CHECK(step().sample); // never seen: counted at once
	CHECK(step().sample); // hidden once: counted again
	for (int i = 0; i < 100; i++) step();
	CHECK(dropped > 80 && drawn > 5);
	// It appears: drawn again after at most one interval, and from then on in every frame.
	samples     = 5;
	int waiting = 0;
	while (step().skip) CHECK(++waiting <= 12);
	for (int i = 0; i < 50; i++) CHECK(!step().skip);
	CHECK(table.Get(kColor).revealed == 1);
}

void SharedKeyNeedsAllHidden() {
	DrawVisibility table;
	const auto     policy = Dropping();
	for (uint32_t frame = 1; frame < 200; frame++) {
		std::vector<DrawVisibility::Result> results;
		uint32_t                            sampled = 0;
		for (int draw = 0; draw < 5; draw++) {
			const auto answer = table.Ask(77, frame, policy, kColor, 1);
			CHECK(!answer.skip); // the fifth one is on the screen
			if (answer.sample) {
				sampled++;
				results.push_back({.key = 77, .frame = frame, .samples = draw == 4 ? 9u : 0u});
			}
		}
		CHECK(sampled == 0 || sampled == 5);
		table.Deliver(results);
	}
}

void UnknownNeverHides() {
	DrawVisibility table;
	const auto     policy = Dropping(1u << 20u);
	for (uint32_t frame = 1; frame < 100; frame++) {
		const auto answer = table.Ask(5, frame, policy, kColor, 1);
		CHECK(!answer.skip);
		if (answer.sample) table.Deliver({{.key = 5, .frame = frame, .samples = DrawVisibility::Unknown}});
	}
}

void AbsenceForgets() {
	DrawVisibility table;
	const auto     policy = Dropping();
	uint32_t       frame  = 1;
	for (; frame < 40; frame++) {
		if (table.Ask(9, frame, policy, kColor, 1).sample) table.Deliver({{.key = 9, .frame = frame, .samples = 0}});
	}
	frame += 5; // out of view for a while: it may be visible now
	CHECK(!table.Ask(9, frame, policy, kColor, 1).skip);
}

void CountingOnlyDropsNothing() {
	DrawVisibility table;
	auto           policy = Dropping();
	policy.drop           = false;
	for (uint32_t frame = 1; frame < 100; frame++) {
		const auto answer = table.Ask(3, frame, policy, kColor, 6);
		CHECK(!answer.skip);
		if (answer.sample) table.Deliver({{.key = 3, .frame = frame, .samples = 0}});
	}
	CHECK(table.Get(kColor).hidden > 50 && table.Get(kColor).hidden_elements == 6 * table.Get(kColor).hidden);
}

// Whatever happens, a draw is only dropped when all draws of its key passed no more than the limit in
// the last two counts that came back, and it is counted again in time.
void RandomWorld() {
	std::mt19937_64 random(7);
	for (int round = 0; round < 60; round++) {
		DrawVisibility table;
		const uint64_t limit   = random() % 3 == 0 ? random() % 20 : 0;
		const auto     policy  = Dropping(limit, 4 + static_cast<uint32_t>(random() % 12));
		const uint32_t latency = 1 + static_cast<uint32_t>(random() % 4);
		const uint32_t lost    = random() % 2 == 0 ? 0 : 50;
		struct Object {
			uint64_t              key     = 0;
			uint32_t              draws   = 1;
			uint64_t              samples = 0;
			std::vector<uint64_t> counts; // most samples of each complete count
			uint32_t              since = 0; // frames without a count
		};
		std::vector<Object> objects(200);
		for (auto& object: objects) {
			object = {.key = random() | 1u, .draws = 1 + static_cast<uint32_t>(random() % 3)};
		}
		struct Flight {
			uint32_t                            due = 0;
			std::vector<DrawVisibility::Result> results;
			std::map<size_t, uint64_t>          most;
		};
		std::deque<Flight> flights;
		uint64_t           dropped = 0, drawn = 0;
		for (uint32_t frame = 1; frame < 400; frame++) {
			while (!flights.empty() && flights.front().due <= frame) {
				table.Deliver(flights.front().results);
				for (const auto& [index, most]: flights.front().most) objects[index].counts.push_back(most);
				flights.pop_front();
			}
			Flight flight {.due = frame + latency};
			for (size_t i = 0; i < objects.size(); i++) {
				auto& object = objects[i];
				if (random() % 40 == 0) object.samples = random() % 2 == 0 ? 0 : random() % 40;
				uint32_t skipped = 0, sampled = 0;
				uint64_t most = 0;
				bool     gone = false;
				for (uint32_t draw = 0; draw < object.draws; draw++) {
					const auto answer = table.Ask(object.key, frame, policy, kColor, 1);
					CHECK(!(answer.skip && answer.sample));
					skipped += answer.skip;
					if (!answer.sample) continue;
					sampled++;
					const auto samples = draw + 1 == object.draws ? object.samples : 0;
					if (lost != 0 && random() % lost == 0) {
						gone = true; // its result never comes back
						continue;
					}
					most = std::max(most, samples);
					flight.results.push_back({.key = object.key, .frame = frame, .samples = samples});
				}
				CHECK(skipped == 0 || skipped == object.draws);
				CHECK(sampled == 0 || sampled == object.draws);
				(skipped != 0 ? dropped : drawn)++;
				if (sampled != 0 && !gone) flight.most[i] = most;
				if (skipped != 0) {
					const auto n = object.counts.size();
					CHECK(n >= 2 && object.counts[n - 1] <= limit && object.counts[n - 2] <= limit);
				}
				object.since = sampled != 0 ? 0 : object.since + 1;
				CHECK(object.since <= policy.every + policy.every / 2 + latency + 34);
			}
			flights.push_back(std::move(flight));
		}
		CHECK(dropped > 1000 && drawn > 1000);
	}
}

} // namespace

int main() {
	HiddenDrawIsDroppedAndComesBack();
	SharedKeyNeedsAllHidden();
	UnknownNeverHides();
	AbsenceForgets();
	CountingOnlyDropsNothing();
	RandomWorld();
	std::puts("draw visibility: ok");
	return 0;
}
