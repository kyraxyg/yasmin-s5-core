#include "graphics/host_gpu/renderer/pipeline/recordFile.h"

#include <atomic>
#include <cstdlib>
#include <fstream>
#include <string>
#include <unistd.h>

namespace Log { void WriteToConsoleAndLog(std::string_view) {} }

using namespace Libs::Graphics;
namespace fs = std::filesystem;

static void Check(bool ok, const char* text) {
	if (ok) return;
	std::fprintf(stderr, "RecordFileTests: failed: %s\n", text);
	std::abort();
}

static std::vector<uint8_t> Payload(uint32_t seed, size_t size) {
	std::vector<uint8_t> bytes(size);
	for (size_t i = 0; i < size; ++i) bytes[i] = static_cast<uint8_t>(seed * 31u + i * 7u);
	return bytes;
}

int main() {
	const auto dir  = fs::temp_directory_path() / ("yasmin_record_" + std::to_string(getpid()));
	const auto path = dir / "a.bin";
	{
		auto file = RecordFile::Open(path, 7, 1u << 20u);
		Check(file != nullptr, "create");
		for (uint32_t i = 0; i < 100; ++i) {
			file->Append(i % 3, {i, 1}, Payload(i, i * 5));
			const auto read = file->Read(i % 3, {i, 1});
			Check(read && *read == Payload(i, i * 5), "read back before or after the write");
		}
		file->Append(0, {0, 1}, Payload(9, 9)); // exists: ignored
		file->Flush();
		Check(file->Read(0, {0, 1})->empty(), "duplicate replaced a record");
	}
	const auto whole = fs::file_size(path);
	{
		auto file = RecordFile::Open(path, 7, 1u << 20u);
		Check(fs::file_size(path) == whole, "a clean file changed on open");
		const auto ids = file->List(1);
		Check(ids.size() == 33 && ids[0].low == 1 && ids[32].low == 97, "list order");
		for (uint32_t i = 0; i < 100; ++i) Check(*file->Read(i % 3, {i, 1}) == Payload(i, i * 5), "reopen");
		Check(!file->Contains(1, {0, 1}) && !file->Read(5, {0, 1}), "unknown record");
	}
	// Every cut length: only whole records survive, and appending goes on behind them.
	for (uintmax_t cut = whole - 540; cut < whole; cut += 7) {
		const auto torn = dir / "torn.bin";
		fs::copy_file(path, torn, fs::copy_options::overwrite_existing);
		fs::resize_file(torn, cut);
		{
			auto file = RecordFile::Open(torn, 7, 1u << 20u);
			Check(file->Contains(1, {97, 1}) == (cut >= whole - 40 - 495 - 40 - 490), "torn tail");
			Check(!file->Contains(0, {99, 1}), "torn record accepted");
			file->Append(2, {500, 0}, Payload(5, 50));
		}
		auto file = RecordFile::Open(torn, 7, 1u << 20u);
		Check(*file->Read(2, {500, 0}) == Payload(5, 50) && *file->Read(1, {1, 1}) == Payload(1, 5), "append after cut");
	}
	// A damaged payload is refused; a new copy can replace it.
	{
		std::fstream raw(path, std::ios::in | std::ios::out | std::ios::binary);
		raw.seekp(static_cast<std::streamoff>(whole - 3));
		raw.put('\x55').put('\x66');
	}
	{
		auto file = RecordFile::Open(path, 7, 1u << 20u);
		Check(!file->Read(0, {99, 1}), "damaged payload accepted");
		file->Forget(0, {99, 1});
		file->Append(0, {99, 1}, Payload(99, 495));
	}
	Check(*RecordFile::Open(path, 7, 1u << 20u)->Read(0, {99, 1}) == Payload(99, 495), "replacement lost");
	// Size limit and signature.
	{
		auto file = RecordFile::Open(dir / "small.bin", 1, 200);
		file->Append(0, {1, 0}, Payload(1, 100));
		file->Append(0, {2, 0}, Payload(1, 100));
		Check(file->Contains(0, {1, 0}) && !file->Contains(0, {2, 0}), "size limit");
	}
	Check(RecordFile::Open(path, 8, 1u << 20u)->List(0).empty(), "another signature kept records");
	Check(fs::file_size(path) == 16, "another signature kept bytes");
	// Concurrent use.
	{
		auto                     file = RecordFile::Open(dir / "threads.bin", 1, 64u << 20u);
		std::vector<std::thread> threads;
		for (uint32_t t = 0; t < 4; ++t) {
			threads.emplace_back([&, t] {
				for (uint32_t i = 0; i < 2000; ++i) {
					file->Append(t % 2, {i, 0}, Payload(i, i % 300));
					const auto read = file->Read(t % 2, {i / 2, 0});
					Check(read && *read == Payload(i / 2, (i / 2) % 300), "concurrent read");
				}
			});
		}
		for (auto& thread: threads) thread.join();
	}
	Check(RecordFile::Open(dir / "threads.bin", 1, 64u << 20u)->List(1).size() == 2000, "concurrent records");
	fs::remove_all(dir);
	std::puts("RecordFileTests: all cases passed");
}
