# d1: The logo in a living world

**Idea:** the CAVEX stone logo sits still on a flat night sky while blocky pixel clouds drift slowly left behind it. That cloud drift is the only motion.

## Contrast (WCAG luminance, measured on the RGB5A3-quantized colours)
The letter face is `#ADA59C` (the source `#aba19e` after 5-bit quantization). It is the darkest of the three face colours.

| Pair | Ratio |
|---|---|
| face vs sky `#000821` (tone 1) | **8.18:1** |
| face vs cloud `#08104A` (tone 2) | **7.30:1** (worst case anywhere in the loop) |
| face vs the logo's own outline `#000000` | 8.64:1 |
| icon main face `#ADA59C` vs sky / cloud | 8.18:1 / 7.30:1 |
| sky vs cloud | 1.12:1 |

- The other face colours score higher. `#ADA5A5` scores 8.24 and 7.35, `#B5A5A5` scores 8.41 and 7.51, and the glint scores 14.7 and 13.1.
- The icon's anti-aliased edge pixels, inherited from `icon.png` (for example `#8C8C84`), score 5.87 and 5.24. They are edge blends, not face.
- Both background tones sit at or above 7:1 against the face, so a cloud passing behind the logo can never drop the contrast below 7.30.
- The low sky-vs-cloud ratio is on purpose. The clouds differ mostly in blue (33 vs 74). Any brighter cloud would break the 7:1 rule.

## Textures (RGB5A3, 2 bytes per texel, sides are powers of two, all at most 256)

| Layout | Texture | Size | Bytes |
|---|---|---|---|
| banner | `tex_banner_sky.png` | 128x128 | 32,768 |
| banner | `tex_banner_logo_l.png` | 256x128 | 65,536 |
| banner | `tex_banner_logo_r.png` | 64x128 | 16,384 |
| icon | `tex_icon_sky.png` | 64x64 | 8,192 |
| icon | `tex_icon_logo.png` | 128x64 | 16,384 |

- **Banner:** 3 panes, 3 textures, 114,688 B (112 KiB, limit 160 KiB).
- **Icon:** 2 panes, 2 textures, 24,576 B (24 KiB, limit 40 KiB).
- **Why the banner logo is split:** the logo is 320 px wide and a texture can be at most 256. So the logo is cut at x=256 into two panes, and the seam is pixel-exact.
- **Banner sky:** shown at 4x. `uv_tx` goes from 0 to 1.0 over 480 frames with the S axis set to REPEAT wrap. That moves 512 px per 8 s loop, about 1.07 px per frame. Frame 480 is identical to frame 0; `preview.py` checks this.
- **Icon sky:** shown at 2x. It moves 128 px per 8 s loop, about 0.27 px per frame, which keeps it subtle in the grid.
- **Filtering:** NEAREST. On the logo panes, wrap is CLAMP.
- **Placement (banner):** the logo is at 1x, with content at x 144..463 and y 166..289. That leaves at least a 144 px side margin and sits inside the centre 456x456 safe area. The logo is not scaled: 2x would be 640 px, wider than the layout.
- **Placement (icon):** `icon.png` is at 1x and centred, with content at x 2..125 and y 30..65.
- **Animation:** the only animated property is `uv_tx` on the sky pane, which is a texture SRT translate. There is no rotation, no colour animation and no alpha animation.

## Files used (read-only, from the c13clone)
- **`assets/gui/title-logo.png`:** project original. Per `title-logo.provenance.json` it has `original_art: true` and `mojang_logo_pixels: false`, and the Creeper-in-A was the maintainer's choice on 2026-10-06. Its licence is the repo's GPL-3.0-or-later; no CC0 dedication is stated (`ASSET_ATTRIBUTION.md:37`).
  - Used unchanged, including its "RE-CRAFTED EDITION" tablet.
  - The only change is quantization to RGB5A3 5-bit levels: `#040303` becomes `#000000`, `#595558` becomes `#5A525A`, and so on. It now has 8 opaque colours plus transparent.
  - Not redrawn and not resampled.
- **`icon.png`:** project-own CAVEX logo, GPL-3.0-or-later (`ASSET_ATTRIBUTION.md:16,60`).
  - Used at 1x, quantized to RGB5A3. Partially transparent pixels use 4-bit colour and 3-bit alpha.
  - Its soft edges come from the source file. No scaling was done here.
- **Sky and clouds:** my own art, drawn by `build_textures.py` (ASCII cloud shapes, two flat tones). No Earth & Ash or Beta texture is used. There is no Mojang, Minecraft, Nintendo or platform art, and no text other than the logo's own.

## Scripts and previews
- **Rebuild:** `python build_textures.py` writes the `tex_*.png` files and `spec.json`.
- **Render:** `python preview.py` writes the GIFs and PNGs. It uses Pillow only, with nearest-neighbour sampling. It checks that frame N equals frame 0, and that the fast sampler matches a brute-force per-pixel sampler at 4 frames.
- **GIF timing:** GIFs run at 40 ms per frame, with 200 frames per 8 s loop. Each GIF frame is 2.4 game frames, so the GIF is coarser than the 60 fps original.
- **Generator notes for the banner builder:**
  - The sky material needs wrap_s REPEAT and a texture SRT. Its texcoords are (0..1.1875, 0..0.890625) for the banner and (0..1, 0..0.75) for the icon.
  - For linear BRLAN keys, set both slopes to (v1-v0)/(f1-f0).
