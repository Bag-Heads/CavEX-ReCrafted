# What's new in 0.1.2, and how to use it

This page shows how each new feature works, with the exact buttons and menu names. The full list of changes and fixes is in [`CHANGES.md`](../CHANGES.md). Updating from an older version: see the [README](../README.md#updating-from-an-older-version).

Buttons are written for the Wii Remote + Nunchuk. Where this page says **Home**, press **Start** on a GameCube controller. Every screen shows its own buttons in the hint row at the bottom. All buttons for all three controllers are in the [controls sheet](controls_sheet.md).

- [Statistics screen](#statistics-screen)
- [Split-screen and the Nether](#split-screen-and-the-nether)
- [Custom player skins](#custom-player-skins)
- [Settings for each player](#settings-for-each-player)
- [Texture packs in split-screen](#texture-packs-in-split-screen)
- [Holiday looks](#holiday-looks)
- [Importing your Beta 1.7.3 textures and sounds](#importing-your-beta-173-textures-and-sounds)
- [Home closes the open menu](#home-closes-the-open-menu)
- [If a controller disconnects](#if-a-controller-disconnects)
- [Playing from a USB stick](#playing-from-a-usb-stick)
- [Smaller things you may notice](#smaller-things-you-may-notice)

## Statistics screen

[![Game menu with Achievements and Statistics](screenshots/game-menu.png)](screenshots/game-menu.png)

1. In a world, press **Home** to open the **Game menu**.
2. Pick **Statistics**. It is to the right of **Achievements**.
3. There are three tabs: **General**, **Blocks** and **Items**. Change tab with the Tab buttons in the hint row (Minus and Plus on the Wii Remote).
4. D-pad Up and Down turn the pages. On **Blocks** and **Items**, D-pad Left and Right pick a column and **A** sorts by it.
5. **Done** or **B** goes back to the Game menu. **Home** goes straight back to the game.

**In split-screen** each player opens the screen in their own half and sees their own numbers.

**Saving.** Statistics are saved every 5 minutes, when you travel to another world (for example through a portal) and when you **Save and quit**. The files are in `apps/cavex-recrafted/stats/`.

## Split-screen and the Nether

[![Two players in split-screen](screenshots/split-screen.png)](screenshots/split-screen.png)

- **Joining.** Turn on a second controller while Player 1 is in a world. It shows a **New controller** card with **Join P2**; press **A**. A **Joining as Player 2** card shows while the second view loads, and you can **Cancel**.
- **The switch.** **Options** has **Split-screen: ON/OFF**. When it is off, a second controller cannot join.
- **The Nether.** Nether travel in split-screen is on by default. Two players can travel through a portal together.
- **View distance** is shorter while two players are playing, and far land is off. This is by design.
- **Player 2 can ride minecarts.**
- **Sound** is heard from near either player.
- **Leaving.** Player 2 picks **Leave game** in their Game menu. Player 1 picks **Save and quit**.

## Custom player skins

A skin changes how your player looks on your Wii. Nothing is sent to a server: online, other players do not see your skin. In split-screen both local players see each other's skins.

**Add a skin**
1. Use a classic player skin picture: a **PNG, exactly 64 by 32 pixels**, no bigger than 64 KB. (Newer 64 by 64 skins do not work.)
2. On your PC, make a folder named `skins` inside `apps/cavex-recrafted/` on the SD card or USB stick, and copy the PNG into it: `apps/cavex-recrafted/skins/my_skin.png`.
3. Keep the file name short (under 64 characters). An underscore shows as a space in the game. The game lists the first 32 skins, sorted by name.

**Pick it**
1. Open **Options**, then **Skins...**.
2. Move to your skin. The picture shows a preview. Press **A** on **Use skin**. The first row, **Default**, goes back to the pack's own player look.
3. The full-screen Skins screen has **Player 1** and **Player 2** tabs (Minus and Plus), so one person can set both.
4. In split-screen, each player opens the Game menu > **Options...** > **Skins...** in their own half.

**If a skin does not work** it is marked **Can't use**, with the reason ("skins must be 64 by 32." or "Can't use this picture."), and you keep the default look. If the list is empty the screen says "Copy 64 by 32 PNG skins into the skins folder." Skins cannot be changed while you are on a server.

## Settings for each player

Each player has their own:

- **Look speed** (1 to 5)
- **Invert look** (ON/OFF)
- **Attack assist** (Off, Low, Normal)
- **Button hints**: the button help under the hotbar. **Always**, **First minutes** (shown for your first 3 minutes of play) or **Off**.

**Where**
- One player: **Options**, then **Controls...** for look speed, invert look and attack assist. **Button hints** is on the Options page itself.
- Split-screen: press **Home**, pick **Options...**. Your half shows **My options** with Look speed, Invert look, Button hints, **Controls...** and **Skins...**. Minus and Plus switch to **Game options** (music, sound, difficulty, view bobbing, texture packs, split-screen). Only Player 1 can change the Game options.

The settings are saved for Player 1 and for Player 2, and come back the next time you play.

## Texture packs in split-screen

Player 1 can change the texture pack without leaving the world:

1. Player 1 presses **Home**, picks **Options...**, switches to **Game options** with Minus or Plus, and picks **Texture packs...**.
2. Move to a pack and press **A** (**Use pack**). There is no separate Apply step.
3. Both halves show "Loading textures..." for a moment, then the whole game uses the new pack. Player 2 can keep playing while Player 1 chooses.

Only textures can be changed inside a world. Sounds are changed from the title screen: **Texture Packs**, then the **Sounds** tab.

## Holiday looks

On some dates the game dresses up by itself. It only changes how things look: the world, its rules and your save files stay exactly the same. There is nothing to switch on.

| Holiday | Dates | Some of what changes |
|---|---|---|
| Halloween | 24 October to 1 November | Some zombies, skeletons and zombie pigmen wear a pumpkin; harvest moon; a candle on the title logo |
| Christmas | all of December | Chests look like wrapped presents; fairy lights on leaves; wreath on doors; snowy title logo |
| Holy Week | Palm Sunday to Holy Saturday | A title logo for each day |
| Easter | Easter Sunday to the Sunday after | Basket chests, spring flowers, lamb and chick looks, sunrise title logo |

Each holiday also has its own splash lines on the title screen.

- **The date** comes from the Wii's clock. Set it in the Wii's own settings. The game reads the date when it starts.
- **Packs.** Earth & Ash and Isabella II include the holiday art.
- **Your Beta 1.7.3 pack** gets its holiday looks when you import it: the game makes them from your own files plus our decoration art. A Beta pack imported before 0.1.2 looks normal on every date until you import it once more (**Texture Packs** > **Import Beta 1.7.3**). With the Beta pack, a few things stay plain (bed, some plants) and the title logo is the built-in one.
- The mobs with pumpkins behave like any other mob: nothing extra drops and nothing in the game changes.

Art credits are in [`NOTICE`](../NOTICE).

## Importing your Beta 1.7.3 textures and sounds

No Mojang files come with the game. If you own Beta 1.7.3 you can bring its look and sound over on the Wii itself, without a PC program. The full guide is in the [install guide, section 6](release-install.md#6-your-own-beta-173-look-and-sound-optional).

1. From your own `.minecraft` folder copy only two things (about 50 MB), keeping the folders, into `apps/cavex-recrafted/beta/.minecraft/` on the card or stick:
   - `versions/b1.7.3/b1.7.3.jar` (the textures)
   - `resources/` (the sounds and music; old launcher), or `assets/indexes/pre-1.6.json` with `assets/objects/` (new launcher)
2. On the title screen open **Texture Packs** and choose **Import Beta 1.7.3...**. Wait for the result screen.
3. Read the result:
   - **Beta 1.7.3 imported** with "Textures found: yes | N sounds imported" is a full import.
   - "Sounds aren't inside the jar." means the game found the jar but no sound folder. Copy `resources/` as in step 1 and import again. See [Where are my Beta sounds?](release-install.md#where-are-my-beta-sounds)
   - "N sounds were skipped: the Wii ran out of memory. Your jar is fine." Start the game fresh and import again.
4. The pack is called **Beta 1.7.3** in the list.

**Importing again is safe.** If you import again with only the jar, the result says "Textures imported. Your existing Beta sounds were kept." Your previous pack is kept beside the new one as `texturepacks/Beta-1.7.3-old-1` (the number goes up each time); delete old ones on a PC to free space.

If the Wii loses power during an import, your pack is unchanged, but a hidden `texturepacks/.beta-import-tmp` folder is left on the card. Delete it on a PC.

## Home closes the open menu

When your inventory, a chest, a furnace, the crafting screen or a sign is open, **Home** closes it, like Esc in Beta. Press **Home** again to open the Game menu.

## If a controller disconnects

- **One player:** a card says **Controller disconnected** and "Game paused."
- **Split-screen:** the card shows in that player's half and says the other player can keep playing.
- **To come back:** press **1 and 2** together on the Wii Remote (or plug the GameCube controller back in). The card then says "Release buttons and centre the stick." Let go of everything, then choose **Resume**.
- **Another controller:** if one player's controller is gone, a different controller that is turned on shows **New controller** and **Play as P1** (or P2). Press **A** to take that seat.

## Playing from a USB stick

The game runs from a FAT32 USB stick the same way as from an SD card:

1. Copy the `apps` folder to the stick so you have `apps/cavex-recrafted/boot.dol`.
2. Start **CavEX: ReCrafted** from the stick in the Homebrew Channel.

Started from USB, the game keeps everything on the stick (worlds, settings, packs). Started from SD, it uses the SD card. Do not pull the stick out while the game is running.

## Smaller things you may notice

- Music discs can be found in dungeon chests.
- Wearing a pumpkin shows the pumpkin view, as in Beta.
- Power and Reset on the console save the game before it shuts down.
- "Leave game" on a server asks first.
- The Monster Hunter, When Pigs Fly and On A Rail achievements now unlock.

Everything else is listed in [`CHANGES.md`](../CHANGES.md); known issues are in [`KNOWN_ISSUES.md`](../KNOWN_ISSUES.md).
