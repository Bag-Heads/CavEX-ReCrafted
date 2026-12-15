# d3 - FOUR STOPS (the shipped channel banner)

**Idea:** the banner shows four still scenes (valley, lava cavern, portal, Nether) that cross-fade, with clouds, embers and a portal swirl. The icon tile scrolls the same trip under the CAVEX logo. Art is the maintainer's 2026-11-09 pick ("icon r6, banner STOPS").

- Opened banner: 2,160 frames = 36 s at 60 fps. Icon tile: 3,840 frames.
- `spec.json` is the archived `design-a/spec-linear.json` with only the `sound` key changed.

## Sound: "Four Stops"

- `four-stops.wav`: mono, 16 kHz, 191,996 samples = 11.99975 s, loops from sample 0. Three passes take 35.999 s against the 36 s banner.
- Original synth made for this project on 2026-12-14 with `sound_score.py` (numpy/scipy, seeded). No samples from any game or library. It replaces the 6 s "Another August" cut used by the November test channels.
- `sound_score.py` is kept as the recipe. It was written to run from a work folder and has local paths at the top; it is a record, not a build step. The build reads `four-stops.wav`.

## Build and proof

- `python channel/banner/mkbanner.py --spec channel/banner/designs/d3/spec.json -o opening.bnr` gives 401,152 bytes, sha256 `f005fa5cc07a389caf69af474076a02951876aad855d4a283f28f78ec955aeb4`.
- Dolphin Wii Menu 4.3U, HLE and LLE audio, 2026-12-14: 4 full passes 11.9998 s apart, clean joins.
- Real Wii, 2026-12-14 (maintainer hands-on, capture measured): tune repeats every 11.998 s with no silent gap; Start loads the game; Quit returns to the Wii Menu.
