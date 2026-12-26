#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>

// When KYTY_UPSCALE_PROBE records, separate from the recording so it can be tested.
namespace Libs::Graphics::UpscaleProbe {

struct Policy {
	// Four flips in a row hold at least three whole frames: enough to see camera jitter change and
	// history images swap. Repeats reach gameplay whatever the length of the intro.
	static constexpr uint32_t FirstFlip     = 600;
	static constexpr double   Interval      = 40.0; // seconds: a slow scene must get its shots too
	static constexpr uint32_t FlipsPerShot  = 4;
	static constexpr uint32_t MaxShots      = 8;
	static constexpr size_t   MaxShotBytes  = size_t {1536} * 1024;
	static constexpr size_t   MaxTotalBytes = size_t {15} * 1024 * 1024; // the report keeps 16 MiB per file
	static constexpr size_t   MaxShotsBytes = size_t {11} * 1024 * 1024; // the rest is for shader code

	/// Call once per flip. 1-based shot that this flip belongs to, 0 for none.
	[[nodiscard]] constexpr uint32_t Shot(uint64_t flip, double seconds) noexcept {
		if (m_shot != 0 && flip - m_first_flip < FlipsPerShot) {
			return m_shot;
		}
		if (flip < FirstFlip || m_shot == MaxShots || (m_shot != 0 && seconds - m_start < Interval)) {
			return 0;
		}
		m_first_flip = flip;
		m_start      = seconds;
		return ++m_shot;
	}

	[[nodiscard]] static constexpr bool MayWritePass(size_t shot_bytes, size_t total_bytes, size_t add) noexcept {
		return shot_bytes + add <= MaxShotBytes && total_bytes + add <= MaxShotsBytes;
	}

	[[nodiscard]] static constexpr bool MayWriteCode(size_t file_bytes, size_t add) noexcept {
		return file_bytes + add <= MaxTotalBytes;
	}

	[[nodiscard]] static bool Wanted(const char* value) noexcept {
		return value != nullptr && value[0] == '1' && value[1] == '\0';
	}

private:
	uint32_t m_shot       = 0;
	uint64_t m_first_flip = 0;
	double   m_start      = 0.0;
};

} // namespace Libs::Graphics::UpscaleProbe
