# d2 - THE LOGO BUILDS ITSELF

**Idea:** the stone "RECRAFTED" tablet pops up into place, then the CAVEX block wordmark drops from the top and lands on it with a 4 px thud. Then it holds still. One flat night-stone background. Nothing else moves.

## Loop (360 frames = 6.0 s at 60 fps, seamless: frame 360 == frame 0, checked by preview.py)
- f0-299: rest, fully readable.
- f300-311: both panes fade out.
- f318-325: tablet fades in while rising from 18 px below, overshoots 4 px, settles.
- f326-337: wordmark falls in from off-screen top (gravity ease-in, 11 frames).
- f337-343: impact: wordmark and tablet both dip 4 px together, rebound 1 px, rest.
- The layout is at rest and identical to frame 0 for **320/360 frames (88.9%)**, which is more than the 75% minimum.
- Icon: same loop length. One subtle 3 px hop with a 1 px landing at f330-337. It is identical to frame 0 for 354/360 frames (98.3%).
- Only `ty` and `alpha` are animated. Motion tracks are `step`, with one key per moving frame, so every frame sits on a whole pixel (crisp). Alpha tracks are `linear`. There is no scale, rotation or UV animation.

## Contrast (WCAG relative luminance, colours after the RGB5A3 snap)
- Background: (16,16,24), the exact 5-bit levels (2,2,3). One tone only.
- Wordmark face (173,165,156) vs background: **7.79:1**. Face variant (173,165,165): 7.84:1. Highlight (222,222,214): 14.0:1.
- Tablet letter face (181,173,165) vs background: 8.55:1. Against its own black glyph outline (0,0,0): **9.5:1**.
- Icon face (173,165,156) vs icon background (16,16,24): **7.79:1**.
- Honest note: the logo's dark underside (41,41,41) is 1.30:1 against the background, so the 3D slab bottom reads softly. The face, which is the focal point, passes.

## Textures (RGB5A3, nearest filtering, clamp; power-of-two sizes; all colours verified RGB5A3-exact)
| file | size | RGB5A3 bytes | content |
|---|---|---|---|
| tex_banner_word.png | 256x64 | 32,768 | 160x46 wordmark (native 1x), shown at **3x** (480x138) |
| tex_banner_tablet.png | 256x32 | 16,384 | 148x30 "RECRAFTED" tablet, shown at **2x** (296x60) |
| tex_banner_bg.png | 8x8 | 128 | solid (16,16,24) |
| tex_icon_word.png | 128x64 | 16,384 | icon.png 128x48, shown at 1x |
| tex_icon_bg.png | 8x8 | 128 | solid (16,16,24) |

- Banner: 3 panes, 3 textures, **49,280 B (48.1 KiB)**, under the 160 KiB limit.
- Icon: 2 panes, 2 textures, **16,512 B (16.1 KiB)**, under the 40 KiB limit.
- Banner content sits at x 64-544, y 126-330, inside the 60 px safe area (60-548 x 60-396). The fall starts off-screen by design.

## Sources (project-own art only; no Mojang, Nintendo or platform art; no Earth & Ash used)
- `c13clone/assets/gui/title-logo.png`: approved CAVEX logo, `original_art: true`, `mojang_logo_pixels: false`, Creeper-in-A chosen by the maintainer (2026-10-06). Treated as GPL-3.0-or-later per ASSET_ATTRIBUTION.md.
  - The wordmark is rows 0-91, de-doubled to native 1x. I checked that all 2x2 blocks are uniform, so the result is lossless. **Nothing was redrawn.**
  - The tablet is a column splice of the approved "RE-CRAFTED EDITION" tablet: the hyphen and " EDITION" are cut out, and the caps and glyphs are reused unchanged, so it reads "RECRAFTED" (the display name). **Flag for the maintainer: this is a re-cut of approved art.**
- `c13clone/icon.png`: approved app icon (CAVEX wordmark), project original, GPL-3.0-or-later. Used as is, with its soft shadow snapped to 3-bit alpha.
- `docs/site/assets/logo.png` and `icon.png` are byte-identical to the two files above.

## Layout notes
- The wordmark is at 3x and the tablet at 2x. That is a 3:2 ratio, while the approved title logo uses 2:1. I made the subtitle bigger so it reads on a TV, and both are still integer scales.

## Files
- `spec.json` (made by make_spec.py)
- `build_textures.py`
- `preview.py`: renders all previews from spec.json and checks loop seamlessness.
- Previews: `preview_banner.gif`, `preview_banner_2x.gif`, `preview_icon.gif`, `preview_icon_4x.gif`, `frame0_banner(.png|_2x.png)`, `frame0_icon(.png|_4x.png)`, `preview_phone.png`, `keyframes_strip.png`.
- The GIFs are sampled at 50 fps (20 ms delays) because GIF cannot store 60 fps; the total is exactly 6.0 s.
- The phone mock shows the banner at 1/2 size, nearest-neighbour; the real banner is 608x456.
