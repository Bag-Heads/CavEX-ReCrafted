<p align="center">
  <img src="screenshots/banner-013.png" alt="CavEX: ReCrafted" width="100%">
</p>

# Start CavEX: ReCrafted from the Wii Menu

Want the game on your Wii Menu, next to the Mii Channel? This optional channel does that. Click the tile, press **Start**, and you are in the game. No Homebrew Channel stop on the way.

It is a shortcut only. The game itself still lives on your SD card or USB drive.

## Before you start

**This changes your Wii's system memory. Please read these three lines.**

- **Wii only.** Do not install it on a Wii U (vWii). It is untested there.
- **Have Priiloader installed and a BootMii NAND backup you have tested.** If the Wii Menu ever fails to start, these get you back in.
- **Not sure what those are?** Then skip the channel and keep using the Homebrew Channel. You miss nothing in the game.

## What you need

- **CavEX: ReCrafted 0.1.3 or newer**, already working from the Homebrew Channel. ([How to install the game](release-install.md))
- **YAWM ModMii Edition** on your SD card. It is the only installer we support.
- **The channel file**, `CavEX-ReCrafted-channel.wad`, from the [Wii Menu channel release](../../../releases/tag/channel-v1.0). It is a separate download from the game.

## Had an older CavEX channel? Remove it first

If you tried one of our test channels before, erase it so you don't end up with two tiles.

1. On the Wii Menu, click the round **Wii** button in the bottom-left corner.
2. Choose **Data Management**, then **Channels**, then **Wii**.
3. Click each **CavEX** entry, choose **Erase**, then **Yes**.

Also delete any old CavEX `.wad` files from your SD card, so you can't pick the wrong one later.

## Install

1. On your computer, make a folder called `wad` at the top of your SD card.
2. Copy `CavEX-ReCrafted-channel.wad` into it. It should be the only CavEX file in there.
3. Put the card in the Wii and start **YAWM ModMii Edition** from the Homebrew Channel.
4. Pick your SD card when it asks where to look. It opens the `wad` folder.
5. Highlight **`CavEX-ReCrafted-channel.wad`**. Check the name, letter for letter.
6. Press **A**, choose **Install WAD**, and press **A** again.
7. Wait until it says it finished with no errors.
8. Press **HOME** to leave, and go back to the Wii Menu.

You should now see one **CavEX: ReCrafted** tile.

## Check it worked

1. Click the tile. You should hear a gentle tune that keeps playing for as long as you stay on that screen.
2. Press **Start**. The game's main menu should appear in a few seconds.
3. Choose **Quit game**. You land back on the Wii Menu.

If you see a number like `-1017` or `-2011` during the install, stop and do not retry over and over. Write the number down and open an issue on GitHub.

## Good to know

- **Leave the game where it is.** The channel looks for `apps/cavex-recrafted/boot.dol` on the SD card first, then on a USB drive.
- **Using USB?** Plug the drive into the port nearest the edge of the Wii. A drive that needs to spin up can take a few seconds.
- **Updating the game does not touch the channel.** Update the game the usual way; the same channel keeps working.
- **Your worlds and settings are the same** whichever way you start the game.

## If you see a message instead of the game

The channel tells you what it found on the SD card and the USB drive, and what to fix. The usual causes:

- **No card or drive in the Wii.** Put it in. The channel notices and tries again by itself.
- **The game is in the wrong folder.** It must be `apps/cavex-recrafted/`, at the top of the card. Unzip the game download straight onto the card, not into another folder.
- **The card is not FAT32.** Format it as FAT32 and copy the game again.

**The Wii Remote does not work on this message screen.** Do nothing and it returns to the Wii Menu after a few seconds, or press **RESET** on the console to leave right away.

## Remove the channel

On the Wii: **Wii button > Data Management > Channels > Wii**, select **CavEX: ReCrafted**, then **Erase**.

Or in YAWM ModMii Edition: highlight the same file, press **A**, choose **Uninstall WAD**.

Removing the channel does not remove the game, your worlds or your settings.

## If the Wii Menu will not start after installing

This has not happened in our tests, but here is the way back. Hold **RESET** while you turn the Wii on to open Priiloader. Start the Homebrew Channel from there, open YAWM ModMii Edition, and uninstall the channel.
