<p align="center">
  <img src="docs/screenshots/banner.png" alt="CavEX: ReCrafted" width="100%">
</p>

<h3 align="center">Beta 1.7.3 for the Wii</h3>

<p align="center">A fan-made homebrew survival and building game: fast, and fully playable with only Wii controllers. By <b>BagHeads</b>.</p>

[![Gameplay on a real Wii: the title screen, snowy hills, a village, a dock, a camp with a Nether portal, and two players in split-screen](docs/screenshots/hero.gif)](docs/screenshots/hero.gif)

**[Download](../../releases/latest)** · **[Install](#install-wii)** · **[Update](#updating-from-an-older-version)** · **[New in 0.1.3](CHANGES.md#013-2026-12-13)** · **[New in 0.1.2](docs/whats-new-0.1.2.md)** · **[Controls](#controls-playing)** · **[Texture packs](#texture-packs)** · **[What changed](CHANGES.md)** · **[FAQ](#faq)** · **[Troubleshooting](docs/troubleshooting.md)** · **[Known issues](KNOWN_ISSUES.md)**

Latest release: **0.1.3** (2026-12-13).

> [!NOTE]
> **Holiday looks on the Beta 1.7.3 textures no longer need a re-import.** From 0.1.3, a Beta pack imported on any older version gets the holiday looks on its own.

Not affiliated with, endorsed by or sponsored by Mojang or Nintendo. No Mojang or Nintendo files are included. You need your own Beta 1.7.3 jar for the Beta look and sound.

Repository: CavEX-ReCrafted (`github.com/Bag-Heads/CavEX-ReCrafted`).

## What it is
A game engine made for the Wii, built on CavEX (xtreme8000) and fCavEX. The goal is to match Beta 1.7.3: the same world generation, block rules, recipes, redstone timing and fluids. A few Wii-only additions sit on top; they are listed in [`CHANGES.md`](CHANGES.md) and never change the world's rules.

## What works
- **Beta 1.7.3 rules.** Redstone machines (torches, wire, repeaters, pistons), fluids, mob spawning, recipes and world generation follow Beta, checked by golden and oracle tests.
- **Two-player split-screen** on one Wii, including Nether travel together (far land is off while split, by design).
- **Far land.** Distant terrain is drawn beyond the normal view distance (optional LOD setting).
- **Statistics screen like Beta** (Game menu > Statistics), with each player's own numbers in split-screen. [How it works](docs/whats-new-0.1.2.md#statistics-screen)
- **Custom player skins** (your own screen only). [How to add one](docs/whats-new-0.1.2.md#custom-player-skins)
- **Holiday looks** that switch on by date (decoration only; the world's rules never change). [Dates and details](docs/whats-new-0.1.2.md#holiday-looks)
- **Background saving.** No more autosave pauses (new in 0.1.3).
- **Sort button** for your inventory and chests (new in 0.1.3).
- **One-press crafting**, also on Beta 1.7.3 servers (new in 0.1.3).
- **Optional update check**, off by default (new in 0.1.3).
- **Your own Beta 1.7.3 textures and sounds**, imported on the Wii, no PC needed.
- **Beta 1.7.3 servers** in offline mode.
- **Runs from an SD card or a USB stick.**
- **Saving and reloading worlds**, with a new-world tutorial.

Everything new in 0.1.3 is listed in [`CHANGES.md`](CHANGES.md#013-2026-12-13). How the 0.1.2 features work, with the exact buttons: [`docs/whats-new-0.1.2.md`](docs/whats-new-0.1.2.md). What changed in each release is in [`CHANGES.md`](CHANGES.md).

## Screenshots
All pictures are from a real Wii. They show the game with the player's own Beta 1.7.3 textures imported. Those textures are **not included**; the game comes with the Earth & Ash pack.

| | |
|---|---|
| [![A village with a stone keep](docs/screenshots/village.png)](docs/screenshots/village.png)<br>A village to explore. | [![Two players in split-screen at a camp with a Nether portal](docs/screenshots/split-screen.png)](docs/screenshots/split-screen.png)<br>Two-player split-screen. |
| [![A Nether portal on a snowy hill](docs/screenshots/landscape.png)](docs/screenshots/landscape.png)<br>A Nether portal in the snow. | [![Title screen](docs/screenshots/title.png)](docs/screenshots/title.png)<br>The title screen. |
| [![Recipe list and inventory](docs/screenshots/crafting.png)](docs/screenshots/crafting.png)<br>Recipes and inventory, with the button-hint row at the bottom. | [![Game menu](docs/screenshots/game-menu.png)](docs/screenshots/game-menu.png)<br>Game menu, with Achievements and Statistics. |

**In motion** (a short clip from a real Wii):

[![Two players walking around a snowy camp in split-screen](docs/screenshots/split-screen-play.gif)](docs/screenshots/split-screen-play.gif)<br>Two players in split-screen.

## Install (Wii)
You need a Wii with the Homebrew Channel and a FAT32 SD card or USB stick. Full guide: [`docs/release-install.md`](docs/release-install.md).
1. Download the zip from [Releases](../../releases/latest). Unzip it on your PC and run `sha256sum -c SHA256SUMS` (every line must say OK). A zip ending `-UNCERTIFIED` did not pass every one of our release checks; it still boots and plays on a real Wii.
2. Copy the zip's `apps/cavex-recrafted/` folder to the root of the SD card **or** the USB stick, so you get:
   - SD: `sd:/apps/cavex-recrafted/boot.dol`
   - USB: `usb:/apps/cavex-recrafted/boot.dol`

   Everything the game needs and everything it saves stays inside that folder.
3. Start the Homebrew Channel and pick **CavEX: ReCrafted**.
4. Try the **Tutorial** button on the title screen for a guided trail. (The tutorial world is not in the Play game > Load list.)

If `config.json` is lost or broken the game falls back to `config_wii.json`.

### Beta sounds
Sounds are not inside the Beta jar. See [Where are my Beta sounds?](docs/release-install.md#where-are-my-beta-sounds).

## Updating from an older version
Follow these steps in order and nothing of yours is lost. The game never changes or deletes your old files; only you do, at the very end.

1. **Back up first.** Put the SD card or USB stick in your PC and copy the whole `apps` folder to your PC. If the card root also has loose `saves`, `stats` or `texturepacks` folders or a `config.json` from an old install, copy those too.
2. **Download and check the new zip.** Get it from [Releases](../../releases/latest), unzip it on your PC and run `sha256sum -c SHA256SUMS` in the unzipped folder. Every line must say OK.
3. **Copy the new `apps` folder onto the same card or stick** that holds your old install, so you get `apps/cavex-recrafted/boot.dol`. Do not delete anything first.
   - If `apps/cavex-recrafted/` is already there, let your PC **merge** the folders and replace files with the same name. Never delete the old folder and never pick an option that replaces the whole folder (on a Mac, hold Option while dragging and choose **Merge**).
   - The zip only brings the game's own files: `boot.dol`, `meta.xml`, `icon.png`, `config_wii.json`, `assets/`, `templates/`, `texturepacks/README.txt` and `texturepacks/isabella-ii/`. It has no `config.json`, no `saves/`, no `stats/`, no `skins/` and no pack of yours, so your settings, worlds, statistics, achievements, skins and imported packs stay as they are.
4. **Start the game from that card or stick** in the Homebrew Channel (pick **CavEX: ReCrafted**). Started from SD it uses the SD card; started from USB it uses the USB stick.
5. **Coming from 0.1.1 or 0.1.0: let the first start finish.** The game looks in the old places (`apps/CavEX/`, `apps/CaveWii_v2/` and the card root) and copies your settings, worlds, statistics with achievements, and texture and sound packs into `apps/cavex-recrafted/`. It checks every copied file against the original.
   - The screen says **Updating ReCrafted** and shows what it is copying and "Item N of M". This takes a few minutes.
   - It is best to leave the Wii on. If the power does go out, your old files are untouched; start the game again and the copy starts over and finishes.
   - If the card is too full, what did not fit waits and is copied on a later start, once there is room.
6. **Read the note at the end.**
   - "Your verified ReCrafted data was copied. Original folders were kept." means everything it recognised came over.
   - A note about conflicts means something with the same name was already in the new folder. The copy in the new folder was kept and the old one was left alone. A world found in two places shows up a second time as "<name> (other copy)".
   - "A pack chosen on the other storage device was not moved." means your old texture or sound pack is on the other device (SD versus USB). Choose it or import it again from **Texture Packs**.
   - A **Worlds not moved** card on the title screen names the folder where those worlds still are. Copy them by hand if you want them.
   - Files the game could not identify (a loose jar, a pack from somewhere else) are never copied. Copy them by hand. The receipts are text files in `apps/cavex-recrafted/.migration-v1/`.
7. **Check before you delete anything.** Open **Options** and look at your settings. Open **Play game**, load each world you care about, look around, then **Save and quit**. In a world, press Home and open **Achievements** and **Statistics**.
8. **Beta textures and sounds.** A pack you had chosen is copied and stays chosen. If your Beta sounds are missing, or to get the holiday looks on your Beta pack, import your Beta files once more: **Texture Packs** > **Import Beta 1.7.3**. Importing again keeps the Beta sounds you already have.
9. **Only now, remove the old install.** When everything is there and your backup from step 1 is safe, delete the old `apps/CavEX/` folder yourself so the Homebrew Channel stops showing two entries. Do this **only if that folder was your ReCrafted install**. If it is a separate upstream CavEX install, keep it.

**Later updates (0.1.2 to a newer version)** use steps 1 to 4 only: back up, check the zip, merge the new `apps/cavex-recrafted/` over the old one, start the game. Files of yours that sit inside `assets/` or `texturepacks/isabella-ii/` are replaced by the new ones, so keep your own packs in their own folder under `texturepacks/`.

More detail: [storage and migration](docs/release-install.md#upgrading-from-011-or-010).

## Controls (playing)
Full sheet: [`docs/controls_sheet.md`](docs/controls_sheet.md) section 1. Menus and the chat keyboard are in sections 2 and 3 of that sheet.

| Action | Wii Remote + Nunchuk | Classic Controller | GameCube |
|---|---|---|---|
| Walk | D-pad | left stick | control stick |
| Look | Nunchuk stick | right stick | C-stick |
| Jump | B | A | A |
| Break / attack | Nunchuk Z | ZR | R |
| Place / use | Nunchuk C | ZL | L |
| Inventory | A | X | Y |
| Sneak (toggle: tap on, tap off) | Button 1 | Y | Z |
| Hotbar prev / next | Minus / Plus | full L / full R | B / X |
| Chat (online) | tap Button 2 | D-pad Up | D-pad Up |
| Pause | Home | Home | Start |

NES/SNES Classic Mini, uDraw, DJ Hero and Taiko controllers are not supported.

No controller has a throw button; drop items from the inventory screen. While a menu is open, Home closes it; press Home again for the Game menu. If a controller disconnects, its player gets a reconnect screen: release the controls after reconnecting, then choose Resume. In two-player split-screen, a new controller takes over a player whose controller is gone.

Screens show one button-hint row at the bottom, the same on every screen. Classic L/R/ZL/ZR keycaps are lettered in the pack's font, and PC builds show keyboard and mouse key caps. A new controller shows a notice card, and a lost one shows a disconnect card. GameCube pad hot-plug is fixed.

In game, your coordinates and FPS show on screen. Turn them off with `ui.show_coordinates` and `ui.show_fps` in `config.json` (both default on; hidden while F3 is open).

## Real Beta servers
Joins Beta 1.7.3 servers (protocol 14) in **offline mode** (`online-mode=false`). Mojang/Minecraft.net online-mode authentication is **not** supported. Tested against a pinned vanilla Beta 1.7.3 server.

## Storage
- The game lives in `apps/cavex-recrafted/` on the SD card or USB stick. Everything it saves stays inside that folder: `config.json`, `saves/`, `stats/`, `skins/` and `texturepacks/`.
- Upstream CavEX in its own folder is never touched.
- Updating: see [Updating from an older version](#updating-from-an-older-version).

## Texture packs
- Default: **Earth & Ash**, original art, CC0 1.0.
- Optional pick-able pack **Isabella II** by Bonemouse, CC BY 3.0 (http://creativecommons.org/licenses/by/3.0/, http://www.minecraftforum.net/topic/242175-Isabella/). Some files were modified for this game.
- **Beta 1.7.3 look and sound are not included.** Bring your own `b1.7.3` jar.
- **Import Beta 1.7.3 on the Wii** (no PC needed):
  1. Copy only two things (about 50 MB) from your `.minecraft` folder, not the whole folder (it can be 1 to 2 GB and holds account files): `versions/b1.7.3/b1.7.3.jar` and `resources/` (old launcher), or `assets/indexes/pre-1.6.json` with `assets/objects/`. Put them in `sd:/apps/cavex-recrafted/beta/.minecraft/` (or `usb:/...`), keeping the folders. A jar alone gives textures only.
  2. In the game, open **Texture Packs** and choose **Import Beta 1.7.3**. Wait for the result screen, then pick the "Beta 1.7.3" pack.
  3. No sounds? See [Where are my Beta sounds?](docs/release-install.md#where-are-my-beta-sounds).
- Other routes: on Windows, the **CavEX Asset Importer** (Pack Helper) imports textures and sounds from your jar. It finds the sounds automatically and names the pack "Beta 1.7.3". Nothing is downloaded.
- Or unzip your jar into `apps/cavex-recrafted/texturepacks/<name>/` on the card by hand. This route has no sounds unless you add them: point the sound folder at `.minecraft/resources`.
- Details: [`docs/release-install.md`](docs/release-install.md) section 6 and [Where are my Beta sounds?](docs/release-install.md#where-are-my-beta-sounds).

## FAQ
**Do I need a Minecraft jar?**
No. The game is complete without one and comes with its own Earth & Ash textures and sound effects. A Beta 1.7.3 jar of your own is only needed if you want the Beta look and sound. See [Texture packs](#texture-packs).

**Can I play online?**
Yes, on Beta 1.7.3 servers that run in offline mode (`online-mode=false`). Mojang account login is not supported. See [Real Beta servers](#real-beta-servers).

**Which controllers work?**
Wii Remote + Nunchuk, Classic Controller, or GameCube controller. A Wii Remote on its own is not enough. Buttons are in [Controls](#controls-playing).

**How many players?**
One or two. Two players share the screen (split-screen) on one Wii.

**Is there music?**
Only after you import your own Beta 1.7.3 sounds. The built-in sound effects have no music.

**Where are my worlds?**
In `apps/cavex-recrafted/saves/` on the SD card or USB stick you started the game from. Statistics are in `stats/` and settings in `config.json`, in the same folder. Back up the whole `apps/cavex-recrafted/` folder now and then.

**Will it change my old CavEX install?**
No. The game only writes inside `apps/cavex-recrafted/`. An upstream CavEX install in its own folder is never touched. When you update from 0.1.0 or 0.1.1, old ReCrafted files are copied, never changed. See [Updating from an older version](#updating-from-an-older-version).

**Something is not working.**
See [Troubleshooting](docs/troubleshooting.md) and [`KNOWN_ISSUES.md`](KNOWN_ISSUES.md). To report a bug or a difference from Beta 1.7.3, open an issue; see [`CONTRIBUTING.md`](CONTRIBUTING.md).

## Known issues
See [`KNOWN_ISSUES.md`](KNOWN_ISSUES.md). Fixes for common problems: [Troubleshooting](docs/troubleshooting.md).

## Credits
Full list: [`NOTICE`](NOTICE); licence texts in [`LICENSES/`](LICENSES).
- Engine: CavEX by xtreme8000 (GPLv3); fCavEX by yyy257, ByteBit and jilleb.
- Boot credit cards (c) 2026 BagHeads, CC BY-ND 4.0.
- Wii hand pointer: Homebrew Channel team (Team Twiizers / fail0verflow), GPLv2, used unchanged.
- Controller button glyphs: WiiBrew uploaders Clorox, Hiker13526, Flark and Crayon (used with credit; no licence stated on WiiBrew).
- Isabella II textures: Bonemouse, CC BY 3.0.
- Holiday (seasonal) art for Christmas, Halloween, Holy Week and Easter: CavEX ReCrafted contributors, CC0 1.0. The Isabella II holiday tiles are modified Isabella II art (Bonemouse, CC BY 3.0).
  - Inspiration only, with thanks (no files or pixels copied; no endorsement implied): [WhyJan's Christmas Texture Pack](https://www.planetminecraft.com/texture-pack/whyjans-christmas-texture-pack-6713473/) (December ideas), Reddit user u/Expert-Profession-36 (red chest idea), and Christmas Paintings on CurseForge (Santa-hat painting idea). Full details in `NOTICE`.
- Libraries: cglm (MIT), cNBT (Beer-ware), lodepng (zlib-style), parson (MIT), m-lib (BSD-2), miniaudio and stb_vorbis (public domain option), libogc (zlib/BSD-2, patched sidecar), zlib.

## History
This project branched from [jilleb/fCavEX](https://github.com/jilleb/fCavEX) at commit [`7023e0e`](https://github.com/jilleb/fCavEX/commit/7023e0e025ac5ad45e389755192e84392ee1b040) (2025-08-31), itself a fork of [xtreme8000/CavEX](https://github.com/xtreme8000/CavEX). See those repositories for the upstream commit history and authors. About 3,550 commits of CavEX: ReCrafted work followed; this public repository starts from a single clean snapshot of that work (release 0.1.0).

## Building from source
Want to help? Read [`CONTRIBUTING.md`](CONTRIBUTING.md) first.
Players do not need this; the release zip is ready to play.
- Wii: devkitPro devkitPPC plus a **patched libogc "sidecar"** (256 KB KERNEL_HEAP; recipe in [`third_party/libogc-kernel-heap/README.md`](third_party/libogc-kernel-heap/README.md)). Stock libogc starves the Wiimote. Use the `cwbuild wii-release` flow; release builds are gated (changed md5, build ID, TLS, boot-safety check).
- PC (tests): `cmake --preset verify && cmake --build --preset verify`, then `ctest --test-dir build-verify`.

## Licence
GPLv3 (see [`LICENSE`](LICENSE)); third-party parts under their own licences as listed in [`NOTICE`](NOTICE).
