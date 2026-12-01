/* PARITY-TEXT: the ONE test-side copy of gutil_reset_font's glyph-width
 * rule, for suites that measure a font PNG without the font texture.
 *
 * [mcb173-retromcp FontRenderer.java:34-60] per atlas cell, scan columns
 * from the RIGHT for the last one holding a pixel whose blue byte is
 * non-zero; charWidth = that column + 2, and the space (cell 32) is forced
 * to column 2 (advance 4). gui_util.c stores charWidth - 1 in 8ths of a
 * cell (callers add 1), so this fills out[] the same way: (last + 1) * 8 /
 * cell width, space 3. Keep it identical to gutil_reset_font
 * (test_beta_text_parity pins that function against the decompile). */
#ifndef TESTS_SUPPORT_BETA_FONT_WIDTHS_H
#define TESTS_SUPPORT_BETA_FONT_WIDTHS_H

#include <stdint.h>

static inline void beta_font_widths_rgba(const unsigned char* px, unsigned w,
										 unsigned h, uint8_t out[256]) {
	unsigned cw = w / 16, ch = h / 16;
	for(unsigned cell = 0; cell < 256; cell++) {
		int last = -1;
		for(int x = (int)cw - 1; x >= 0 && last < 0; x--)
			for(unsigned y = 0; y < ch; y++) {
				const unsigned char* p
					= px + 4 * ((cell / 16 * ch + y) * w + cell % 16 * cw
								+ (unsigned)x);
				if(p[2]) {
					last = x;
					break;
				}
			}
		out[cell] = (uint8_t)((unsigned)(last + 1) * 8 / cw);
	}
	out[' '] = 3;
}

#endif
