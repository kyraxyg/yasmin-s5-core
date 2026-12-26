#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace Libs::Graphics {

// Buffers that draws of one render pass write with atomics whose order cannot be observed (an
// unsigned maximum with an unused result). Consecutive draws that only do this to the same buffers
// need no barrier between them, so they need not split the pass. A draw that reads one of the
// buffers, or writes another one, still does.
class AtomicPassWrites {
public:
	struct Range {
		uint64_t address = 0;
		uint64_t size    = 0;
	};
	static constexpr uint32_t MaxRanges = 8;

	[[nodiscard]] bool Empty() const noexcept { return m_count == 0; }
	void               Clear() noexcept { m_count = 0; }

	[[nodiscard]] bool Overlaps(uint64_t address, uint64_t size) const noexcept {
		for (const auto& range: std::span {m_ranges.data(), m_count}) {
			if (size != 0 && address < range.address + range.size && range.address < address + size) {
				return true;
			}
		}
		return false;
	}
	// Whether an earlier draw of the pass wrote the whole range, so that nothing since the start of
	// the pass read it and the barrier before that draw covers this one.
	[[nodiscard]] bool Covers(uint64_t address, uint64_t size) const noexcept {
		for (const auto& range: std::span {m_ranges.data(), m_count}) {
			if (address >= range.address && size <= range.size &&
			    address - range.address <= range.size - size) {
				return true;
			}
		}
		return false;
	}
	[[nodiscard]] bool Covers(const AtomicPassWrites& other) const noexcept {
		for (const auto& range: std::span {other.m_ranges.data(), other.m_count}) {
			if (!Covers(range.address, range.size)) {
				return false;
			}
		}
		return true;
	}
	// False if there is no room or the range is invalid: the caller ends the pass instead.
	[[nodiscard]] bool Add(uint64_t address, uint64_t size) noexcept {
		if (address == 0 || size == 0 || size > UINT64_MAX - address) {
			return false;
		}
		if (Covers(address, size)) {
			return true;
		}
		if (m_count == MaxRanges) {
			return false;
		}
		m_ranges[m_count++] = {address, size};
		return true;
	}
	[[nodiscard]] bool Add(const AtomicPassWrites& other) noexcept {
		for (const auto& range: std::span {other.m_ranges.data(), other.m_count}) {
			if (!Add(range.address, range.size)) {
				return false;
			}
		}
		return true;
	}

private:
	std::array<Range, MaxRanges> m_ranges {};
	uint32_t                     m_count = 0;
};

} // namespace Libs::Graphics
