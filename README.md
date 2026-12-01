# CavEX: ReCrafted

A blocky survival and building game for the Nintendo Wii. It plays like Beta 1.7.3, runs fast, and needs only Wii controllers. By **BagHeads**.

[![Title screen on a real Wii](docs/screenshots/title.png)](docs/screenshots/title.png)

**[Download](../../releases/latest)** · **[Install](#install-wii)** · **[Controls](#controls-playing)** · **[Texture packs](#texture-packs)** · **[What changed](CHANGES.md)** · **[Known issues](KNOWN_ISSUES.md)**

Latest release: **0.1.2** (2026-12-01).

Not affiliated with, endorsed by or sponsored by Mojang or Nintendo. No Mojang or Nintendo files are included. You need your own Beta 1.7.3 jar for the Beta look and sound.

Repository: CavEX-ReCrafted (`github.com/Bag-Heads/CavEX-ReCrafted`).

## What it is
A game engine made for the Wii, built on CavEX (xtreme8000) and fCavEX. The goal is to match Beta 1.7.3: the same world generation, block rules, recipes, redstone timing and fluids. A few Wii-only additions sit on top; they are listed in [`CHANGES.md`](CHANGES.md) and never change the world's rules.

## What works
- **Plays like Beta 1.7.3.** Redstone machines (torches, wire, repeaters, pistons), fluids, mob spawning, recipes and world generation follow Beta, checked by golden and oracle tests.
- **Two-player split-screen** on one Wii, including Nether travel together (far land is off while split, by design).
- **Far land.** Distant terrain is drawn beyond the normal view distance (optional LOD setting).
- **Statistics screen like Beta** (Game menu > Statistics), with each player's own numbers in split-screen.
- **Custom player skins** (your own screen only).
- **Holiday looks** that switch on by date (decoration only; the world's rules never change).
- **Your own Beta 1.7.3 textures and sounds**, imported on the Wii, no PC needed.
- **Beta 1.7.3 servers** in offline mode.
- **Runs from an SD card or a USB stick.**
- **Saving and reloading worlds**, with a new-world tutorial.

What changed in each release is in [`CHANGES.md`](CHANGES.md).

## Screenshots
All pictures are from a real Wii. They show the game with the player's own Beta 1.7.3 textures imported. Those textures are **not included**; the game comes with the Earth & Ash pack.

| | |
|---|---|
| [![A village with a stone keep](docs/screenshots/village.png)](docs/screenshots/village.png)<br>A village to explore. | [![Two players in split-screen at a camp with a Nether portal](docs/screenshots/split-screen.png)](docs/screenshots/split-screen.png)<br>Two-player split-screen. |
| [![A Nether portal on a snowy hill](docs/screenshots/landscape.png)](docs/screenshots/landscape.png)<br>A Nether portal in the snow. | [![A lava lake in the Nether](docs/screenshots/nether.png)](docs/screenshots/nether.png)<br>The Nether. |
| [![Minecart rails and redstone torches in the snow](docs/screenshots/rails.png)](docs/screenshots/rails.png)<br>Rails and redstone. | [![Recipe list and inventory](docs/screenshots/crafting.png)](docs/screenshots/crafting.png)<br>Recipes and inventory, with the button-hint row at the bottom. |
| [![Game menu](docs/screenshots/game-menu.png)](docs/screenshots/game-menu.png)<br>Game menu, with Achievements and Statistics. | |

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

### Upgrading from 0.1.1 or 0.1.0
- On the first launch of 0.1.2 the game copies your 0.1.1 (and 0.1.0) saves, settings and texture packs into `apps/cavex-recrafted/` and leaves the originals untouched.
- The first start after an upgrade takes a few minutes while it copies. It shows a note when it is done; receipts are in `.migration-v1/` inside the new folder.
- If the power goes out during the copy, your old files are untouched; start the game again and it finishes.
- Anything it cannot identify is left where it is for you to copy by hand.
- **Check your settings and open a copied world before you delete anything.**
- Upstream CavEX (`apps/cavex`) is never touched and can sit side by side.

Details: [storage and migration](docs/release-install.md#upgrading-from-011-or-010).

### Beta sounds
Sounds are not inside the Beta jar. See [Where are my Beta sounds?](docs/release-install.md#where-are-my-beta-sounds).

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

## Storage and updates
- Install in `apps/cavex-recrafted/` on the SD card or USB stick. All Wii game data stays inside that folder.
- Verified 0.1.0/0.1.1 data is copied on first launch; originals and upstream CavEX are kept. See [storage and migration](docs/release-install.md#upgrading-from-011-or-010).
- After checking the migrated settings and saving/reloading your worlds, back up the originals and delete the old ReCrafted `apps/CavEX/` folder yourself to remove its duplicate Homebrew Channel entry. If that folder is a separate upstream CavEX install, keep it.
- A texture or sound pack you had chosen stays chosen and is copied too. Import your Beta files again only if it was not the chosen pack, or if it was on the other storage device (the game then shows "A pack chosen on the other storage device was not moved.").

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

## Known issues
See [`KNOWN_ISSUES.md`](KNOWN_ISSUES.md).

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
Players do not need this; the release zip is ready to play.
- Wii: devkitPro devkitPPC plus a **patched libogc "sidecar"** (256 KB KERNEL_HEAP; recipe in [`third_party/libogc-kernel-heap/README.md`](third_party/libogc-kernel-heap/README.md)). Stock libogc starves the Wiimote. Use the `cwbuild wii-release` flow; release builds are gated (changed md5, build ID, TLS, boot-safety check).
- PC (tests): `cmake --preset verify && cmake --build --preset verify`, then `ctest --test-dir build-verify`. See [`docs/build_architecture.md`](docs/build_architecture.md).

## Licence
GPLv3 (see [`LICENSE`](LICENSE)); third-party parts under their own licences as listed in [`NOTICE`](NOTICE).
