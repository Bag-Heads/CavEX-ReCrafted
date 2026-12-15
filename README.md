<p align="center">
  <img src="docs/screenshots/banner-013.png" alt="CavEX: ReCrafted. The Christmas update, 0.1.3, out now. Beta 1.7.3 on the Wii." width="100%">
</p>

<p align="center">A fan-made homebrew survival and building game: fast, and fully playable with only Wii controllers. By <b>BagHeads</b>.</p>

**[Download](../../releases/latest)** · **[Install](#install-wii)** · **[Update](#updating-from-an-older-version)** · **[New in 0.1.3](CHANGES.md#013-2026-12-13)** · **[New in 0.1.2](docs/whats-new-0.1.2.md)** · **[Controls](#controls-playing)** · **[Texture packs](#texture-packs)** · **[What changed](CHANGES.md)** · **[FAQ](#faq)** · **[Troubleshooting](docs/troubleshooting.md)** · **[Known issues](KNOWN_ISSUES.md)**

Latest release: **0.1.3** (2026-12-13).

> [!NOTE]
> **Holiday looks on the Beta 1.7.3 textures no longer need a re-import.** From 0.1.3, a Beta pack imported on any older version gets the holiday looks on its own.

Not affiliated with, endorsed by or sponsored by Mojang or Nintendo. No Mojang or Nintendo files are included. You need your own Beta 1.7.3 jar for the Beta look and sound.

## What it is
A game engine made for the Wii, built on CavEX (xtreme8000) and fCavEX. The goal is to match Beta 1.7.3: the same world generation, block rules, recipes, redstone timing and fluids. A few Wii-only additions sit on top; they are listed in [`CHANGES.md`](CHANGES.md) and never change the world's rules.

## What works
- **Beta 1.7.3 rules.** Redstone machines (torches, wire, repeaters, pistons), fluids, mob spawning, recipes and world generation follow Beta.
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

**In motion** (short clips from a real Wii):

[![Gameplay on a real Wii: the title screen, snowy hills, a village, a dock, a camp with a Nether portal, and two players in split-screen](docs/screenshots/hero.gif)](docs/screenshots/hero.gif)<br>A quick tour.

[![Two players walking around a snowy camp in split-screen](docs/screenshots/split-screen-play.gif)](docs/screenshots/split-screen-play.gif)<br>Two players in split-screen.

## Install (Wii)
You need a Wii with the Homebrew Channel, and an SD card or USB stick formatted FAT32.

1. Download the zip from [Releases](../../releases/latest) and unzip it.
2. Copy the `apps` folder onto your SD card or USB stick. You should end up with `apps/cavex-recrafted/boot.dol`.
3. Open the Homebrew Channel and start **CavEX: ReCrafted**.

First time playing? Pick **Tutorial** on the title screen.

The game comes with its own textures and sounds. To use the real Beta 1.7.3 ones, see [Texture packs](#texture-packs).

Two small notes:
- The zip name ends in `-UNCERTIFIED` because the build did not pass every one of our own release checks. It still boots and plays on a real Wii.
- To check your download, run `sha256sum -c SHA256SUMS` in the unzipped folder. Every line should say OK.

Stuck? The [full install guide](docs/release-install.md) and [Troubleshooting](docs/troubleshooting.md) go deeper.

## Optional: start it from the Wii Menu
Want a CavEX tile on the Wii Menu itself? There is a small optional channel file, `CavEX-ReCrafted-channel.wad`, in its [own release](../../releases/tag/channel-v1.0), separate from the game download. Click the tile, press **Start**, and the game loads.

It installs into the Wii's system memory, so it is for people who already have Priiloader and a NAND backup. **Read the [channel guide](docs/wii-menu-channel.md) first.** You do not need it to play.

## Updating from an older version
Your worlds, settings, skins and packs are kept. The zip only holds the game's own files.

### From 0.1.2
1. **Back up.** Copy the `apps` folder from your card to your PC.
2. Download the new zip from [Releases](../../releases/latest) and unzip it.
3. Copy the new `apps` folder onto the same card. When your PC asks, choose **merge** and **replace files**. Don't delete the old folder first. (On a Mac, hold Option while dragging and choose **Merge**.)
4. Start the game.

Keep your own texture packs in their own folder under `texturepacks/`. Anything you changed inside `assets/` or `texturepacks/isabella-ii/` is replaced by the update.

### From 0.1.0 or 0.1.1
Do the four steps above. If the card root has loose `saves`, `stats` or `texturepacks` folders or a `config.json`, back those up too. Then:

5. **Wait for the first start to finish.** The screen says **Updating ReCrafted** while the game copies your old worlds, settings, statistics and packs into the new folder. It takes a few minutes. If the power goes out, nothing is lost; start the game again and it picks the copy back up.
6. **Read the note at the end.** Most of the time it says everything was copied.
7. **Check your worlds.** Load the ones you care about and look around.
8. **Then delete the old `apps/CavEX/` folder**, so the Homebrew Channel stops showing two entries. Only do this if that folder was your ReCrafted install. If it is the original CavEX, leave it.

The game never changes or deletes your old files. Only you do, in step 8.

<details>
<summary>What the other end-of-update notes mean</summary>

- **A note about conflicts:** something with the same name was already in the new folder. The new folder's copy was kept and the old one left alone. A world found in two places shows up twice, the second as "&lt;name&gt; (other copy)".
- **"A pack chosen on the other storage device was not moved":** your old pack is on the other device (SD versus USB). Pick it or import it again from **Texture Packs**.
- **A "Worlds not moved" card on the title screen:** it names the folder where those worlds still are. Copy them over by hand if you want them.
- **Card too full:** whatever did not fit is copied on a later start, once there is room.
- **Missing Beta sounds:** import your Beta files once more from **Texture Packs** > **Import Beta 1.7.3**. Sounds you already have are kept.
- Files the game does not recognise (a loose jar, a pack from somewhere else) are not copied. Copy those by hand. A log of what was copied is in `apps/cavex-recrafted/.migration-v1/`.

</details>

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

A few things to know:
- There is no throw button. Drop items from the inventory screen.
- Home closes any open menu. Press it again for the Game menu.
- If a controller disconnects, reconnect it, let go of everything, then choose **Resume**. In split-screen, a new controller takes over for the player whose controller is gone.
- The buttons for each screen are shown along the bottom.
- Your coordinates and FPS show while you play. To hide them, set `ui.show_coordinates` and `ui.show_fps` to off in `config.json`.
- NES/SNES Classic Mini, uDraw, DJ Hero and Taiko controllers are not supported.

## Real Beta servers
Joins Beta 1.7.3 servers (protocol 14) in **offline mode** (`online-mode=false`). Mojang/Minecraft.net online-mode authentication is **not** supported. Tested against a pinned vanilla Beta 1.7.3 server.

## Storage
- The game lives in `apps/cavex-recrafted/` on the SD card or USB stick. Everything it saves stays inside that folder: `config.json`, `saves/`, `stats/`, `skins/` and `texturepacks/`.
- Upstream CavEX in its own folder is never touched.
- Updating: see [Updating from an older version](#updating-from-an-older-version).

## Texture packs
The game comes with two packs:
- **Earth & Ash** (the default): original art, CC0 1.0.
- **Isabella II** by Bonemouse, CC BY 3.0 ([licence](http://creativecommons.org/licenses/by/3.0/), [forum thread](http://www.minecraftforum.net/topic/242175-Isabella/)). Some files were changed for this game.

### Use your own Beta 1.7.3 textures and sounds
These are not included. You need your own copy of Minecraft Beta 1.7.3. You can do the import on the Wii itself:

1. On your PC, open your `.minecraft` folder and copy only these (about 50 MB). Don't copy the whole folder; it is huge and holds your account files.
   - `versions/b1.7.3/b1.7.3.jar`
   - `resources/` (old launcher), or `assets/indexes/pre-1.6.json` and `assets/objects/` (new launcher)
2. Put them on the card in `apps/cavex-recrafted/beta/.minecraft/`, keeping the same folders.
3. In the game, open **Texture Packs** and choose **Import Beta 1.7.3**. When it finishes, pick the **Beta 1.7.3** pack.

The jar on its own gives you textures but no sounds. If you get no sounds, see [Where are my Beta sounds?](docs/release-install.md#where-are-my-beta-sounds)

Other ways to do it:
- **On Windows:** the CavEX Asset Importer (Pack Helper) pulls textures and sounds from your jar and names the pack "Beta 1.7.3". Nothing is downloaded.
- **By hand:** unzip your jar into `apps/cavex-recrafted/texturepacks/<name>/` on the card. You get no sounds this way unless you add them yourself.

Details are in the [install guide](docs/release-install.md#your-own-beta-173-look-and-sound).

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
