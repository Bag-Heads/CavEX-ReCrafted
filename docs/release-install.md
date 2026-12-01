# Installing CavEX: ReCrafted from the release zip

This page is for players. The zip is built by `tools/make_release.sh` (the only
packager) and checked by `tests/test_make_release.py`. That test checks the
zip's contents. It does not prove anything on a real Wii; hardware results are
listed in the release notes for each version.

## What you need
- A Wii with the Homebrew Channel.
- An SD card or USB stick, formatted FAT32. For a first install, use an empty
  one or one you have backed up.
- A Wii Remote with Nunchuk. A Classic Controller and a GameCube controller
  also work.
- The release zip: `CavEX-ReCrafted-<version>-Wii.zip`.
  A zip whose name ends in `-UNCERTIFIED` did not pass every one of our
  release checks; it still boots and plays on a real Wii.

## 1. Check the download
Unzip somewhere on your PC first. Then run this inside the unzipped folder:

    sha256sum -c SHA256SUMS

Every line must say `OK`. `SHA256SUMS` lists every file in the zip except
itself. `provenance.json` records the commit, the `boot.dol` sha256/md5, its
build stamp (`dol.embedded_build_ids`), the gate results and the real-Wii run
that certified it.

## 2. Copy to the card
The zip looks like this:

    apps/cavex-recrafted/boot.dol
    apps/cavex-recrafted/meta.xml
    apps/cavex-recrafted/icon.png
    apps/cavex-recrafted/config_wii.json
    apps/cavex-recrafted/assets/
    apps/cavex-recrafted/templates/CavEX Tutorial/
    apps/cavex-recrafted/texturepacks/        (README.txt and the optional isabella-ii pack)
    LICENSE, NOTICE, LICENSES/
    README-RELEASE.txt, SHA256SUMS, provenance.json
    docs/                                     (help pages, for reading on your PC)

Copy the **`apps`** folder to the root of the card, keeping the folders. You
should end up with:

- SD card: `sd:/apps/cavex-recrafted/boot.dol`
- USB stick: `usb:/apps/cavex-recrafted/boot.dol`

(On your PC the card is just a drive letter, for example
`D:/apps/cavex-recrafted/boot.dol`.) The files at the top of the zip
(`LICENSE`, `NOTICE`, `docs/` and so on) are for reading; the Wii does not need
them.

Everything the game needs, and everything it saves, stays inside
`apps/cavex-recrafted/`: your `config.json`, worlds, stats, texture packs,
caches and logs. The zip never ships a `config.json` or any world of yours, so
copying a new zip over an old install does not erase your settings. Upstream
CavEX in its own `apps/cavex/` folder is never touched and can sit next to it.

If you start the game from the SD card, it uses the SD card; from USB, it uses
the USB stick. If you launch without choosing a device and the app folder is
missing on the first one, the game can fall back to the other mounted device.

## Upgrading from 0.1.1 or 0.1.0
Earlier versions lived in `apps/CavEX/` or `apps/CaveWii_v2/` (or loose files on
the card root). The first time you start 0.1.2, the game looks in those places
and copies what it can identify as yours into `apps/cavex-recrafted/`:

- your settings (`config.json`),
- your worlds (saves),
- your statistics,
- texture packs made by the earlier Asset Importer.

It checks each copy against the original, and it never changes, renames or
deletes an original. If something is already in the new folder and differs, the
new one is kept and the old one is left alone. Anything it cannot identify
(a loose jar, a pack from somewhere else) is not copied; copy it by hand if you
want it. When it finishes, a note on screen tells you what was copied or what
conflicted. The receipts are in `apps/cavex-recrafted/.migration-v1/`. If power
fails halfway, the next start cleans up the unfinished copy and tries again.

What to do after updating:
1. Check your settings, then open and save one of your copied worlds.
2. Back up the old folder.
3. Delete the old `apps/CavEX/` folder yourself, if it was your ReCrafted
   install. Otherwise the Homebrew Channel shows two entries. The game never
   deletes it. If that folder is a separate, upstream CavEX install, keep it.
4. A sound pack you had chosen (any kind, including a Beta pack) stays chosen
   after the upgrade, and its folder is copied too. You only need to import
   again if that pack was not the chosen one. If it was on the other device (SD
   versus USB), it is not moved, and the game shows "A pack chosen on the other
   storage device was not moved." Import again, or choose it in **Texture
   Packs** under **Sounds**.

## 3. Boot
Start the Homebrew Channel and pick **CavEX: ReCrafted**. The title screen
should appear with the Earth & Ash default textures.

## 3a. The tutorial world
The zip includes a ready-made tutorial world, **Tutorial Island**. To start it,
press **Tutorial** on the title screen. It is not shown in the Play game > Load
list. You land on the beach; follow the numbered gates along the trail. Signs
explain each stop and chests hold what you need: controls, crafting, tools,
mining, smelting, farming and animals, beds, minecarts, redstone and monsters.

The zip carries the world as a template. The first start copies it into
`saves/CavEX Tutorial/` inside the app folder, once. Updating keeps an existing
tutorial and your progress in it.

## 4. If your settings file is lost or broken
The game reads `config.json`. If that file is missing, empty or not valid
JSON, the game loads `config_wii.json` next to it instead and still boots
with the default Wii controls. To reset your settings by hand, copy
`config_wii.json` over `config.json`. Do not delete `config_wii.json`: it is
the fallback.

## 5. Controllers
- **Wii Remote + Nunchuk** (main scheme): D-pad moves, Nunchuk stick looks.
- **Classic Controller** and **GameCube controller**: full schemes. Every
  button is listed in the [controls sheet](controls_sheet.md).
- If a controller disconnects (batteries, out of range, Nunchuk unplugged),
  its player gets a reconnect screen (in single player the game pauses; in
  split-screen the other player keeps playing). When the controller is back,
  let go of every control, then choose **Resume**. A button held across the
  reconnect does not resume the game. In two-player split-screen, a new
  controller takes over a player whose controller is gone.
- Every screen shows one button-hint row at the bottom. Classic L/R/ZL/ZR
  keycaps are lettered in the pack's font; PC builds show keyboard and mouse
  key caps. A new controller shows a notice card; a lost one shows a
  disconnect card.
- Coordinates and FPS show in game. Set `ui.show_coordinates` or
  `ui.show_fps` to false in `config.json` to hide them (default on; hidden
  while F3 is open).

## 6. Your own Beta 1.7.3 look and sound (optional)
No Minecraft files ship in this zip. If you own Beta 1.7.3 you can build a
"Beta 1.7.3" texture pack, with sounds and the C418 music, from your own
`.minecraft` folder. Nothing is downloaded. The music streams from the card.

### On the Wii (no PC needed)
1. Copy only two things from your `.minecraft` folder (about 50 MB). Do not
   copy the whole folder: it can be 1 to 2 GB and holds your launcher account
   files. Put them here, keeping the folders (use `usb:` for a USB drive):
   - `sd:/apps/cavex-recrafted/beta/.minecraft/versions/b1.7.3/b1.7.3.jar`
     (the textures), and
   - for sounds, the folder `resources/` (old launcher) at
     `sd:/apps/cavex-recrafted/beta/.minecraft/resources/`, or, for the new
     launcher, `assets/indexes/pre-1.6.json` with the whole `assets/objects/`
     (keep every object at its original path).

   Keep the leading dot in `.minecraft`. Do not end up with
   `.minecraft/.minecraft`. A jar alone gives textures only.
2. On the title screen, open **Texture Packs**. The first card is **Import
   Beta 1.7.3** (it shows only when the game has found your jar). Press it and
   wait for the result screen. A good result says **Beta 1.7.3 imported** and
   **Textures found: yes | N sounds imported** with N above 0 (after a re-import with only the jar, N can be 0 and the
   screen says **Your existing Beta sounds were kept.** instead). If it asks, pick
   "Beta 1.7.3" in the list and press **A** (**Use pack**).
3. Check it: start a world and listen. Beta's sounds and the C418 music sound
   different from the built-in ones.
   Importing again with only the jar keeps the sounds, music and records your Beta 1.7.3 pack already has.
   Re-importing keeps your old pack as `texturepacks/Beta-1.7.3-old-N`; delete it by hand to free space.
4. To go back to the built-in sounds: **Texture Packs**, switch to the
   **Sounds** tab, move to **Built-in sounds** and press **A** (**Use
   pack**). It switches right away. Your Beta textures stay. Sounds cannot be
   changed inside a world.

Longer step-by-step help: [Where are my Beta
sounds?](beta_sounds_help.md).

Make sure the card has spare room: the importer makes a temporary copy of the
audio while it converts. It reads your files and does not change them. The
importer only looks at the jar and the sound folders named above; it does not
read your account, worlds or launcher settings, and it sends nothing anywhere.

The older layout still works: `beta/b1.7.3.jar` with `beta/resources/` or
`beta/assets/` next to it. A newer jar renamed to `b1.7.3.jar` is refused; the
importer checks that the jar really is Beta 1.7.3.

### On Windows: the CavEX Asset Importer (Pack Helper)
A small separate desktop program, not part of this SD-card zip (it comes as its
own download). Three steps on one screen: choose your jar (it finds the sounds
itself in `%appdata%\.minecraft`, or you can pick your `.minecraft` folder), choose your SD card, click
**Import assets**. It converts the files, checks the copy, names the pack
"Beta 1.7.3" and sets it for your next start in
`apps/cavex-recrafted/config.json`. A damaged, modded or 256x jar is refused
with the file's name, and nothing is installed.

### On Mac and Linux
An importer for Mac and Linux comes later. Until then, use the Wii route above
(it only needs a card reader to copy the folder).

### By hand
This route has no sounds unless you add them. Unzip your jar into
`apps/cavex-recrafted/texturepacks/beta-1.7.3/` and set
`"paths": { "texturepack": "texturepacks/beta-1.7.3" }` in
`apps/cavex-recrafted/config.json`.

### Where are my Beta sounds?
The sounds and music are **not inside the jar**. The jar holds the textures.
Its `paulscode/sound` folder holds sound-engine code, not recordings, so
unzipping the jar will not give you sounds.

The launcher keeps them in your `.minecraft` folder (in `resources/`, or in
`assets/indexes/pre-1.6.json` plus `assets/objects/`). Where `.minecraft` is:

- Windows: `%appdata%\.minecraft`
- Mac: `~/Library/Application Support/minecraft` (no dot)
- Linux: `~/.minecraft`

The sound files only appear after you start Beta 1.7.3 once in the launcher,
because the launcher downloads them then. If you have never started it, do that
first. Copy these files only for yourself. Do not upload or share them.

**On a phone with PojavLauncher:** its game-directory button opens your
`.minecraft` folder in its file browser. Use that to find the folder, then copy
the whole folder to the card at the Wii path above. This phone route is **not
yet tested on a phone**. How you get the folder onto the card, and whether your
PojavLauncher build has the sounds, may differ by phone. If the folder holds
only the jar, there are no sounds to recover.

**If you hear the old sounds:** the result screen said "Sounds aren't
inside the jar". The importer did not find a `resources`
folder with files in it inside `beta/.minecraft/`. Check where you put it. Or
you did not choose the pack in the Sounds list (step 4 shows how).

**If the result says some sounds were skipped:** the text reads "N sounds were
skipped: the Wii ran out of memory". Your jar and your files are fine. Import
again after a fresh start of the game, or use the Windows importer.

Pick a pack in game on the **Texture Packs** screen (it lists `isabella-ii`
and anything else in `texturepacks/`); the change applies at once, sounds and
music included. A pack may be incomplete: each file it lacks falls back, file by
file, to the bundled Earth & Ash art and sound. The C418 music and jukebox
records have no bundled version, so without them those stay silent. The
shipped `apps/cavex-recrafted/texturepacks/README.txt` has the same steps.

Your Beta files give 78 of the game's 80 sound keys. The other two,
`minecart.base` and `minecart.inside` (minecart rolling and riding), do not
exist in Beta 1.7.3 at all: Beta's minecart is silent, so they stay silent too.

## 7. The F3 overlay (for proof shots)
The release settings keep the F3 overlay off and have no button for it. For a
proof shot, set `"debug": { "overlay": "on" }` in
`apps/cavex-recrafted/config.json`, and put the shipped file back afterwards.
Never edit `config_wii.json` for this: the packager refuses a fallback config
with the overlay forced on, or with any capture-rig setting (`debug.autopilot`,
`debug.auto_screenshot`).

## What the packager refuses
`tools/make_release.sh` writes no zip, and exits non-zero, if:
- the `.dol` is not the release build output (`-stock`, `-dev`, `-ci`,
  `-REFUSED-*` and renamed copies are refused), or its build stamp ends in
  `-dev` (a dev build renamed to the release name);
- the `.elf` fails the KERNEL_HEAP (256 KB sidecar), TLS or test-marker gate;
- there is no real-Wii `PASS.json`, or it is not a PASS, is stability-only,
  is not a six-minute walk profile, was run with other LOD settings, or names
  a different build than the `.dol` (a stale or mismatched proof) -- unless
  `--allow-uncertified` is given, which stamps the zip `UNCERTIFIED`;
- the packaged commit lacks `LICENSE`, `icon.png`, `config_wii.json`, the
  Isabella II licence and About files, or the `packs/isabella-ii/` README and
  licence;
- `config_wii.json` is not a JSON object with a controller map, or carries
  capture-rig or forced-overlay debug settings;
- the packaged commit lacks `tools/tutorial_world/build_tutorial.py` or
  `tests/test_tutorial_build.py`, that test fails, or the build fails or
  writes no world.
