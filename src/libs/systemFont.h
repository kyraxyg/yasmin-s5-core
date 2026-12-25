#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

// The console's system font is not in a game's files, so games that ask for it get Roboto. It is
// embedded: looking for the source tree at run time never worked in the Android app, where games
// fell back to a DOS font whose code 0xC7 is a box-drawing line instead of C with cedilla.

// Relative to the repository root unless the build gives an absolute path.
#ifndef KYTY_FONT_DIR
#define KYTY_FONT_DIR "src/libs/fonts"
#endif

#if defined(__ELF__)
#define KYTY_EMBED_FONT(symbol, file)                                                              \
	__asm__(".pushsection .rodata." #symbol ",\"a\",%progbits\n"                                   \
	        ".balign 16\n"                                                                         \
	        ".hidden " #symbol "_begin\n.globl " #symbol "_begin\n" #symbol "_begin:\n"            \
	        ".incbin \"" KYTY_FONT_DIR "/" file "\"\n"                                             \
	        ".hidden " #symbol "_end\n.globl " #symbol "_end\n" #symbol "_end:\n"                  \
	        ".popsection\n");                                                                      \
	extern "C" __attribute__((visibility("hidden"))) const uint8_t symbol##_begin[];               \
	extern "C" __attribute__((visibility("hidden"))) const uint8_t symbol##_end[];

// Include this header in one source file only: it defines the data.
KYTY_EMBED_FONT(kyty_font_regular, "Roboto-Regular.ttf")
KYTY_EMBED_FONT(kyty_font_bold, "Roboto-Bold.ttf")
#undef KYTY_EMBED_FONT
#endif

namespace Libs::Font {

[[nodiscard]] inline std::span<const uint8_t> EmbeddedSystemFont([[maybe_unused]] bool bold) {
#if defined(__ELF__)
	const auto* begin = bold ? kyty_font_bold_begin : kyty_font_regular_begin;
	const auto* end   = bold ? kyty_font_bold_end : kyty_font_regular_end;
	return {begin, static_cast<size_t>(end - begin)};
#else
	return {};
#endif
}

} // namespace Libs::Font
