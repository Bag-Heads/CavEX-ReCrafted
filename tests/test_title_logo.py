#!/usr/bin/env python3
"""Approved title asset and production draw/encoder contracts.

TITLE-Q (maintainer pick r24b option Q, 2026-11-21): CAVEX slab unchanged,
small "RECRAFTED" plate (d2 column splice, original colours), logo at
(160,28), five rows 320x40 at y 176 + 48*i (Beta size and 8 px gap), 16 px
labels. Round 2 (maintainer: the splash STAYS): Beta's yellow -20 degree
pulsing splash at anchor (538,134), fitted to 176 px, whose every real glyph
quad clears the slab ink, the plate, the rows and the canvas edge. The
render2D case runs the real production screen_title_render2D against a
recording sink.

python -I tests/test_title_logo.py --asset-only never invokes a compiler.
The default CTest path compiles the real GX encoder and lifted production
functions against a recording sink, like test_pc_scissor_coordinates.py.
It does not need GL, Dolphin, or a new engine compile profile.
"""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
PALETTE = {
    (0, 0, 0, 0), (4, 3, 3, 255), (41, 40, 42, 255),
    (89, 85, 88, 255), (134, 126, 126, 255), (171, 161, 158, 255),
    (174, 164, 161, 255), (180, 169, 165, 255), (225, 220, 215, 255),
}
# SHA-256 of rows 0..93 (CAVEX slab + 2 px gap) of the 10-10 approved asset
# (sha256 62e29c60...): TITLE-Q must not change one pixel of the slab.
SLAB_ROWS_SHA256 = "7e5a693d65d66118e1eb42cedb2cf28b2ee9f54270050a84327543efa15f314c"
# Round 4 (maintainer pick r24d option 1, "smart 1.25x"): 185x37 at (68,94)
# of the art = (228,122) on screen; byte-equal to Fable's ready art
# tmp/jobs/ui-overhaul-1117/r24-title/out/r24d-1-plate-185-art.png.
PLATE_BOX = (68, 94, 253, 131)
PLATE_RGBA_SHA256 = "7e54091a5e694757ab908fb13afe199cefe25582a641af925b53ff0978883096"
FABLE_PLATE = ROOT / "tmp/jobs/ui-overhaul-1117/r24-title/out/r24d-1-plate-185-art.png"


SHIPPED_FONTS = ("assets/font/default.png", "packs/isabella-ii/font/default.png")


def font_widths(path):
    """gui_util's per-glyph width rule (gutil_reset_font, Beta
    FontRenderer.java:34-60): last column (scanning from the right) with a
    non-zero blue byte, + 1, in 8ths of the cell; space = 3 (advance 4)."""
    with Image.open(path) as im:
        im = im.convert("RGBA")
        cw, ch = im.width // 16, im.height // 16
        px = im.load()
        out = bytearray(256)
        for cell in range(256):
            last = -1
            for x in range(cw - 1, -1, -1):
                if any(px[cell % 16 * cw + x, cell // 16 * ch + y][2]
                       for y in range(ch)):
                    last = x
                    break
            out[cell] = (last + 1) * 8 // cw
        out[ord(" ")] = 3
        # Inked row span of each cell, in 16ths of the cell (top, bottom+1),
        # so the C side can cut each rotated quad to the glyph's real ink.
        rows = bytearray(512)
        for cell in range(256):
            inked = [y for y in range(ch) for x in range(cw)
                     if px[cell % 16 * cw + x, cell // 16 * ch + y][:3] != (0, 0, 0)]
            top, bottom = (min(inked), max(inked) + 1) if inked else (0, 0)
            rows[2 * cell] = top * 16 // ch
            rows[2 * cell + 1] = -(-bottom * 16 // ch)
        return bytes(out) + bytes(rows)


def opaque_mask(image):
    return bytes(255 if v else 0 for v in image.getchannel("A").tobytes())


def asset_checks(source):
    spec = importlib.util.spec_from_file_location(
        "make_title_logo", ROOT / "tools/make_title_logo.py")
    maker = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(maker)
    source = source or maker.SOURCE
    path = ROOT / "assets/gui/title-logo.png"
    with Image.open(path) as image:
        assert image.mode == "RGBA" and image.size == (320, 148)
        rgba = image.tobytes()
        assert image.getbbox() == (0, 0, 320, maker.PLATE_BOTTOM) == (0, 0, 320, 131)
        assert {colour for _, colour in image.getcolors()} == PALETTE
        assert image.crop((0, 131, 320, 148)).tobytes() == bytes(320 * 17 * 4)
        slab = image.crop((0, 0, 320, 94)).tobytes()
        assert hashlib.sha256(slab).hexdigest() == SLAB_ROWS_SHA256, "CAVEX slab changed"
        plate_rows = image.crop((0, 94, 320, 124))
        assert image.crop((0, 0, 320, 94)).getbbox()[3] <= 92, "rows 92-93 must stay empty"
        plate_rows = image.crop((0, 94, 320, 131))
        assert plate_rows.getbbox() == (68, 0, 253, 37), plate_rows.getbbox()
        plate = image.crop(PLATE_BOX)
        assert plate.size == (185, 37)
        assert hashlib.sha256(plate.tobytes()).hexdigest() == PLATE_RGBA_SHA256
        if FABLE_PLATE.exists():
            with Image.open(FABLE_PLATE) as fable:
                assert fable.convert("RGBA").tobytes() == plate.tobytes()
        # Undo the r24d growth (first copy of every source column / row):
        # what is left is the d2 RECRAFTED splice (same opaque mask as the
        # .wad's plate) in the original colours, and growing it again gives
        # the shipped plate back -- only original pixels were copied.
        xs = maker.grow_index(148, maker.GROW_COLS)
        ys = maker.grow_index(30, maker.GROW_ROWS)
        keep_x = [xs.index(i) for i in range(148)]
        keep_y = [ys.index(i) for i in range(30)]
        base = Image.new("RGBA", (148, 30))
        for j, y in enumerate(keep_y):
            for i, x in enumerate(keep_x):
                base.putpixel((i, j), plate.getpixel((x, y)))
        with Image.open(ROOT / "channel/banner/designs/d2/tex_banner_tablet.png") as d2:
            d2 = d2.convert("RGBA")
            d2 = d2.crop(d2.getbbox())
        assert d2.size == base.size == (148, 30)
        assert opaque_mask(base) == opaque_mask(d2), "plate is not the d2 RECRAFTED splice"
        assert maker.grow(base).tobytes() == plate.tobytes()
        assert {c for _, c in plate.getcolors()} <= PALETTE
    print("PASS plate: CAVEX rows byte-identical, r24d-1 RECRAFTED 185x37 at (68,94), Fable art, original palette")
    provenance = json.loads(path.with_suffix(".provenance.json").read_text())
    assert provenance["source_sha256"] == maker.SOURCE_SHA256
    assert provenance["sha256"] == hashlib.sha256(path.read_bytes()).hexdigest()
    assert provenance["crop"] == list(maker.CROP)
    assert provenance["face_centre_x"] == 160
    assert provenance["original_art"] and not provenance["mojang_logo_pixels"]
    assert provenance["creeper_face_choice"]["date"] == "2026-10-06"
    assert provenance["authors"] == ["Opus B2", "Sol M1", "Opus R2"]
    plate_rev = provenance["plate_revision"]
    assert plate_rev["text"] == "RECRAFTED" and plate_rev["plate_size"] == [185, 37]
    assert plate_rev["plate_origin"] == [68, 94]
    assert plate_rev["grow"]["repeat_columns"] == maker.GROW_COLS
    assert plate_rev["grow"]["repeat_rows"] == maker.GROW_ROWS
    assert plate_rev["column_parts"] == [list(p) for p in maker.PLATE_PARTS]
    print("PASS asset: 320x148 RGBA, exact 9-colour palette, alpha bbox/padding, provenance")
    # A checkout away from this machine can use the committed asset digest
    # without the non-redistributed reference. An explicit --source must exist.
    if source.exists():
        approved = maker.source_image(source)
        assert maker.recraft(maker.slim(approved).crop(maker.CROP))[0].tobytes() == rgba
        with tempfile.TemporaryDirectory() as td:
            rebuilt = Path(td) / "title-logo.png"
            subprocess.run([sys.executable, "-I", str(ROOT / "tools/make_title_logo.py"),
                            "--source", str(source), "--out", str(rebuilt)],
                           check=True, stdout=subprocess.DEVNULL)
            assert rebuilt.read_bytes() == path.read_bytes()
            assert json.loads(rebuilt.with_suffix(".provenance.json").read_text()) == provenance
            bad_source = Path(td) / "changed.png"
            bad_source.write_bytes(source.read_bytes() + b"changed")
            try:
                maker.source_image(bad_source)
            except ValueError:
                pass
            else:
                raise AssertionError("maker accepted a changed source digest")
        print("PASS source: byte-exact crop, reproducible rebuild, changed SHA256 rejected")
    else:
        print("SKIP source crop/rebuild: approved local M1 reference is unavailable")
    return rgba


def function(source, name):
    match = re.search(r"^[\w *]+\b" + re.escape(name) + r"\([^;]*?\)\s*\{", source, re.M)
    assert match, name
    start = source.index("{", match.start())
    depth, end = 1, start + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[match.start():end]


def production_harness():
    title = (ROOT / "source/game/gui/screen_title.c").read_text()
    texture = (ROOT / "source/platform/texture.c").read_text()
    cache = (ROOT / "source/platform/texture_cache.c").read_text()
    gui = (ROOT / "source/graphics/gui_util.c").read_text()
    frontend = (ROOT / "source/game/gui/frontend_presentation.h").read_text()
    util = (ROOT / "source/util.c").read_text()
    util_header = (ROOT / "source/util.h").read_text()
    # Guards for the real load, optional-asset clearing and selected storage root.
    assert re.search(r'tex_gfx_load_file\(&texture_title_logo,\s*"gui/title-logo.png",\s*'
                     r'TEX_FMT_RGBA32,\s*false\)', texture)
    assert "tex_cache_note_slot(&texture_title_logo);" in texture
    assert "tex_gfx_clear(tex);" in function(texture, "tex_gfx_load_file")
    # ci-1101/18: bundled-only files walk the bundled roots (Wii: <root>/assets,
    # then the app-folder assets/), never the pack.
    assert "count = tex_bundled_roots(candidates, 2);" in function(texture, "tex_read_impl")
    assert '{storage_file(STORAGE_ASSETS), TEX_DEFAULT_PACK}' in function(texture, "tex_bundled_roots_for")
    # Tie the enum index to util.c's actual SD/USB table, not an unrelated literal.
    storage_enum = re.search(r"enum storage_file \{(.*?)\};", util_header, re.S).group(1)
    assets_index = re.findall(r"\bSTORAGE_\w+", storage_enum).index("STORAGE_ASSETS")
    storage_table = re.search(r"s_storage_files\[\]\[2\] = \{(.*?)\n\};", util, re.S).group(1)
    storage_rows = re.findall(r'\{\s*"([^"]+)"\s*,\s*"([^"]+)"\s*\}', storage_table)
    assert storage_rows[assets_index] == tuple(root + "/apps/cavex-recrafted/assets" for root in ("sd:", "usb:"))
    assert "return s_storage_files[file][s_storage_device];" in function(util, "storage_file")
    assert "title_draw_wordmark(&c, width);" in title
    # The logo slot needed policy v2; later slots (DC-GRASS overlay) bump it further.
    policy = re.search(r"#define TEX_CACHE_POLICY_VERSION (\d+)u", (ROOT / "source/platform/texture_cache.h").read_text())
    assert policy and int(policy.group(1)) >= 2
    slots = re.search(r"static const struct tex_slot s_slots\[\] = \{.*?\n\};", cache, re.S).group()
    slot_type = re.search(r"struct tex_slot \{.*?\n\};", cache, re.S).group()
    bundled = re.search(r"static const char\* const tex_bundled_only_files\[\] = \{.*?\n\};",
                        texture, re.S).group()
    names = sorted(set(re.findall(r"\btexture_\w+", slots)))
    constants = "\n".join(re.findall(r"^#define TT_.*$", title, re.M))
    canvas = re.search(r"struct title_canvas \{.*?\n\};", title, re.S).group()
    buttons = re.search(r"^enum \{\n\tTB_PLAY = 0,.*?\n\};", title, re.S | re.M).group()
    labels = re.search(r"^static const char\* const title_labels\[TB_COUNT\] = \{.*?\n\};",
                       title, re.S | re.M).group()
    # TITLE-Q round 1 had no splash draw; lift it when present, so a title
    # without one compiles here and FAILS the "splash drawn" checks.
    splash = (function(title, "title_draw_splash") if "title_draw_splash(" in title
              else "static void title_draw_splash(const struct title_canvas* c) { (void)c; }")
    update_notice = (
        "#include \"game/update_check.h\"\n"
        + "bool update_notice_available(char* out, size_t cap) { (void)out; (void)cap; return false; }\n"
        + function(title, "title_draw_update_notice")
        if "title_draw_update_notice(" in title else ""
    )
    pointer_tex = "" if "texture_pointer" in names else "struct tex_gfx texture_pointer;"
    return PRELUDE + "\n" + "\n".join([
        "struct tex_gfx " + ", ".join(names) + ";",
        slot_type, "#define S(t, f, fmt) {&t, f, fmt, false, false}", slots,
        bundled, function(texture, "tex_bundled_only"), pointer_tex, constants, canvas,
        buttons, labels, RENDER_DOUBLES,
        function(title, "title_canvas_of"), function(title, "tt_d"), function(title, "tt_x"),
        function(title, "title_button_enabled"),
        function(title, "title_row_rect"), function(gui, "gutil_font_width"),
        function(frontend, "fep_text_fit"),
        function(gui, "gutil_text_rot_zoom").replace("void gutil_text_rot_zoom(",
                                                   "static void real_text_rot_zoom("),
        ROTATION_RECORDER,
        function(title, "title_draw_wordmark"),
        function(title, "title_splash_pulse") if "title_splash_pulse(" in title else "", splash,
        update_notice,
        function(title, "screen_title_render2D"),
    ]) + MAIN


PRELUDE = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "platform/texture.h"
#include "platform/tex_gx_conv.h"
#include "graphics/beta_text_color.h"
#include "game/seasonal_logo_anim.h"
#ifdef NDEBUG
#error "title logo assertions must be enabled"
#endif
#define glm_rad(a) ((a) * 0.017453292519943295F)
struct fep_rect { int x, y, w, h; };
static struct fep_rect fep_rect(int x, int y, int w, int h) {
    return (struct fep_rect){x, y, w, h};
}
static uint8_t font_char_width[256];
/* The title's splash_text is a static of the production TU, which is not
 * lifted; this one stands in for it (the lifted draw reads it). */
static char splash_text[128];
static float menu_motion_time;
/* SEASONAL-EASTER-LOGOS (INTEG-1122 b8): the lifted wordmark draw evaluates the
 * logo animation. Off (SEASONAL_DAY_NONE) and no resident frames: the parent's
 * single draw of texture_title_logo, which is what this test checks. The real
 * animated draw is test_title_logo_anim's. */
static uint32_t logo_anim_ms;
static bool splash_still;
enum seasonal_day_class seasonal_current_day_class(void) { return SEASONAL_DAY_NONE; }
unsigned tex_title_logo_frame_count(void) { return 0; }
const struct tex_gfx* tex_title_logo_frame(unsigned k) { (void)k; return NULL; }
static void gfx_alpha_test(bool on) { (void)on; assert(!"alpha test toggled on the Off title"); }
static struct tex_gfx* bound;
static float vertices[12], uvs[8];
static int quad_calls, text_calls, text_x[2], text_y[2];
static void gfx_bind_texture(struct tex_gfx* tex) { bound = tex; }
static void gutil_keepout(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; }
static void gfx_draw_quads_flt(size_t n, const float* v, const uint8_t* col,
                               const float* uv) {
    assert(n == 4);
    memcpy(vertices, v, sizeof(vertices)); memcpy(uvs, uv, sizeof(uvs));
    for(int k = 0; k < 16; k++) assert(col[k] == 255);
    quad_calls++;
}
/* Every straight text draw, in order: the wordmark fallback and the row
 * labels both come through here. */
struct text_rec { char s[32]; int x, y, font; bool shadow; uint8_t r, g, b; };
static struct text_rec texts[16];
static int text_count;
static void gutil_text_rgb(int x, int y, const char* s, int font, bool shadow,
                           uint8_t r, uint8_t g, uint8_t b) {
    assert(text_count < 16 && strlen(s) < 32);
    struct text_rec* t = &texts[text_count++];
    strcpy(t->s, s); t->x = x; t->y = y; t->font = font; t->shadow = shadow;
    t->r = r; t->g = g; t->b = b;
    if(!strcmp(s, "CavEX")) {
        assert(text_calls < 2 && font == 76 && !shadow);
        int ink = text_calls ? 255 : 63;
        assert(r == ink && g == ink && b == ink);
        text_x[text_calls] = x; text_y[text_calls++] = y;
    }
}
/* Every glyph quad the REAL rotated-text draw emits (shadow pass too) is
 * checked against the forbidden rects armed by the case and the canvas. */
struct box { int x, y, w, h; };
static struct box forbid[3];
static int forbid_count, canvas_x0, glyph_calls;
static int max_x1 = -1, min_plate_gap = 1 << 30;
static bool ink_limits;
static const uint8_t* ink_rows; /* [2*glyph] top, [2*glyph+1] bottom, 16ths */
static bool box_overlap(struct box a, struct box b) {
    return a.x < b.x+b.w && b.x < a.x+a.w && a.y < b.y+b.h && b.y < a.y+a.h;
}
static void gfx_draw_quads(size_t n, const int16_t* v, const uint8_t* col,
                           const uint16_t* uv) {
    assert(n == 4); (void)col;
    int x0 = v[0], x1 = v[0], y0 = v[1], y1 = v[1];
    for(int k = 1; k < 4; k++) {
        if(v[k*3] < x0) x0 = v[k*3];
        if(v[k*3] > x1) x1 = v[k*3];
        if(v[k*3+1] < y0) y0 = v[k*3+1];
        if(v[k*3+1] > y1) y1 = v[k*3+1];
    }
    struct box q = {x0, y0, x1-x0+1, y1-y0+1};
    for(int k = 0; k < forbid_count; k++)
        assert(!box_overlap(q, forbid[k]) && "splash glyph overlaps slab, plate or a row");
    assert(x0 >= canvas_x0 && x1 < canvas_x0+640 && y0 >= 0 && y1 < 480);
    if(ink_limits) {
        /* Round 4: the safe line and the air to the plate are INK limits
         * (Fable measured a raster): a glyph's ink is the left
         * font_char_width/8 of its cell (gui_util's width rule) between its
         * first and last inked row, so the rotated quad is cut to that
         * rectangle in its own frame -- the glyph's ink box, not the cell. */
        int glyph = uv[1] / 16 * 16 + uv[0] / 16;
        float f = (float)font_char_width[glyph] / 8.0F;
        float t = ink_rows[2*glyph] / 16.0F, bt = ink_rows[2*glyph+1] / 16.0F;
        /* cell corners: v0 top-left, v1 top-right, v2 bottom-right, v3 bottom-left */
        float ex = v[3]-v[0], ey = v[4]-v[1];     /* along the text */
        float dx = v[9]-v[0], dy = v[10]-v[1];    /* down the glyph */
        float ix[4] = {v[0] + dx*t, v[0] + ex*f + dx*t, v[0] + ex*f + dx*bt, v[0] + dx*bt};
        float iy[4] = {v[1] + dy*t, v[1] + ey*f + dy*t, v[1] + ey*f + dy*bt, v[1] + dy*bt};
        float fx0 = ix[0], fx1 = ix[0], fy0 = iy[0], fy1 = iy[0];
        for(int k = 1; k < 4; k++) {
            if(ix[k] < fx0) fx0 = ix[k];
            if(ix[k] > fx1) fx1 = ix[k];
            if(iy[k] < fy0) fy0 = iy[k];
            if(iy[k] > fy1) fy1 = iy[k];
        }
        x0 = (int)floorf(fx0); x1 = (int)ceilf(fx1) - 1;
        y0 = (int)floorf(fy0); y1 = (int)ceilf(fy1) - 1;
        if(x1 < x0) x1 = x0;
        if(y1 < y0) y1 = y0;
        if(x1 - canvas_x0 > max_x1) max_x1 = x1 - canvas_x0;
        struct box p = forbid[1];
        int gx = x0 > p.x+p.w-1 ? x0-(p.x+p.w-1) : p.x > x1 ? p.x-x1 : 0;
        int gy = y0 > p.y+p.h-1 ? y0-(p.y+p.h-1) : p.y > y1 ? p.y-y1 : 0;
        int gap = gx > gy ? gx : gy;
        if(gap < min_plate_gap) min_plate_gap = gap;
    }
    glyph_calls++;
}
'''

ROTATION_RECORDER = r'''
/* The ONE rotated-text call: the splash. Beta GuiMainMenu.drawScreen:114-119:
 * glRotatef(-20), colour 16776960 (yellow), drawCenteredString (shadow),
 * scale 1.8 - |sin(2 pi t)| * 0.1 -> relative pulse 1 - |sin(2 pi t)| / 18. */
static int rot_calls;
static void gutil_text_rot_zoom(int x, int y, const char* str, int font,
                                float angle, float zoom, bool shadow,
                                uint8_t r, uint8_t g, uint8_t b) {
    rot_calls++;
    assert(angle == -20.0F && font == 16 && shadow);
    assert(r == 0xFF && g == 0xFF && b == 0x00);
    assert(x == canvas_x0 + 524 && y == 134);
    int w = gutil_font_width(str, font);
    float fit = w > 176 ? 176.0F / (float)w : 1.0F;
    float pulse = 1.0F - fabsf(sinf(menu_motion_time * 2.0F * 3.141592654F)) / 18.0F;
    assert(fabsf(zoom - fit * pulse) < 1e-4F);
    assert(w * fit <= 176.0F + 1e-3F);
    real_text_rot_zoom(x, y, str, font, angle, zoom, shadow, r, g, b);
}
'''

RENDER_DOUBLES = r'''
/* screen_title_render2D's other callees: recorded or inert. */
struct screen { int unused; };
#ifndef GFX_GUI_SCALE
#define GFX_GUI_SCALE 2
#endif
#ifndef CW_BUILD_ID
#define CW_BUILD_ID "unstamped"
#endif
static struct { bool debug_overlay; } gstate;
static int selected;
static bool pointer_available;
static float pointer_x, pointer_y, pointer_angle;
static struct fep_rect widgets[8];
static bool widget_focus[8];
static int widget_count, bg_calls, footer_calls;
static bool fep_backdrop_at(int w, int h, int wash, float t, bool title) {
    (void)w; (void)h; (void)wash; (void)t; (void)title; return false;
}
static void gutil_bg(void) { bg_calls++; }
static void fep_widget(struct fep_rect r, bool focused) {
    assert(widget_count < 8);
    widget_focus[widget_count] = focused; widgets[widget_count++] = r;
}
static void fep_outline(struct fep_rect r, int t, uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    (void)r; (void)t; (void)a; (void)b; (void)c; (void)d;
}
static void fep_fill(struct fep_rect r, uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    (void)r; (void)a; (void)b; (void)c; (void)d;
}
static void title_draw_footer(const struct title_canvas* c) { (void)c; footer_calls++; }
static void gutil_texquad_rt_any(float x, float y, float a, int u, int v, int us, int vs,
                                 int w, int h) {
    (void)x; (void)y; (void)a; (void)u; (void)v; (void)us; (void)vs; (void)w; (void)h;
}
'''

MAIN = r'''
/* Round 4 (r24d): Fable's raster of ONE splash gave a box ending at x 607
 * with 27 px of air to the plate. Over EVERY string the shipped fonts can
 * make (each glyph x 1..127, the date greetings, all pulse phases, 640 and
 * 854 wide), the real rotated glyph ink at anchor 526 reached x 609; the
 * design intent is x <= 607 for every splash, so the anchor is 524
 * (coordinator 2026-11-21) and the measured worst case is x 607 with 23 px
 * of air to the plate. Full cells must still clear the forbidden rects. */
#define SAFE_RIGHT 607
#define PLATE_AIR 23
static bool overlap(int ax, int ay, int aw, int ah, int bx, int by, int bw, int bh) {
    return ax < bx+bw && bx < ax+aw && ay < by+bh && by < ay+ah;
}
static uint8_t shipped_widths[2][256 * 3];
int main(int argc, char** argv) {
    assert(argc == 3);
    {
        FILE* wf = fopen(argv[2], "rb"); assert(wf);
        /* per font: 256 widths, then 256 x (top, bottom) ink rows */
        assert(fread(shipped_widths, 1, sizeof(shipped_widths), wf) == sizeof(shipped_widths));
        fclose(wf);
    }
    enum { W = 320, H = 148, N = W*H*4 };
    uint8_t* rgba = malloc(N), *gx = malloc(N);
    assert(rgba && gx);
    FILE* f = fopen(argv[1], "rb"); assert(f);
    assert(fread(rgba, 1, N, f) == N); fclose(f);
    assert(tex_gx_bytes(TEX_FMT_RGBA32, W, H) == N);
    assert(tex_gx_encode(TEX_FMT_RGBA32, rgba, W, H, gx));
    for(int y = 0; y < H; y++) for(int x = 0; x < W; x++) {
        size_t tile = ((y/4)*(W/4) + x/4)*64;
        size_t p = ((y%4)*4 + x%4)*2, at = (y*W+x)*4;
        assert(gx[tile+p] == rgba[at+3] && gx[tile+p+1] == rgba[at]);
        assert(gx[tile+32+p] == rgba[at+1] && gx[tile+32+p+1] == rgba[at+2]);
    }
    puts("PASS real tex_gx_encode: every asset RGBA byte survives GX RGBA8");
    assert(tex_bundled_only("gui/title-logo.png"));
    assert(!tex_bundled_only("gui/menu-background.png"));
    assert(!tex_bundled_only(NULL));
    size_t slot = 0, count = sizeof(s_slots)/sizeof(s_slots[0]);
    while(slot < count && s_slots[slot].tex != &texture_title_logo) slot++;
    assert(slot > 0 && slot+1 < count);
    assert(!strcmp(s_slots[slot].file, "gui/title-logo.png"));
    assert(s_slots[slot].fmt == TEX_FMT_RGBA32 && !s_slots[slot].linear && !s_slots[slot].atlas);
    assert(s_slots[slot-1].tex == &texture_menu_background);
    assert(s_slots[slot+1].tex == &texture_menu_reception);
    puts("PASS bundled-only brand and actual ordered cache slot: RGBA32, nearest");
    texture_title_logo = (struct tex_gfx){.data=rgba, .width=W, .height=H};
    for(int screen = 640; screen <= 854; screen += 214) {
        struct title_canvas c = title_canvas_of(screen, 480);
        quad_calls = text_calls = 0;
        title_draw_wordmark(&c, screen);
        assert(quad_calls == 1 && text_calls == 0 && bound == &texture_title_logo);
        assert(vertices[0]+160 == screen/2 && vertices[1] == 28);
        assert(vertices[3]-vertices[0] == 320 && vertices[7]-vertices[1] == 148);
        const float want_uv[8] = {0,0,1,0,1,1,0,1};
        assert(!memcmp(uvs, want_uv, sizeof(uvs)));
        /* TITLE-Q: five rows (176 + 48*i, 320x40: Beta's button and gap).
         * The art (28..176, ink 28..152) never reaches row 0. */
        for(int k = 0; k < TB_COUNT; k++) {
            struct fep_rect row = title_row_rect(screen, 480, k);
            assert(row.x == (screen-640)/2+160 && row.y == 176 + 48*k);
            assert(row.w == 320 && row.h == 40);
            assert(!overlap((int)vertices[0],28,320,148,row.x,row.y,row.w,row.h));
        }
        assert(title_row_rect(screen, 480, TB_COUNT-1).y + 40 == 408);
        /* Round 2: the splash is drawn (one rotated call) and every glyph
         * quad, shadow included, clears the slab ink, the RECRAFTED plate,
         * the first row and the canvas: all font advances, string lengths
         * up to the 127-char buffer, and pulse phases incl. the extremes. */
        canvas_x0 = (screen-640)/2;
        forbid[0] = (struct box){canvas_x0+160, 28, 320, 92};   /* slab ink */
        forbid[1] = (struct box){canvas_x0+228, 122, 185, 37};  /* plate (r24d-1) */
        forbid[2] = (struct box){canvas_x0+160, 176, 320, 40};  /* row 0 */
        forbid_count = 3;
        for(int advance = 0; advance <= 8; advance++) {
            memset(font_char_width, advance, sizeof(font_char_width));
            for(int len = 1; len < 128; len++) {
                memset(splash_text, 'W', len); splash_text[len] = 0;
                for(int phase = 0; phase <= 4; phase++) {
                    menu_motion_time = phase * 0.125F;
                    rot_calls = glyph_calls = 0;
                    title_draw_splash(&c);
                    assert(rot_calls == 1 && glyph_calls == 2*len);
                }
            }
        }
        /* Round 3 (Astra r2 blocker): colour codes. Beta FontRenderer
         * renderString:147-161 consumes 0xA7 + selector as a colour change
         * and draws nothing; getStringWidth:183-202 gives them zero width.
         * A 127-byte (0xA7,'a') x 63 + 'W' splash must draw ONE glyph
         * (plus its shadow) inside the canvas, clear of slab/plate/row 0;
         * also a code-heavy mix and a lone trailing 0xA7. */
        {
            static char coded[3][128];
            for(int k = 0; k < 63; k++) { coded[0][2*k] = (char)0xA7; coded[0][2*k+1] = 'a'; }
            coded[0][126] = 'W'; coded[0][127] = 0;
            int n = 0;
            for(int k = 0; n < 124; k++) {
                if(k % 3 == 0) { coded[1][n++] = (char)0xA7; coded[1][n++] = "0e6fz"[k % 5]; }
                else coded[1][n++] = 'W';
            }
            coded[1][n] = 0;
            memset(coded[2], 'W', 40); coded[2][40] = (char)0xA7; coded[2][41] = 0;
            const int drawn[3] = {1, -1, 40};
            for(int advance = 0; advance <= 8; advance++) {
                memset(font_char_width, advance, sizeof(font_char_width));
                for(int t = 0; t < 3; t++) {
                    int glyphs = 0;
                    for(int i = 0; coded[t][i]; i++) {
                        if(coded[t][i] == (char)0xA7) { if(coded[t][i+1]) i++; }
                        else glyphs++;
                    }
                    assert(drawn[t] < 0 || glyphs == drawn[t]);
                    strcpy(splash_text, coded[t]);
                    for(int phase = 0; phase <= 4; phase++) {
                        menu_motion_time = phase * 0.125F;
                        rot_calls = glyph_calls = 0;
                        title_draw_splash(&c);
                        assert(rot_calls == 1 && glyph_calls == 2*glyphs
                               && "a colour code was drawn as a glyph");
                    }
                }
            }
        }
        /* Round 4 limits, with the SHIPPED fonts' real widths (CavEX
         * default and Isabella II, gui_util's width rule): every printable
         * glyph repeated 1..127 times, the four date greetings, all pulse
         * phases. The synthetic 0..8 widths above only have to stay on the
         * canvas and off the rects: an all-full-width font reaches x 609. */
        {
            static const char* const greetings[4] = {"Happy birthday, ez!",
                "Happy birthday, Notch!", "Merry X-mas!", "Happy new year!"};
            max_x1 = -1; min_plate_gap = 1 << 30; ink_limits = true;
            for(int fnt = 0; fnt < 2; fnt++) {
                memcpy(font_char_width, shipped_widths[fnt], 256);
                ink_rows = shipped_widths[fnt] + 256;
                for(int g = 33; g < 127 + 4; g++) {
                    for(int len = 1; len < 128; len++) {
                        if(g < 127) {
                            memset(splash_text, g, len); splash_text[len] = 0;
                        } else {
                            if(len > 1) break;
                            strcpy(splash_text, greetings[g - 127]);
                        }
                        for(int phase = 0; phase <= 4; phase++) {
                            menu_motion_time = phase * 0.125F;
                            title_draw_splash(&c);
                        }
                    }
                }
            }
            ink_limits = false;
            printf("splash ink (shipped fonts): right edge max x %d, min air to plate %d px\n",
                   max_x1, min_plate_gap);
            fflush(stdout);
            assert(max_x1 <= SAFE_RIGHT && "splash crosses the safe line");
            assert(min_plate_gap >= PLATE_AIR && "splash too close to the plate");
        }
        splash_text[0] = 0; rot_calls = 0;
        title_draw_splash(&c);
        assert(rot_calls == 0 && "an empty splash draws nothing");
        menu_motion_time = 0;
        /* The REAL render2D: the five labels and exactly one splash. */
        for(int advance = 4; advance <= 6; advance++) {
            memset(font_char_width, advance, sizeof(font_char_width));
            strcpy(splash_text, "Splash!");
            for(int sel = 0; sel < TB_COUNT; sel++) {
                selected = sel;
                widget_count = text_count = text_calls = quad_calls = rot_calls = 0;
                screen_title_render2D(NULL, screen, 480);
                assert(rot_calls == 1 && "the title draws the splash");
                assert(quad_calls == 1 && footer_calls > 0);
                assert(widget_count == TB_COUNT && text_count == TB_COUNT);
                for(int k = 0; k < TB_COUNT; k++) {
                    struct fep_rect row = title_row_rect(screen, 480, k);
                    assert(!memcmp(&widgets[k], &row, sizeof(row)));
                    assert(widget_focus[k] == (k == sel));
                    assert(!strcmp(texts[k].s, title_labels[k]));
                    assert(texts[k].font == 16 && texts[k].shadow);
                    int tw = gutil_font_width(texts[k].s, 16);
                    assert(texts[k].x == row.x + (row.w - tw)/2);
                    assert(texts[k].y == row.y + (row.h - 16)/2 && texts[k].y == 188 + 48*k);
                }
            }
        }
        texture_title_logo.data = NULL;
        quad_calls = text_calls = 0;
        title_draw_wordmark(&c, screen);
        assert(quad_calls == 0 && text_calls == 2);
        int x = (screen-640)/2 + (640-gutil_font_width("CavEX",76))/2;
        assert(text_x[0] == x+3 && text_y[0] == 41);
        assert(text_x[1] == x && text_y[1] == 37);
        texture_title_logo.data = rgba;
    }
    {   /* A 960-line PC window: the logo scales with the canvas (2x). */
        struct title_canvas c = title_canvas_of(1280, 960);
        quad_calls = 0;
        title_draw_wordmark(&c, 1280);
        assert(quad_calls == 1);
        assert(vertices[0]+320 == 640 && vertices[1] == 56);
        assert(vertices[3]-vertices[0] == 640 && vertices[7]-vertices[1] == 296);
    }
    puts("PASS real title helpers: logo (160,28) at 640/854, 1:1 normalized UVs, original text fallback");
    puts("PASS real splash: Beta -20 deg / yellow / pulse at (524,134), fitted to 176 px, every glyph quad clears slab, plate, row 0, canvas; colour codes draw nothing");
    puts("PASS real render2D: five rows 320x40 at 176+48*i, 16 px centred labels, focus ring row, one splash");
    free(rgba); free(gx);
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--asset-only", action="store_true")
    parser.add_argument("--source", type=Path)
    args = parser.parse_args()
    if args.source is not None and not args.source.exists():
        parser.error("--source does not exist")
    rgba = asset_checks(args.source)
    code = production_harness()
    print("PASS source wiring guards: optional RGBA32/nearest load, selected SD/USB assets root, cache policy bump, draw calls")
    if args.asset_only:
        print("NOT RUN: C draw/cache-policy/GX runtime checks (--asset-only; no compilation)")
        return
    gcc = Path("C:/msys64/ucrt64/bin/gcc.exe")
    compiler = str(gcc) if gcc.exists() else shutil.which("gcc") or shutil.which("cc")
    assert compiler, "no C compiler found"
    with tempfile.TemporaryDirectory() as td:
        temp = Path(td)
        c, exe, raw = temp / "title.c", temp / "title.exe", temp / "title.rgba"
        c.write_text(code)
        raw.write_bytes(rgba)
        widths = temp / "widths.bin"
        widths.write_bytes(b"".join(font_widths(ROOT / f) for f in SHIPPED_FONTS))
        subprocess.run([compiler, "-std=c99", "-UNDEBUG", "-Wall", "-Wextra",
                        "-I" + str(ROOT / "source"), "-I" + str(ROOT / "third_party"),
                        str(c), str(ROOT / "source/platform/tex_gx_conv.c"),
                        str(ROOT / "source/platform/texture_mip.c"),
                        str(ROOT / "source/game/seasonal_logo_anim.c"), "-lm", "-o", str(exe)],
                       check=True)
        subprocess.run([str(exe), str(raw), str(widths)], check=True)


if __name__ == "__main__":
    main()
