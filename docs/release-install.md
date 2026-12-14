# Installing CavEX: ReCrafted

## What you need
- A Wii with the Homebrew Channel.
- An SD card or USB stick, formatted FAT32.
- A Wii Remote with Nunchuk, a Classic Controller, or a GameCube controller. A Wii Remote on its own is not enough.
- The zip from the [Releases page](../../../releases/latest).

A zip name ending in `-UNCERTIFIED` means the build did not pass every one of our own release checks. It still boots and plays on a real Wii.

## Install
1. Unzip the download on your PC.
2. Copy the **`apps`** folder to your card or stick. You should end up with `apps/cavex-recrafted/boot.dol`.
3. Put the card in the Wii, open the Homebrew Channel and start **CavEX: ReCrafted**.

That's it. You should see the title screen.

Good to know:
- The other files in the zip (`LICENSE`, `NOTICE`, `docs/`) are just for reading. The Wii doesn't need them.
- The game keeps everything in `apps/cavex-recrafted/`: settings, worlds, statistics, packs.
- Started from the SD card, it uses the SD card. Started from USB, it uses the USB stick.
- The original CavEX in its own `apps/cavex/` folder is never touched. Both can sit on the same card.
- Want to check the download? Run `sha256sum -c SHA256SUMS` in the unzipped folder. Every line should say `OK`.

## The tutorial
New to the game? Press **Tutorial** on the title screen. You land on a beach on **Tutorial Island**. Follow the numbered gates. Signs explain each stop and chests hold what you need: controls, crafting, tools, mining, smelting, farming, beds, minecarts, redstone and monsters.

The tutorial world isn't in the **Play game** list; the Tutorial button is the way in. Updating the game keeps your progress in it.

## Upgrading from 0.1.1 or 0.1.0
The step-by-step is in the [README](../README.md#updating-from-an-older-version). This is what happens behind it.

Older versions lived in `apps/CavEX/` or `apps/CaveWii_v2/`, or as loose files on the card. The first time you start the new version, it finds those and copies them into `apps/cavex-recrafted/`:
- your settings,
- your worlds,
- your statistics,
- texture packs made by the earlier Asset Importer.

What you can count on:
- **Your old files are never changed, renamed or deleted.** Every copy is checked against the original.
- If something with the same name is already in the new folder, the new one is kept and the old one is left alone.
- Files the game doesn't recognise (a loose jar, a pack from somewhere else) aren't copied. Copy those by hand.
- If the power fails halfway, the next start cleans up and tries again.
- At the end, a note tells you what was copied. A log is kept in `apps/cavex-recrafted/.migration-v1/`.

Afterwards:
1. Look at your settings, then open and save one of your worlds.
2. Back up the old folder.
3. Delete the old `apps/CavEX/` folder if it was your ReCrafted install. Until you do, the Homebrew Channel shows two entries. If that folder is the original CavEX, keep it.

**Sound packs:** the pack you had chosen comes along and stays chosen. If it was on the other device (SD versus USB), the game says "A pack chosen on the other storage device was not moved." Import it again, or pick it in **Texture Packs** under **Sounds**.

## If your settings get lost or broken
The game reads `config.json`. If that file is missing or damaged, it starts with the defaults from `config_wii.json` instead.

To reset your settings yourself, copy `config_wii.json` over `config.json`. Don't delete `config_wii.json`.

## Controllers
- **Wii Remote + Nunchuk:** D-pad moves, Nunchuk stick looks.
- **Classic Controller** and **GameCube controller** work fully too.
- Every button is in the [controls sheet](controls_sheet.md). Each screen also shows its buttons along the bottom.

**If a controller disconnects** (flat batteries, out of range, Nunchuk unplugged), that player gets a reconnect screen. In single player the game pauses. In split-screen the other player keeps playing. Reconnect, let go of every button and stick, then choose **Resume**. Holding a button won't resume the game.

To hide the coordinates and FPS, set `ui.show_coordinates` or `ui.show_fps` to false in `config.json`.

## Your own Beta 1.7.3 look and sound
This is optional. No Minecraft files come with the game. If you own Beta 1.7.3, you can make a "Beta 1.7.3" pack with its textures, sounds and C418 music from your own `.minecraft` folder. Nothing is downloaded.

### On the Wii (no PC program needed)
1. **Copy two things** from your `.minecraft` folder to the card, about 50 MB in total. Don't copy the whole folder; it can be 1 to 2 GB and holds your launcher account files.
   - The textures: `versions/b1.7.3/b1.7.3.jar`
   - The sounds: the `resources/` folder (old launcher), or `assets/indexes/pre-1.6.json` plus all of `assets/objects/` (new launcher)

   Put them in `apps/cavex-recrafted/beta/.minecraft/` and keep the folders as they were, like this:

       apps/cavex-recrafted/beta/.minecraft/versions/b1.7.3/b1.7.3.jar
       apps/cavex-recrafted/beta/.minecraft/resources/

   Keep the dot in `.minecraft`, and don't end up with `.minecraft/.minecraft`.
2. **Import.** On the title screen open **Texture Packs** and press **Import Beta 1.7.3**. The button only shows when the game has found your jar. Wait for the result screen.
3. **Check the result.** A good one says **Beta 1.7.3 imported** and **Textures found: yes | N sounds imported**. If asked, pick "Beta 1.7.3" and press **A** (**Use pack**).
4. **Listen.** Start a world. Beta's sounds and music are easy to tell from the built-in ones.

Things to know:
- A jar on its own gives textures only.
- Leave some free space on the card. The importer makes a temporary copy of the audio while it works.
- Your files are only read, never changed. The importer looks at the jar and the sound folders, nothing else, and sends nothing anywhere.
- Importing again with just the jar keeps the sounds and music you already have. The result screen then says **Your existing Beta sounds were kept.**
- Importing again keeps your old pack as `texturepacks/Beta-1.7.3-old-N`. Delete it on a PC to free space.
- A newer jar renamed to `b1.7.3.jar` is refused. It has to really be Beta 1.7.3.
- The older layout still works: `beta/b1.7.3.jar` with `beta/resources/` or `beta/assets/` next to it.

**Going back to the built-in sounds:** **Texture Packs** > **Sounds** tab > **Built-in sounds** > **A**. It switches right away and your Beta textures stay. You can't change sounds while inside a world.

Longer walkthrough: [Where are my Beta sounds?](beta_sounds_help.md)

### On Windows: the CavEX Asset Importer (Pack Helper)
A small desktop program. It is a separate download, not part of this zip.

1. Choose your jar. It finds the sounds itself in `%appdata%\.minecraft`, or you can point it at your `.minecraft` folder.
2. Choose your SD card.
3. Click **Import assets**.

It converts the files, checks the copy, names the pack "Beta 1.7.3" and sets it for your next start. A damaged, modded or 256x jar is refused, and nothing is installed.

### On Mac and Linux
There is no importer for Mac or Linux yet. Use the Wii route above; you only need a card reader.

### By hand
Unzip your jar into `apps/cavex-recrafted/texturepacks/beta-1.7.3/`, then set this in `apps/cavex-recrafted/config.json`:

    "paths": { "texturepack": "texturepacks/beta-1.7.3" }

You get no sounds this way unless you add them yourself.

### Where are my Beta sounds?
**They are not inside the jar.** The jar holds the textures. (Its `paulscode/sound` folder is sound-engine code, not recordings.)

The launcher keeps the sounds in your `.minecraft` folder, in `resources/` or in `assets/indexes/pre-1.6.json` plus `assets/objects/`. Where to find `.minecraft`:
- Windows: `%appdata%\.minecraft`
- Mac: `~/Library/Application Support/minecraft` (no dot)
- Linux: `~/.minecraft`

The sound files only show up after you have started Beta 1.7.3 once in the launcher, because that is when it downloads them. Copy them for yourself only. Don't upload or share them.

**Still hearing the old sounds?** One of two things:
- The result screen said "Sounds aren't inside the jar". The importer found no `resources` folder with files in it inside `beta/.minecraft/`. Check where you put it.
- You haven't picked the pack in the **Sounds** list yet.

**"N sounds were skipped: the Wii ran out of memory."** Your files are fine. Restart the game and import again, or use the Windows importer.

**On a phone with PojavLauncher:** its game-directory button opens your `.minecraft` folder. Copy that folder to the card at the path above. We have not tested this on a phone, so it may differ on yours. If the folder only has the jar, there are no sounds to get.

A few more facts:
- You pick packs on the **Texture Packs** screen. The change applies at once, sounds and music included.
- A pack can be incomplete. Anything it lacks falls back to the built-in Earth & Ash art and sound.
- The music and jukebox records have no built-in version. Without your Beta files they stay silent.
- Minecarts are silent with Beta sounds, because Beta 1.7.3 has no minecart sounds. Your Beta files cover the other 78 of the game's 80 sounds.
