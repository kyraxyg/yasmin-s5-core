// PrepareAhead::Task and Thread: tasks run in order and once; a task the recorder takes first never
// runs; Resolve() returns only after a started task ended, so the item can be freed right after it.
#include "graphics/host_gpu/renderer/prepareAhead.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>
#include <vector>

using namespace Libs::Graphics;
using PrepareAhead::Task;

static void Check(bool ok, const char* message) {
	if (!ok) {
		std::fprintf(stderr, "PrepareAheadTests: failed: %s\n", message);
		std::abort();
	}
}

int main() {
	std::atomic<bool> done {false};
	std::thread([&done] {
		for (int i = 0; i < 600 && !done.load(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
		Check(done.load(), "hang");
	}).detach();
	{
		bool ran = false;
		Task taken([&ran] { return ran = true; });
		Check(taken.Resolve() == Task::Result::Late, "an unstarted task is late");
		taken.Run();
		Check(!ran, "a taken task does not run");
		Task good([] { return true; });
		good.Run();
		Check(good.Resolve() == Task::Result::Ready, "ready");
		Task bad([] { return false; });
		bad.Run();
		Check(bad.Resolve() == Task::Result::Failed, "failed");
	}
	Check(!PrepareAhead::OnThread(), "the main thread is not the prepare thread");
	PrepareAhead::Thread thread;
	std::atomic<bool>    recorder_reads {false};
	uint64_t             last = 0, ready = 0, late = 0, failed = 0;
	for (uint64_t round = 0; round < 3000; round++) {
		struct Item {
			uint64_t value = 0;
			~Item() { value = ~uint64_t {0}; }
		};
		std::vector<std::unique_ptr<Item>> items;
		std::vector<std::shared_ptr<Task>> tasks;
		for (uint64_t i = 0; i < 64; i++) {
			items.push_back(std::make_unique<Item>());
			auto* item = items.back().get();
			tasks.push_back(std::make_shared<Task>([item, i, round, &last] {
				Check(PrepareAhead::OnThread(), "tasks run on the prepare thread");
				const auto order = round * 64 + i + 1;
				Check(order > last, "in order");
				last = order;
				if ((order & 255) == 0) std::this_thread::sleep_for(std::chrono::microseconds(200));
				item->value = order;
				return order % 7 != 0;
			}));
			thread.Submit(tasks.back());
		}
		for (uint64_t i = 0; i < 64; i++) {
			const auto order  = round * 64 + i + 1;
			const auto result = tasks[i]->Resolve();
			if (result == Task::Result::Late) {
				Check(items[i]->value == 0, "a late item is untouched");
				late++;
			} else {
				Check(items[i]->value == order, "the result is visible");
				Check((result == Task::Result::Ready) == (order % 7 != 0), "the result matches");
				(result == Task::Result::Ready ? ready : failed)++;
			}
			items[i].reset();
			tasks[i].reset();
		}
	}
	done = true;
	Check(ready + late + failed == 3000 * 64 && ready != 0, "every task was resolved");
	std::printf("PrepareAheadTests: ok (ready %llu, late %llu, failed %llu)\n", (unsigned long long)ready,
	            (unsigned long long)late, (unsigned long long)failed);
}
