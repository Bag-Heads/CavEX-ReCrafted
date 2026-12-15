# CavEX: ReCrafted Wii Menu channel (forwarder WAD) - EXPERIMENTAL

> **Status 2026-12-14.** The channel with banner design `d3` ("Four Stops") was installed on a real
> Wii by the maintainer with YAWM ModMii Edition: the banner shows and its tune loops, Start loads
> the 0.1.3 game from SD, and Quit returns to the Wii Menu. The same banner passed the Dolphin Wii
> Menu check (HLE and LLE audio). Not yet tested on hardware: loading from a USB drive, the message
> screens, and other consoles or regions. It is optional and stays marked experimental. Player
> guide: `docs/wii-menu-channel.md`.
> The console test used the test title CVXT. The release title CVXR is the same three contents with
> a different title ID; it passes `validate_wad.py` V1-V7 but has not itself been installed.

## What it is

A small channel on the Wii Menu that starts CavEX: ReCrafted from the SD card or a USB
drive. It does not contain the game. It searches for a header-valid DOL in strict
two-pass order (primaries first, recovery backups second, so a stale SD `.bak` never
outranks a valid USB `boot.dol`):

1. `sd:/apps/cavex-recrafted/boot.dol` (fast path — USB is not mounted when valid)
2. `usb:/apps/cavex-recrafted/boot.dol`
3. `sd:/apps/cavex-recrafted/boot.dol.bak` (automatic recovery if no device has a valid primary `boot.dol`)
4. `usb:/apps/cavex-recrafted/boot.dol.bak`

In both normal and `.bak` recovery boots, the forwarder starts the game with `argv[0]`
set to the canonical `sd:/apps/cavex-recrafted/boot.dol` or
`usb:/apps/cavex-recrafted/boot.dol` so the game always resolves its app folder cleanly.
Note: on SD-only setups whose primary `boot.dol` is missing or corrupt, Pass 1 waits up
to 15 s (`FWD_USB_WAIT_MS`) checking for a USB primary before Pass 2 recovers
`sd:/apps/cavex-recrafted/boot.dol.bak`. Host C99 unit tests for this order live in
`channel/tests/test_forwarder_paths.c` (also registered as CTest `test_forwarder_paths`).

| Content | Index / CID | What |
|---|---|---|
| `opening.bnr` | 0 | IMET banner: icon, banner, sound: 1 s of silence, or the spec's WAV (`banner/mkbanner.py`) |
| `nandloader.dol` | 1 (boot) | OpenShopChannel nandloader, packed with wiipax (`nandloader/`) |
| `forwarder.dol` | 2 | our forwarder (`forwarder/`) |

Title ID `00010001-43565852` ("CVXR"), IOS58, AHB access on, region 3 (free), fakesigned,
title key = first 16 bytes of SHA-1("CVXR-titlekey-v1") so builds are reproducible.

## Player warning (copy into the release notes)

- **Wii only. vWii (Wii U) is untested and has no brick protection: do not install there.**
- Install only if you have **Priiloader** installed and a **BootMii/NAND backup** you have
  tested. Priiloader lets you start the Homebrew Channel even if the Wii Menu crashes.
- Install with **YAWM ModMii Edition (YAWMME)**. No other WAD manager is supported.
- The channel needs the game at `apps/cavex-recrafted/` on SD or USB. Without it, the
  channel shows a message and returns to the Wii Menu.
- **Uninstall:** Wii Options > Data Management > Channels > Wii > select
  "CavEX: ReCrafted" > Erase. Or in YAWMME: select the same `.wad` and choose Uninstall
  (title `00010001-CVXR`). If the Wii Menu crashes after install, hold RESET at power-on to
  open Priiloader, start the Homebrew Channel, and uninstall with YAWMME.

## Build

All tools run from `channel/`. Python 3.10+.

```sh
# once: tools venv (git-ignored; libWiiPy is never copied into channel/)
python -m venv .venv
.venv/Scripts/python -m pip install "$LIBWIIPY_SRC"   # POSIX: .venv/bin/python
#   LIBWIIPY_SRC = a local checkout of https://github.com/NinjaCheetah/libWiiPy at 71ad5b90c
#   JOB_DIR      = the folder holding build logs/diffs for this release (scanned by V7)
#   pulls libWiiPy's own requirements from PyPI: pycryptodome, requests, types-requests
#   (and their deps certifi, charset-normalizer, idna, urllib3); setuptools for the build.

# 1. banner (deterministic). Static: repo icon.png. Animated: the maintainer's chosen design
#    (spec.json + tex_*.png next to it; candidates in banner/designs/d1 and banner/designs/d2).
.venv/Scripts/python banner/mkbanner.py --icon ../icon.png -o build/opening.bnr
.venv/Scripts/python banner/mkbanner.py --spec <design>/spec.json -o build/opening.bnr

# 2. forwarder + nandloader DOLs: built by channel/Makefile into build/forwarder.dol and
#    build/nandloader.dol (see that Makefile).

# 3. pack. The first run fetches Nintendo's public cert chain from NUS into .certcache/
#    (git-ignored, checked against SHA-1 ace0f15d2a851c383fe4657afc3840d6ffe30ad0).
#    Runs validator checks V1-V6; on failure writes *-REFUSED.wad and exits 9.
.venv/Scripts/python tools/pack_wad.py --banner build/opening.bnr \
    --nandloader build/nandloader.dol --forwarder build/forwarder.dol \
    -o build/CavEX-ReCrafted-channel.wad      # add --spec <design>/spec.json when animated

# 4. full validation (V1-V7). Needs the linked forwarder .elf for the sd0 DMA gate.
.venv/Scripts/python tools/validate_wad.py build/CavEX-ReCrafted-channel.wad \
    --scan . --scan "$JOB_DIR" --scan <release folder> \
    --exclude "$LIBWIIPY_SRC" \
    --forwarder-elf build/forwarder.elf      # add --spec <design>/spec.json when animated

# tests (dummy DOLs; light, no heavy.lock)
.venv/Scripts/python -m unittest discover -s tests -v
```

The validator parses everything itself with bounds checks; libWiiPy is used only to
decrypt and, for V7, to get the common keys to search for at run time. The keys are never
printed, logged or written: a V7 hit names only the file and the encoding
(raw, hex, base64, base64url at each byte alignment). The installed libWiiPy package is
the only place the key lives and is excluded automatically; the libWiiPy source checkout
must be passed with `--exclude`.

## Banner format choices

- Content 0 = 0x40 zero bytes (build-tag slot), then the 0x600-byte hashed block
  (0x40 zero + IMET header), then the U8 at 0x640. `IMET` is at 0x80, its MD5 at 0x630
  covers [0x40, 0x640) with the MD5 field zeroed. Sources: WiiBrew Opening.bnr ("IMET at
  0x80 for NAND titles, 0x40 for disc") and libWiiPy 71ad5b90c (`IMETHeader.dump` hashes
  that block; `U8Archive.load` expects U8 at 0x640 when IMET is at 0x80). The design
  table's "IMET at 0x40, MD5 at 0x5F0, U8 at 0x640" cannot all be true (a 0x5C0-byte
  header at 0x40 ends at 0x600), so this follows the two sources that agree.
- `meta/icon.bin`, `meta/banner.bin`: IMD5 + uncompressed U8 with `arc/anim/<n>.brlan`,
  `arc/blyt/<n>.brlyt`, `arc/timg/<n>.tpl`; all names lower case.
- BRLYT v8: `lyt1` (centred; 128x96 icon, 608x456 banner) `txl1` `mat1` `pan1 RootPane`
  `pas1` `pic1`... `pae1` `grp1 RootGroup`. One material per picture pane: 1 texture map
  (wrap per texture), 1 texture SRT, 1 coord gen (MTX2x4, TEX0, TEXMTX0), no TEV stages
  (nw4r default TEV). Picture panes are children of RootPane in draw order.
- Static mode: one picture pane per layout; BRLAN 60 frames, loop, `RootPane` RLPA
  translate-X with two constant keys (nothing moves). Byte-identical to the first build.
- Animated mode (`--spec`): up to 12 picture panes and 10 textures per layout (our own
  conservative caps; see [UNVERIFIED] 13); one looping
  `pai1` with one content per animated pane (RLPA: tx 0, ty 1, sx 6, sy 7; RLVC: target
  0x10 = pane alpha, 0-255) and one per animated material (RLTS: translate S 0 / T 1 of
  texture SRT 0). Spec tracks (step or linear) become Hermite keys (frame, value, slope)
  placed at slope changes and next to them, so the curve equals the spec value at every
  integer frame and is a straight line on linear runs; corner slopes are monotone (no
  overshoot between frames). Loop length N is 1..3840 frames (the 360-degree panorama turns
  once per 64 s at 60 fps). Keys span exactly frame 0..N; frame N equals frame 0, except
  a uv scroll may move a whole number of texture widths on a REPEAT axis.
- TPL: one RGB5A3 image per texture (sides multiple of 4; width at most 512, and a width
  over 256 must be a power of two; height at most 256; power of two on a REPEAT/MIRROR
  axis), wrap from the spec, data at 0x40. Header min/mag filter: 1/1 (linear, default) or
  0/0 with the per-layout spec option `"filter": "nearest"` (see [UNVERIFIED] 7).
- Size caps (validator V4/V5, generator too). These are our own conservative limits:
  icon.bin < 64 KiB, banner.bin < 256 KiB, sound.bin < 160,000 bytes, whole content 0
  (opening.bnr) <= 450,000 bytes, animation loop at most 3840 frames.
  Static art: repo `icon.png` composited on dark slate, integer nearest-neighbour scale.
  PNG decoding is our own stdlib code (no Pillow), so output bytes are stable.
- `meta/sound.bin`: IMD5 + BNS (DSP-ADPCM, no loop unless the spec asks for one), in one of two modes:
  - **silence** (default, no `"sound"` key in the spec, and the static mode): 1 s of
    DSP-ADPCM silence, 32000 Hz, **stereo**, zero coefficients. Byte for byte what every
    earlier build wrote (stereo is the layout known BNS writers emit, see below).
  - **sound** (spec option, top level): `"sound": {"wav": "<path>"}`, the path relative to
    the spec file (it must stay inside the spec's folder tree) or absolute. The WAV must be
    16-bit PCM, mono, 16000/32000/44100 Hz, at most 20 s; anything else is refused. The
    sound.bin < 160,000 B cap ends a 16 kHz sound at about 17.5 s (the generator refuses a
    larger one), and the whole opening.bnr cap (450,000 B) still applies. It is
    encoded as **mono** DSP-ADPCM (1 channel, the generator's 1-channel code path): 8
    coefficient pairs from per-frame 2nd-order least-squares predictors clustered with LBG
    k-means, per frame the predictor (0-7) x scale exponent (0-12) with the least squared
    error after the decoder's int16 clamp, initial ps = first frame header, gain 0, hist1/hist2
    0, all loop fields 0. Pure Python; float sums use `math.fsum` and coefficients are rounded
    half away from zero. A 6 s cut gives sound.bin of about 55 KB. The 0-12 scale limit (the
    common encoders' limit) reduces a full-scale positive peak in the first frame: with zero
    history the first sample can reach at most 28672 (nibble 7 at scale 12).
  - **loop** (BANNERLOOP, optional): `"sound": {"wav": "<path>", "loop_start": <samples>}`.
    The BNS then has INFO loop flag 1 and loop start = loop_start, and after the last sample
    the Menu jumps back to loop_start (without it the sound plays once, then silence).
    loop_start must be a whole number >= 0, and it and the WAV's sample count must be
    multiples of 14 (whole DSP frames); anything else is refused. Per channel: loop ps = the
    header byte of the frame that starts at loop_start, loop hist1/hist2 = the decoded samples
    loop_start-1 / loop_start-2 (0 when loop_start is 0). The audio frames are the same as
    without the loop; only the INFO loop fields change. Without `"loop_start"` the output is
    byte-identical to the plain `{"wav"}` spec. Calibration (2026-11-18): the only Nintendo
    banner on the dev PC, the Mii Channel (HACA v6, content 0), does not loop (flag 0, start 0)
    but writes its loop fields as the loop-at-0 state: loop ps = frame 0 header (0x35 / 0x75),
    loop hist 0, the rule above for loop_start 0. [UNVERIFIED] for loop_start > 0: no looping
    Nintendo banner was available to compare (the hist rule there is the DSP decoder state).
    The shipped option A loop uses loop_start 0.
    [UNVERIFIED] Byte-identical output is checked only on this machine with Python 3.14.2;
    other machines or Python versions are not checked.
  - The validator (V5) checks: 1 or 2 channels, DATA holds exactly the frames of the sample
    count, gain 0, either no loop (loop flag/start and loop ps/hist1/hist2 0) or loop flag 1
    with whole-frame loop start and sample count and the loop ps/hist1/hist2 recomputed by its
    own decoder (exact match, pad 0), initial hist1/hist2 0, every
    coefficient pair is a stable predictor, a non-silent stream has non-zero coefficients,
    initial ps = first frame header. The predictor-stability and non-zero-coefficient rules
    are OUR stricter checks, not DSP-ADPCM format rules. With `--spec` and a `"sound"` key the stream
    must decode to non-silence, and the BNS must loop exactly when the spec names a
    `loop_start`, from that sample (check `V5.sound.loop`); a spec loop_start that is not a whole
    number >= 0 (false, 0.0, null, a string) fails `V5.sound.loop` too, as the generator refuses it. It prints `V5 sound: silence` or
    `V5 sound: adpcm mono <samples> samples @ <rate> Hz[, loop from sample <n>]`. Its decoder is our own, written
    from the DSP-ADPCM format; it is the only player our BNS has had.

## [UNVERIFIED] list

Each item below is a structure written from documentation and not yet proven by a real
Wii Menu. D4 (System Menu in Dolphin) or a protected real-Wii install closes them.

1. IMET placement (IMET 0x80, MD5 range [0x40,0x640), U8 0x640) - sources agree, but the
   design table differs; no known-good channel banner was available to calibrate against.
2. A zero build-tag slot (0x00-0x40) is accepted by the Wii Menu.
3. BRLYT/BRLAN field layouts: written from mkwiiki BRLYT/BRLAN (documents version 0xA from
   Mario Kart Wii) and WiiBrew Wii_Animations (garbled, gives `FE FF 00 08`); version 8
   is assumed for the Wii Menu.
4. A material with zero TEV stages (flags 0x00000111) uses the default TEV path.
5. A BRLAN with only `pai1` (no `pat1`) is accepted; single `icon.brlan`/`banner.brlan`
   naming (not `_Start`/`_Loop`).
6. BNS: INFO layout (channel table at INFO+0x18, 12-byte channel info, 0x30-byte DSP
   coefficient block), no loop, header size 0x20. Silence mode: zero DSP coefficients,
   stereo (the common writer layout). Sound mode: real coefficients, **mono** (1 channel).
   No Wii Menu, real or Dolphin's System Menu, has ever played a BNS of ours (silence or
   sound), and the 1-channel layout is unconfirmed on a real menu: known BNS files are
   stereo. 16000 Hz is accepted by our checks, but not proven to play at the right speed on
   a menu.
7. Texture map wrap/filter bytes: wrap in bits 0-1 (0 clamp, 1 repeat). There are two
   encodings, chosen per layout by the spec key `"filter"`; the validator accepts exactly
   these two and reports which one it found (`V5 <kind> filter: ...`):
   - `"linear"` (default; every file built before the option existed, byte for byte): all
     filter bits 0, TPL header min/mag filter 1/1. By mkwiiki BRLYT and nw4r's filter
     decoding, 0 means LINEAR, so the pixel-art panes are magnified with linear filtering
     (soft edges at 2-8x).
   - `"nearest"` (an OPTION, for hard pixel edges): sets the MAG filter only. Bit 2 of the
     wrapT byte (byte 3 of the tex map) is 1 in every material of the layout, and every TPL
     header of the layout has min/mag filter 0/0. Our panes are only ever magnified, so the
     mag filter is the one that matters. The min-filter bits (above the wrap bits of the
     wrapS byte, byte 2) are deliberately left at 0: their encoding for "nearest" is
     unconfirmed, so anything the menu draws SMALLER than its layout stays smooth.
   Both are unverified on a Wii Menu. The risk of "nearest", stated plainly: no source we
   trust confirms that the Wii Menu's (older, version 8) layout library reads those bits
   rather than the whole byte as a wrap mode (wii-banner-player reads the whole byte). If
   it reads the whole byte, the wrapT byte becomes 4, 5 or 6 instead of 0, 1 or 2, and the
   picture may be drawn wrong. That is why both variants are built and the real check
   decides. It is also not confirmed that the menu takes the filter from the material
   rather than from the TPL header; "nearest" sets both.
   The validator refuses every other value: any bit above the wrap bits of the wrapS byte,
   any bit above bit 2 of the wrapT byte, a TPL header filter pair other than 1/1 or 0/0,
   and a mix of the two encodings inside one layout. (It used to let wrapS-byte values up
   to 5 and TPL min filters up to 5 through. No file of ours ever had them, we do not know
   what they would mean to the menu, so they are now refused rather than interpreted.)
10. Animation tags (docs disagree or are thin): pane alpha via RLVC target 0x10
    (mkwiiki Targets "PaneAlpha"; the alternative, RLMC material colour alpha, is what
    wii-banner-player animates, and it needs a material colour block we do not write);
    RLTS translate S on texture SRT 0 (mkwiiki, wii-banner-player). The sign of the
    texture translation (d1 clouds drift left with +uv_tx) is assumed, not verified.
11. Hermite evaluation is assumed to be the standard cubic Hermite with slopes in value
    per frame, clamped before the first and after the last key. mkwiiki only says type-2
    keys are (frame, value, blend) floats and does not define the curve. A different
    slope unit would change only in-between-frame motion at corners (and the d1 sky's
    constant slope, 1/480 per frame), never the value at a key.
12. A pai1 with several contents, including a material content (type 1), and keys at
    frame N with loop flag 1 wraps cleanly (frame N is not shown twice).
13. More than 3 picture panes or 3 textures in one layout. The caps are now 12 panes and
    10 textures per layout. The earlier 3/3 was our own conservative number, not a format
    limit: the layout's texture list, material list and pane list are counted lists. More
    than 3 of either has never been shown on a Wii Menu by us, so it stays unverified until
    the real check. The same holds for panes larger than the layout or partly/fully outside
    it, several panes at alpha 0, and textures with transparent texels (all accepted by the
    tools; none shown by a Wii Menu yet).
8. Ticket: ticket ID 0, 0x1E4 = 0xFFFF (as in retail tickets), all content access bits
   set; TMD ratings/IPC mask zero.
9. Exiting the game returns to the Wii Menu (nandloader patch, owned by the forwarder
   coder).

## Title ID check (2026-11-09)

- WiiBrew [Title_database](https://wiibrew.org/wiki/Title_database): no title with code
  `CVXR` and no `CVX*` code (hex 435658xx) in any section. Nearest: `00010002-HCVA` (Wii U
  Menu, vWii) and `00010001-MCVx` (Virtual Console).
- GameTDB (`https://www.gametdb.com/Wii/CVXR`): HTTP 403 to automated fetches, not checked.
  A web search found no use of `CVXR` as a Wii ID.
- Note: the 4th letter of a Nintendo title ID is usually a region letter; `R` is not a
  standard Wii region letter. Harmless for a homebrew channel (the TMD region field is 3).
- Never used: 00000001 (system), 00010002 (system channels), 00010008 (hidden).

## Licence map

| Part | Licence | Shipped where | Source |
|---|---|---|---|
| `banner/`, `tools/`, `tests/`, `forwarder/` | GPL-3.0-or-later (ours) | WAD contents 0 and 2 | this repo |
| Banner art (`icon.png`) | GPL-3.0-or-later (project-own, `ASSET_ATTRIBUTION.md:16`) | content 0 | this repo |
| OSC nandloader | GPL-2.0 | content 1 (separate program, aggregated) | https://github.com/OpenShopChannel/nandloader/tree/944ddc7f6c2204e8efd04de74a016355eaa5c25b |
| HBC wiipax | GPL-2.0 (LZMA SDK parts public domain) | build tool; its decompression stub is inside the packed content 1 | https://github.com/fail0verflow/hbc/tree/13305cfbe5db47eebc5e62aeed14f7adfbb83a5a/wiipax |
| libWiiPy | MIT | build tool only (`.venv`), never vendored | https://github.com/NinjaCheetah/libWiiPy (commit 71ad5b90c) |
| Nintendo certificate chain (CA00000001, CP00000004, XS00000003) | Nintendo | fetched at build time from NUS into `.certcache/`; **not in the repo**; required inside every WAD | Nintendo NUS |

Maintainer ruling 2026-11-09 08:00: the `.wad` MAY carry Nintendo's public certificate
chain (every WAD must, for a WAD manager to install it). It is still fetched at build time
and never committed to the repo.
No Mojang or Nintendo art, and no "Minecraft" in any name (checked by V7).

## Credits and provenance

The channel is experimental. Real-Wii and Dolphin checks: see the status note at the top.

- Banner sound: "Four Stops", an original 12 s looping synth piece made for this project (recipe `banner/designs/d3/sound_score.py`, audio `banner/designs/d3/four-stops.wav`). It uses no samples. Same licence as the project. The November test channels used a 6 s cut of "Another August" by cynicmusic (CC0); that sound is no longer shipped.
- Banner and icon art: built from blocks / engine panoramas drawn with the Isabella II texture pack, "Isabella II" by Bonemouse, licensed under the Creative Commons Attribution 3.0 Unported License (CC BY 3.0), http://creativecommons.org/licenses/by/3.0/ . The pictures are modified (cropped, scaled, pixelated, composed). The full credit is in the repository NOTICE and ASSET_ATTRIBUTION.md.
- The portal, cloud, ember and torch tiles in the banner and icon were drawn by this project with seeded scripts.
- The channel contains no Mojang textures or audio.
