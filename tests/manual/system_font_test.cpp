#include "libs/systemFont.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "../../3rdparty/stb/stb_truetype.h"
#pragma GCC diagnostic pop

static void Check(bool ok, const char* what, int code = 0) {
	if (!ok) {
		std::fprintf(stderr, "FAIL: %s (U+%04X)\n", what, static_cast<unsigned>(code));
		std::exit(1);
	}
}

int main() {
	for (const bool bold: {false, true}) {
		const auto     data = Libs::Font::EmbeddedSystemFont(bold);
		stbtt_fontinfo font {};
		Check(data.size() > 100'000 && stbtt_InitFont(&font, data.data(), 0) != 0, "the font loads");
		const float scale = stbtt_ScaleForMappingEmToPixels(&font, 32.0f);
		// Turkish letters, then the other launcher languages that use this script.
		for (const int code: std::initializer_list<int> {0xC7, 0xE7, 0x11E, 0x11F, 0x130, 0x131, 0xD6, 0xF6, 0x15E, 0x15F, 0xDC, 0xFC,
		                      0xC4, 0xDF, 0xE9, 0xF1, 0xE3, 0xF5, 0x153, 'A', '?'}) {
			Check(stbtt_FindGlyphIndex(&font, code) != 0, "glyph missing", code);
			int  w = 0, h = 0, ink = 0;
			auto* image = stbtt_GetCodepointBitmap(&font, scale, scale, code, &w, &h, nullptr, nullptr);
			for (int i = 0; i < w * h; i++) ink += image[i] != 0;
			Check(ink > 20, "glyph is empty", code);
			stbtt_FreeBitmap(image, nullptr);
		}
	}
	std::puts("system font: ok");
}
