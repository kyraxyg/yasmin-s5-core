#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_RECORDFILE_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_RECORDFILE_H_

#include <compare>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <thread>
#include <unordered_map>
#include <vector>

namespace Libs::Graphics {

struct RecordId {
	uint64_t low  = 0;
	uint64_t high = 0;

	auto operator<=>(const RecordId&) const = default;
};

struct RecordIdHash {
	size_t operator()(const RecordId& id) const { return static_cast<size_t>(id.low ^ id.high); }
};

// An append-only file of (type, id) -> bytes. Opening reads only the record headers, so its time
// does not depend on the payload size and nothing is kept in memory but the index. Payloads are
// read on demand and checked with XXH3; writes happen on a thread of the file, in order.
//
// A file with another signature is started over. A torn tail (Android ends apps without notice)
// is cut off at the last complete record. All methods may be called from any thread.
class RecordFile {
public:
	// Null (with the reason logged) when the file cannot be created.
	static std::unique_ptr<RecordFile> Open(const std::filesystem::path& path, uint64_t signature,
	                                        uint64_t max_bytes);
	~RecordFile(); // writes what is queued
	RecordFile(const RecordFile&)            = delete;
	RecordFile& operator=(const RecordFile&) = delete;

	[[nodiscard]] bool Contains(uint32_t type, const RecordId& id) const;
	// Empty for an unknown or damaged record. Queued records are found as well.
	[[nodiscard]] std::optional<std::vector<uint8_t>> Read(uint32_t type, const RecordId& id) const;
	// Ignored when the record exists or the file is full.
	void Append(uint32_t type, const RecordId& id, std::vector<uint8_t> payload);
	// The ids of one type, in file order.
	[[nodiscard]] std::vector<RecordId> List(uint32_t type) const;
	// Forgets a record of this run's index (a damaged one), so that Append writes a new one. The
	// newest record of an id wins when the file is opened.
	void Forget(uint32_t type, const RecordId& id);
	// Returns once everything queued so far is written.
	void Flush();

private:
	struct Key {
		uint32_t type = 0;
		RecordId id;
		bool     operator==(const Key&) const = default;
	};
	struct KeyHash {
		size_t operator()(const Key& key) const { return RecordIdHash {}(key.id) * 31u + key.type; }
	};
	struct Entry {
		uint64_t                                    offset = 0; // of the payload
		uint32_t                                    size   = 0;
		uint64_t                                    check  = 0;
		uint64_t                                    order  = 0;
		std::shared_ptr<const std::vector<uint8_t>> queued; // until the writer is done with it
	};

	RecordFile() = default;
	void WriterMain();

	std::filesystem::path                   m_path;
	uint64_t                                m_max_bytes = 0;
	mutable std::mutex                      m_mutex; // everything below
	std::unordered_map<Key, Entry, KeyHash> m_index;
	std::deque<Key>                         m_queue;
	uint64_t                                m_size  = 0; // including queued records
	uint64_t                                m_order = 0;
	bool                                    m_full   = false;
	bool                                    m_failed = false;
	bool                                    m_busy   = false;
	bool                                    m_stop   = false;
	std::condition_variable                 m_wake;
	std::condition_variable                 m_idle;
	std::vector<Key>                        m_unflushed;     // written, still in stdio's buffer
	std::FILE*                              m_out = nullptr; // the writer's
	mutable std::mutex                      m_read_mutex;
	mutable std::FILE*                      m_in = nullptr;
	std::thread                             m_writer;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_RECORDFILE_H_
