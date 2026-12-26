#include "graphics/host_gpu/renderer/pipeline/recordFile.h"

#include "common/logging/log.h"

#include <algorithm>
#include <cstring>
#include <fmt/format.h>
#include <system_error>
#include <utility>
#include <xxhash.h>

namespace Libs::Graphics {

namespace {

constexpr char     FileMagic[8] = {'K', 'Y', 'R', 'E', 'C', 'F', '0', '1'};
constexpr uint32_t RecordMagic  = 0x43455259u; // "YREC"
constexpr uint64_t HeaderBytes  = sizeof(FileMagic) + sizeof(uint64_t);

struct RecordHeader {
	uint32_t magic = RecordMagic;
	uint32_t type  = 0;
	RecordId id;
	uint64_t check  = 0; // of the payload
	uint32_t size   = 0;
	uint32_t header = 0; // XXH32 of the fields above: the index trusts them without the payload
};
static_assert(sizeof(RecordHeader) == 40);

uint32_t HeaderCheck(const RecordHeader& header) {
	return XXH32(&header, offsetof(RecordHeader, header), 0);
}

void FileLog(const std::string& line) {
	Log::WriteToConsoleAndLog("Prepared shaders: " + line + "\n");
}

bool Seek(std::FILE* file, uint64_t offset) {
#if defined(_WIN32)
	return _fseeki64(file, static_cast<long long>(offset), SEEK_SET) == 0;
#else
	return fseeko(file, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
}

std::FILE* OpenFile(const std::filesystem::path& path, const char* mode) {
	return std::fopen(path.string().c_str(), mode);
}

} // namespace

std::unique_ptr<RecordFile> RecordFile::Open(const std::filesystem::path& path, uint64_t signature,
                                             uint64_t max_bytes) {
	std::error_code error;
	std::filesystem::create_directories(path.parent_path(), error);
	auto file         = std::unique_ptr<RecordFile>(new RecordFile());
	file->m_path      = path;
	file->m_max_bytes = max_bytes;

	const bool     exists = std::filesystem::is_regular_file(path, error);
	const uint64_t size   = exists ? std::filesystem::file_size(path, error) : 0;
	uint64_t       good   = 0;
	if (exists && !error && size >= HeaderBytes) {
		if (std::FILE* in = OpenFile(path, "rb"); in != nullptr) {
			// Header-sized reads at many offsets: stdio's read-ahead would only be thrown away.
			std::setvbuf(in, nullptr, _IONBF, 0);
			char     magic[sizeof(FileMagic)] = {};
			uint64_t stored                   = 0;
			if (std::fread(magic, sizeof(magic), 1, in) == 1 &&
			    std::fread(&stored, sizeof(stored), 1, in) == 1 &&
			    std::memcmp(magic, FileMagic, sizeof(magic)) == 0 && stored == signature) {
				good = HeaderBytes;
				RecordHeader header;
				while (size - good >= sizeof(header) && Seek(in, good) &&
				       std::fread(&header, sizeof(header), 1, in) == 1 && header.magic == RecordMagic &&
				       header.header == HeaderCheck(header) &&
				       header.size <= size - good - sizeof(header)) {
					good += sizeof(header);
					file->m_index[{header.type, header.id}] = {.offset = good,
					                                           .size   = header.size,
					                                           .check  = header.check,
					                                           .order  = file->m_order++};
					good += header.size;
				}
			}
			std::fclose(in);
		}
	}
	if (good != 0) {
		if (good != size) {
			FileLog(fmt::format("{}: dropping {} bytes after the last complete record", path.string(),
			                    size - good));
			std::filesystem::resize_file(path, good, error);
		}
		file->m_out = error ? nullptr : OpenFile(path, "ab");
	} else {
		file->m_out = OpenFile(path, "wb");
		if (file->m_out != nullptr &&
		    (std::fwrite(FileMagic, sizeof(FileMagic), 1, file->m_out) != 1 ||
		     std::fwrite(&signature, sizeof(signature), 1, file->m_out) != 1 ||
		     std::fflush(file->m_out) != 0)) {
			std::fclose(file->m_out);
			file->m_out = nullptr;
		}
		good = HeaderBytes;
	}
	if (file->m_out == nullptr) {
		FileLog(fmt::format("cannot write {}", path.string()));
		return nullptr;
	}
	file->m_in = OpenFile(path, "rb");
	if (file->m_in == nullptr) {
		FileLog(fmt::format("cannot read {}", path.string()));
		return nullptr;
	}
	file->m_size   = good;
	file->m_writer = std::thread([raw = file.get()] { raw->WriterMain(); });
	return file;
}

RecordFile::~RecordFile() {
	if (m_writer.joinable()) {
		{
			const std::lock_guard lock(m_mutex);
			m_stop = true;
		}
		m_wake.notify_all();
		m_writer.join();
	}
	if (m_out != nullptr) std::fclose(m_out);
	if (m_in != nullptr) std::fclose(m_in);
}

bool RecordFile::Contains(uint32_t type, const RecordId& id) const {
	const std::lock_guard lock(m_mutex);
	return m_index.contains({type, id});
}

std::optional<std::vector<uint8_t>> RecordFile::Read(uint32_t type, const RecordId& id) const {
	Entry entry;
	{
		const std::lock_guard lock(m_mutex);
		const auto            found = m_index.find({type, id});
		if (found == m_index.end()) return std::nullopt;
		entry = found->second;
	}
	if (entry.queued != nullptr) return *entry.queued;
	std::vector<uint8_t> payload(entry.size);
	{
		const std::lock_guard lock(m_read_mutex);
		if (!Seek(m_in, entry.offset) ||
		    (entry.size != 0 && std::fread(payload.data(), entry.size, 1, m_in) != 1)) {
			std::clearerr(m_in);
			return std::nullopt;
		}
	}
	if (XXH3_64bits(payload.data(), payload.size()) != entry.check) return std::nullopt;
	return payload;
}

void RecordFile::Append(uint32_t type, const RecordId& id, std::vector<uint8_t> payload) {
	const auto check = XXH3_64bits(payload.data(), payload.size());
	{
		const std::lock_guard lock(m_mutex);
		const Key             key {type, id};
		if (m_failed || m_index.contains(key)) return;
		if (payload.size() > UINT32_MAX ||
		    m_size + sizeof(RecordHeader) + payload.size() > m_max_bytes) {
			if (!std::exchange(m_full, true)) {
				FileLog(fmt::format("{} reached {} MiB; not adding more", m_path.string(),
				                    m_max_bytes >> 20u));
			}
			return;
		}
		m_size += sizeof(RecordHeader);
		Entry entry {.offset = m_size,
		             .size   = static_cast<uint32_t>(payload.size()),
		             .check  = check,
		             .order  = m_order++,
		             .queued = std::make_shared<const std::vector<uint8_t>>(std::move(payload))};
		m_size += entry.size;
		m_index.emplace(key, std::move(entry));
		m_queue.push_back(key);
	}
	m_wake.notify_one();
}

std::vector<RecordId> RecordFile::List(uint32_t type) const {
	std::vector<std::pair<uint64_t, RecordId>> found;
	{
		const std::lock_guard lock(m_mutex);
		for (const auto& [key, entry]: m_index) {
			if (key.type == type) found.emplace_back(entry.order, key.id);
		}
	}
	std::ranges::sort(found);
	std::vector<RecordId> ids;
	ids.reserve(found.size());
	for (const auto& [order, id]: found) ids.push_back(id);
	return ids;
}

void RecordFile::Forget(uint32_t type, const RecordId& id) {
	const std::lock_guard lock(m_mutex);
	const auto            found = m_index.find({type, id});
	// The writer still needs a queued one, and that one cannot be damaged.
	if (found != m_index.end() && found->second.queued == nullptr) m_index.erase(found);
}

void RecordFile::Flush() {
	std::unique_lock lock(m_mutex);
	m_idle.wait(lock, [this] { return m_queue.empty() && !m_busy; });
}

void RecordFile::WriterMain() {
	std::unique_lock lock(m_mutex);
	for (;;) {
		m_wake.wait(lock, [this] { return m_stop || !m_queue.empty(); });
		if (m_queue.empty()) return;
		const auto key = m_queue.front();
		m_queue.pop_front();
		const auto& entry   = m_index.at(key);
		const auto  payload = entry.queued;
		RecordHeader header {.type = key.type, .id = key.id, .check = entry.check, .size = entry.size};
		header.header   = HeaderCheck(header);
		const bool last = m_queue.empty();
		m_busy          = true;
		const bool skip = m_failed;
		lock.unlock();
		const bool ok = !skip && std::fwrite(&header, sizeof(header), 1, m_out) == 1 &&
		                (payload->empty() || std::fwrite(payload->data(), payload->size(), 1, m_out) == 1) &&
		                (!last || std::fflush(m_out) == 0);
		lock.lock();
		m_busy = false;
		if (!ok) {
			// Later records would land at other offsets than the index says: stop using the disk.
			// The next start cuts the torn record off.
			if (!std::exchange(m_failed, true)) {
				FileLog(fmt::format("write to {} failed; not adding more", m_path.string()));
			}
		}
		// Readers of an entry without `queued` go to the file, so it must be flushed by then.
		m_unflushed.push_back(key);
		if (last || !ok) {
			for (const auto& written: m_unflushed) {
				if (const auto found = m_index.find(written); found != m_index.end()) {
					if (m_failed) {
						m_index.erase(found);
					} else {
						found->second.queued.reset();
					}
				}
			}
			m_unflushed.clear();
		}
		if (m_queue.empty()) m_idle.notify_all();
	}
}

} // namespace Libs::Graphics
