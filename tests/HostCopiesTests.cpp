// HostCopies: copies run in order, Wait sees every copy it counts, and the end finishes the rest.
#include "graphics/host_gpu/renderer/hostCopies.h"

#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <vector>

namespace {
void Check(bool ok, const char* what) {
	if (!ok) {
		std::printf("FAILED: %s\n", what);
		std::exit(1);
	}
}
} // namespace

int main() {
	constexpr int    Copies = 20000;
	std::vector<int> target(Copies, -1);
	int              next = 0;
	{
		Libs::Graphics::HostCopies copies;
		copies.Wait(0); // nothing queued, no thread
		std::thread submit;
		for (int i = 0; i < Copies; i++) {
			copies.Queue([&target, &next, i] {
				target[i] = next == i ? i : -2;
				next++;
			});
			if (i % 1000 == 999) { // a submission, on another thread as with the submit thread
				const auto count = copies.Queued();
				if (submit.joinable()) submit.join();
				submit = std::thread([&, count] {
					copies.Wait(count);
					for (uint64_t k = 0; k < count; k++) Check(target[k] == static_cast<int>(k), "copied before Wait returns");
				});
			}
		}
		submit.join();
		for (int i = 0; i < 100; i++) copies.Queue([&next] { next++; });
	}
	Check(next == Copies + 100, "the end finishes queued copies");
	std::printf("host copies: ok\n");
}
