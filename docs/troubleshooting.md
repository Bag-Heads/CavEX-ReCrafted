# Troubleshooting

Short fixes for the problems players meet most. Install steps are in the [install guide](release-install.md); updating is in the [README](../README.md#updating-from-an-older-version).

- [The game does not start](#the-game-does-not-start)
- [The first start after an update is slow](#the-first-start-after-an-update-is-slow)
- [Two entries in the Homebrew Channel](#two-entries-in-the-homebrew-channel)
- [A world is missing after an update](#a-world-is-missing-after-an-update)
- [The controller does nothing](#the-controller-does-nothing)
- [The pointer is gone](#the-pointer-is-gone)
- [No sounds or no music](#no-sounds-or-no-music)
- [The card is full or a save failed](#the-card-is-full-or-a-save-failed)
- [Short pauses while playing](#short-pauses-while-playing)
- [I can't join a server](#i-cant-join-a-server)
- [Still stuck?](#still-stuck)

## The game does not start

**A text screen says "Cannot access installation on ..."**
The game cannot find its folder. Check on a PC that the card or stick has `apps/cavex-recrafted/boot.dol`, `apps/cavex-recrafted/config_wii.json` and the `apps/cavex-recrafted/assets/` folder. A common mistake is one folder too many, like `apps/apps/cavex-recrafted/` or `apps/CavEX-ReCrafted-0.1.3/apps/...`. On that screen **A** tries again and **B** or **Home** goes back to the Homebrew Channel.

**A text screen says "Cannot access USB drive (usb:/)"**
The game was started from USB and cannot read the stick. Press **A** to try again. If it keeps failing, check the stick on a PC (it must be FAT32) or use an SD card.

**It goes back to the Homebrew Channel, or the screen stays black**
1. Copy the zip's `apps` folder onto the card again and let it merge. This puts back any game file that is missing or damaged; your worlds and settings are not in the zip, so they stay.
2. If it still fails, your settings file may be damaged. On a PC, rename `apps/cavex-recrafted/config.json` to `config-old.json`. The game then starts with the default settings from `config_wii.json`. Never delete `config_wii.json`.

**"Unavailable data paths reset. Choose packs again in Options."**
A pack your settings pointed at is gone (for example it was on the other device). The game went back to the built-in pack. Pick your pack again in **Texture Packs**.

## The first start after an update is slow

Coming from 0.1.1 or 0.1.0, the first start shows **Updating ReCrafted** and copies your old worlds, settings and packs into the new folder. This takes a few minutes and happens once. If the power goes out, nothing of yours is lost; start the game again.

## Two entries in the Homebrew Channel

The old install is still on the card. When you have checked your worlds in the new version, delete the old `apps/CavEX/` folder on a PC, but only if it was your ReCrafted install. A separate upstream CavEX install is a different game; keep it. Steps: [Updating from an older version](../README.md#updating-from-an-older-version).

## A world is missing after an update

- A **Worlds not moved** card on the title screen names the folder where the world still is. The game only copies worlds it can identify as its own. Copy the world's folder by hand into `apps/cavex-recrafted/saves/`.
- A world that existed in two places shows up twice, the second time as "<name> (other copy)". Open both and keep the one you want.
- If the card was full, the world is copied on a later start once there is room.
- Your old files are never changed. They are still in the old folder and in your backup.

## The controller does nothing

- **"Attach Nunchuk or Classic":** a Wii Remote on its own is not enough to play. Plug in a Nunchuk or a Classic Controller, or use a GameCube controller.
- **"Controller disconnected":** press **1 and 2** together on the Wii Remote (or plug the GameCube controller back in). When the card says "Release buttons and centre the stick.", let go of everything, then choose **Resume**. A button that is still held does not resume the game.
- **"Battery low":** change the batteries soon.
- NES/SNES Classic Mini, uDraw, DJ Hero and Taiko controllers are not supported.

## The pointer is gone

- In the world, "Pointer out of view - Use stick" means the Wii Remote is not pointing at the screen. You can keep playing with the stick.
- In menus you never need the pointer: the D-pad or the stick moves the selection and **A** picks.

## No sounds or no music

- Check **Options**: the **Music** and **Sound** sliders.
- **No music at all:** the game comes with its own sound effects but no music. Music and jukebox records play only after you import your own Beta 1.7.3 sounds.
- **You imported Beta but hear the built-in sounds:** the sounds are not inside the jar. The result screen then says "Sounds aren't inside the jar." Copy the `resources/` folder as well and import again. Full steps: [Where are my Beta sounds?](release-install.md#where-are-my-beta-sounds)
- **"N sounds were skipped: the Wii ran out of memory. Your jar is fine."** Start the game fresh and import again.
- To choose which sounds are used: title screen > **Texture Packs** > **Sounds** tab. Sounds cannot be changed inside a world.
- Minecarts are silent with Beta sounds. Beta 1.7.3 has no minecart sounds.

## The card is full or a save failed

- **"Couldn't save part of the world"** (with **Try again** / **Quit anyway**) or a **"Save failed"** note: choose **Try again** first. If it keeps failing, the card may be full or failing. Quit, free some space on a PC and make a backup of `apps/cavex-recrafted/saves/`.
- **"The SD card is full." / "The USB drive is full."** when backing up a world, or **"Check the card has free space, then try again."** in the importer: free space on a PC. Good places to look: old `texturepacks/Beta-1.7.3-old-N` folders and hidden `texturepacks/.beta-import-tmp` folders.
- **"Delete the .beta-import-tmp folders on a PC. Nothing was changed."** Leftovers from imports that were cut off. Delete them on a PC and import again.

## Short pauses while playing

From 0.1.3 the game saves in the background, so the old autosave pauses are gone. Two pauses are left and listed in [`KNOWN_ISSUES.md`](../KNOWN_ISSUES.md): about 9 seconds on the pack screen right after a sound import, and about 36 seconds the first time a pack's title backdrop is made.

## I can't join a server

The game joins **Beta 1.7.3** servers that run in **offline mode** (`online-mode=false`). The error screen says what went wrong:

| The screen says | What to do |
|---|---|
| "The server did not answer. It may be off, or the address is wrong." | Check the address and that the server is running. |
| "Can't find that server address." | Check the spelling of the address. |
| "The server refused the connection." | The server is not accepting players on that address or port. Ask the server owner. |
| "The Wii couldn't connect to the network." | Check that the Wii's own Internet connection works. |
| "This server needs an online account login, which isn't supported." | The server runs in online mode. Only offline-mode servers work. |
| "This server's world is too big for the Wii." | That server cannot be joined from the Wii. |
| "The server closed the connection." / "The connection to the server was lost." | Choose **Try again**. |
| Any other text | That is the server's own message (for example a kick reason). |

- **Player name:** set it on the Multiplayer screen (**Player name**). Use letters, numbers and underscores, 1 to 16 characters.
- If you leave out the port, the game uses 25565.
- Mojang account login is not supported.

## Still stuck?

Open an issue on GitHub and say: the game version (for example 0.1.3), SD or USB, which controller, what you did, and the exact words on the screen. A photo of the screen helps. Please do not attach Mojang files (jars, sounds, textures).
