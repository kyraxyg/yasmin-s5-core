#pragma once
#include <cstring>

namespace Libs::Graphics {
#if defined(__ANDROID__)
inline constexpr bool kTitleWorkaroundsDefaultOn = true;
#else
inline constexpr bool kTitleWorkaroundsDefaultOn = false;
#endif

// KYTY_TITLE_WORKAROUNDS: unset or empty follows the platform, "0" is off, anything else is on.
// The inline gate in liveKnobs.h and the table lookup must agree, so both ask here.
inline bool TitleWorkaroundsWanted(const char* value, bool default_on = kTitleWorkaroundsDefaultOn) {
	return value == nullptr || *value == '\0' ? default_on : std::strcmp(value, "0") != 0;
}
} // namespace Libs::Graphics
