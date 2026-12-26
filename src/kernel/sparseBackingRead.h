#ifndef KYTY_KERNEL_SPARSE_BACKING_READ_H_
#define KYTY_KERNEL_SPARSE_BACKING_READ_H_

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace Libs::LibKernel::Memory::SparseBackingRead {

inline bool ReadAt(int fd, uint8_t* output, uint64_t offset, uint64_t bytes) {
    while (bytes != 0) {
        const auto count = pread(fd, output,
            static_cast<size_t>(std::min<uint64_t>(bytes, 1024 * 1024)),
            static_cast<off_t>(offset));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        output += count;
        offset += static_cast<uint64_t>(count);
        bytes -= static_cast<uint64_t>(count);
    }
    return true;
}

// fd belongs to the fixed-size shared backing store. All data transfers use explicit
// offsets, so concurrent SEEK_DATA calls never consume another reader's position.
inline bool Read(int fd, uint8_t* output, uint64_t offset, uint64_t bytes, uint64_t file_size) {
    if (output == nullptr || fd < 0 || offset > file_size || bytes > file_size - offset)
        return false;
    // A read of a hole returns zeros and allocates nothing, so a seek only spares the copy.
#ifdef SEEK_DATA
    if (bytes > 64 * 1024) {
        off_t data;
        do { data = lseek(fd, static_cast<off_t>(offset), SEEK_DATA); }
        while (data < 0 && errno == EINTR);
        const bool empty = data < 0 && errno == ENXIO;
        if (empty || data > static_cast<off_t>(offset)) {
            const auto hole = empty ? bytes : std::min(bytes, static_cast<uint64_t>(data) - offset);
            std::memset(output, 0, hole);
            output += hole;
            offset += hole;
            bytes -= hole;
        }
        // Never ask for SEEK_HOLE: tmpfs walks every page up to the next hole, which is not
        // bounded by this read. With 3 GiB in use, 10 MiB took 22 ms instead of 1.4 ms.
    }
#endif
    return ReadAt(fd, output, offset, bytes);
}

} // namespace Libs::LibKernel::Memory::SparseBackingRead
#endif
