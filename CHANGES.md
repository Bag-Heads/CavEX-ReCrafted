# Changes: CavEX: ReCrafted vs CavEX / fCavEX

Base: xtreme8000/CavEX, then yyy257/fCavEX, ByteBit, jilleb/fCavEX (fork point 7023e0e). Beta 1.7.3 parity first; additions never change the world's rules. Full history: `git log 7023e0e..HEAD`.

## 0.1.3 (2026-12-13)

Changes since 0.1.2.

### What's new
- **No more save pauses.** Autosave and statistics now save in the background.
- **Smoother split-screen portals.** Only the travelling player sees the loading screen; the other player keeps playing.
- **Player 2 can join from the other dimension** instead of seeing "Server busy".
- **Sort button** for your inventory and chests.
- **One-press crafting on Beta 1.7.3 servers** ("Can make now" works online).
- **Holiday looks without a re-import.** Beta packs imported on an older version get the holiday looks on their own.
- **All 15 dye colours have their own icons.**
- **Skins for each split-screen player,** with the hat layer shown.
- **Play from a USB stick** as well as an SD card.
- **Optional update check (off by default).** When turned on, the title screen can tell you a new version is out.

### Fixes
**Split-screen**
- Player 1's inventory is no longer wiped by a portal trip.
- Hits between the two players now do Beta's damage.
- Fixed a flicker at Nether portals and a double flash for the traveller.
- The camera follows the right world when the two players are in different dimensions.
- Overworld lighting stays uniform when one player is in the Nether and the other stays in the Overworld.
- Dimension travel keeps the day clock and weather synced between both players.
- A trip back to a world the game still holds no longer fails with "Cannot open the other dimension now".
- Mobs near Player 2 behave correctly; pushing and picking targets stay in each player's own world.

**Creative mode**
- Hostile mobs and wild/angry wolves no longer attack Creative players or disturb sleep in beds.
- The Creative menu now includes all Beta 1.7.3 wood, leaf, sapling, wool, dye, slab, tall grass, and coal variants; the non-Beta Iron Chest is no longer obtainable.

**Saves**
- Safer saving when many areas save at once, and after a power cut during a save.
- Less memory used by save files, so fewer save failures when memory runs low.

**Looks and menus**
- The held item draws in front of clouds, like Beta.
- Third-person players now hold swords, tools, rods, blocks, and flat items with Beta 1.7.3 poses.
- Minecarts with chests and furnaces now draw their cargo inside the cart.
- The Select World list is in Beta's order.
- Skins use Beta's hat-layer rule.

**Online**
- Multiplayer chat now sits compactly in the bottom-left corner, with a new **Options → Display → Show Chat** toggle.
- Server list pings no longer leak memory; server descriptions with colour codes read correctly.
- Leaving a server can no longer hang the game.

## 0.1.2 (2026-12-01)

Changes since 0.1.1.

### What's new
- **Statistics screen, like Beta.** Press Home, then pick Statistics, next to Achievements. Each split-screen player sees their own numbers.
- **Custom player skins.** They only change how you look on your own screen.
- **Split-screen Nether is on by default.** Two players can travel through a portal together.
- **New menus and screens** for the title, world list, crafting, chests, packs, connecting and errors.
- **Player 1 can change texture packs in split-screen** without leaving the world (Game menu > Options... > Game options > Texture packs...).
- **Settings for each player:** look speed, invert look, attack assist and button hints.
- **Holiday looks** for Halloween, Christmas, Holy Week and Easter. They come on by date and only change how things look.
- **New Earth & Ash art**, and more Isabella art for Easter and Holy Week.
- **Wii Menu channel (optional).** Start the game straight from the Wii Menu.
- **More like Beta:** full-size held maps, music discs in dungeon chests, the pumpkin view, live lava, water and fire, the portal swirl, the spinning spawner mob and Beta boats.
- **Player 2 can ride minecarts** in split-screen.
- **Split-screen sound** now plays sounds near either player.
- **Importer** reads your Beta jar and sounds, and keeps the sounds you already have when you import again.
- **GameCube controller** fixes: C-stick, stick drift and triggers.

### Fixes
**Saves and worlds**
- Statistics no longer pause the game at every autosave. They save every 5 minutes, and when you quit or change world.
- Fixed a save loop on a broken chunk. A broken chunk is set aside and rebuilt, like in Beta.
- Fewer save failures when memory runs low.
- Fixed item dupes from Nether deaths and portal trips.
- Dying in the Nether in split-screen no longer freezes both players.
- Power and Reset now save before shutting down.
- Deleting a big world no longer freezes the game.
- Picked-up items no longer come back after a reload.
- Fixed wrong light at the edge of unloaded chunks.

**Starting and upgrading**
- The game runs from USB as well as SD.
- Old settings no longer freeze the game on a black screen.
- Upgrading from 0.1.1 or 0.1.0 copies your saves safely, with live progress. A power cut during the copy loses nothing.

**Split-screen**
- Player 2 joins quickly, and never waits forever.
- Respawning waits until the view is ready.
- Home closes the open menu, like Esc in Beta. Press it again for the Game menu.
- Fixed duplicated or lost items for Player 2.

**Play and controls**
- Fixed the Monster Hunter, When Pigs Fly and On A Rail achievements.
- Fixed sleeping, falling sand, arrows, doors, riding and getting off.
- If a controller disconnects, you get a reconnect screen.
- The D-pad and the pointer now work together in lists.
- Connect errors use plain words.
- The fire overlay goes away in water.

**Online (Beta 1.7.3 servers)**
- Smoother boats and carts. Pistons and note blocks no longer disconnect you.
- After Creative, survival servers show hearts and use normal digging time.
- "Leave game" asks first.

**Memory**
- Fewer slowdowns and out-of-memory problems in long sessions.

Known issues: see `KNOWN_ISSUES.md`.

## Since the fork (0.1.0 and before)

Parity work (toward Beta 1.7.3)
- Redstone, pistons, repeaters, fluids, mob spawning, recipes and world generation checked against Beta with golden and oracle tests.
- Saves written closer to Beta's encoding; real Beta worlds load (furnaces, spawn-chunk tile entities).
- Block collision and selection boxes corrected toward Beta values (candidate; door UV golden still open).

Additions
- Beta 1.7.3 multiplayer client (protocol 14, offline mode) with pause-menu keep-alive.
- Local two-player split-screen.
- Wii Remote + Nunchuk, Classic and GameCube control schemes; menus, chat keyboard, controller-reconnect pause.
- Optional far-land (LOD) rendering beyond Beta's view distance.
- Watchdog and telemetry, halt-stop handling, performance work for the Broadway CPU (measured on real Wii).
- Creative mode (maintainer-sanctioned), tutorial world, texture-pack screen, new title screen and boot credits, Earth & Ash default art (CC0), optional Isabella II pack.
- Homebrew Channel name "CavEX: ReCrafted" by BagHeads.

---

# Older history (upstream)

## Changes between fCavEX 0.3.0\_f1 and CavEX 0.3.0

### Fixes
* Fixed the game randomly crashing or corrupting the player data when spawning an entity.
* Fixed the game crashing when crafting or breaking a chest.

### Additions
* Compile-time video settings (set in `source/graphics/gfx_settings.h`).
* The video settings allow disabling/enabling clouds, changing rsolution on PC, GUI scaling and setting liquids to fancy or fast.
* Fancy liquids are transparent, slightly lower than full blocks and animated.
* Fast liquids are opaque, non-animated and full block height, which makes them a lot less demanding on the GPU. Unlike fancy liquids, surfaces behind fast liquids are culled when the player isn't underwater.
* GUI scaling makes the game playable at very low resolutions like 320x200.
* After changing video settings, the game must be recompiled to recognize them.
* The player now has up to 160 health, with one heart being 16 health points.
* In the original game, the player has up to 20 health, so loading a save from it will start the game with only one heart. This can be fixed by eating some food or editing the health value in `level.dat`. This will no longer be necessary when fCavEX gets its own world generator.
* Health can be lost by falling, drowning, eating raw food or swimming in lava.
* Health can be gained back by eating food.
* The player dies when reaching 0 health, dropping all items and instantly respawning on the world's original spawn point with half max health.
* An oxygen bar is displayed when underwater.
* The player starts drowning when the oxygen bar is fully depleted.
* The oxygen bar is instantly restored when surfacing above water.
* Iron chests, which have double the capacity of wooden chests.
* Iron chests are crafted like wooden chests, but with iron ingots instead of planks.
* Aside from the double capacity, iron chests act like wooden chests.
* Signs can now be crafted and placed.
* Signs can be viewed and edited by right-clicking them. Sign text is only visible in the editing GUI.
* While editing a sign, press up/down to edit the current character and press left/right to move the cursor.
* There can be up to 256 signs placed in a world.
* For now, signs do not require a supporting block.
* Sign text is saved in a binary file called `signs.dat` in the world's save directory. This is an incompatible save format - sign texts in saves from the original game cannot be read by fCavEX.
* Already placed signs need to be broken and placed again to keep their text.
* "2D tree" blocks obtainable only by inventory editing, meant as a WIP alternative to 3D trees which uses less vertices/quads.
* 2D trees use a vertically stretched sapling texture, can exist in 2 heights, can be sheared for leaves and chopped for logs and saplings.

### Changes
* Leaves are now rendered differently, which uses less vertices/quads, improving performance on low-end GPUs.
* Item entities are now rendered as 2D billboarded sprites, which uses less vertices/quads (3D item entities may come back in future releases).
* Item durability values are now only 8-bit, which is not enough for high durability tools and slightly breaks save compatibility, but tools in fCavEX are unbreakable.
* Workbenches, furnaces and chests now have textured GUIs.
*	Chests can store items.
* Chests save their items in a binary file called `chests.dat` in the world's save directory. This is an incompatible save format - chest contents in saves from the original game cannot be read by fCavEX.
* Already placed chests need to be broken and placed again to store items.
* There can be up to 256 chests and/or iron chests placed in a world.
* Chests no longer form double chests.
* Chests can be always placed next to other chests.
* Chests drop their contents when destroyed.
* Furnaces now require fuel.
* Furnaces are fueled by right-clicking them while holding a fuel item.
* Furnaces can have up to 15 fuel units in them.
* Smelting is instant and drains 1 fuel unit per item.
* Furnaces now have the same texture on all sides, as metadata is used for storing their fuel value.
* Furnaces can only be opened when fueled.
* Furnaces can not store items.
* Furnaces keep their fuel when broken and replaced.
* Trapdoors, wooden doors and iron doors can now be placed, opened and closed.
* Double doors do not work yet.
* Trapdoors and doors do not require a supporting block.
* Door halves can be broken separately, with only the bottom half dropping the door item.
* Opening or closing a door half also opens or closes the half placed above and the half placed below, allowing for 3 block tall doors. This only works with door halves of the same type (wooden or iron).
* Iron doors are opened and closed by hand, as there is no redstone/automation for now.
* 9 iron ingots/gold ingots/diamonds now craft only 1 block as opposed to 4.
* Apples, golden apples, bread, mushroom stew, cooked porkchops and cooked fish can now be eaten to restore health.
* Food can not be eaten when the player is at full health.
* Raw porkchops and raw fish hurt the player when eaten.
* The default `config.json` file is now meant for the PC - when building for the Wii, replace it with `config_wii.json`.

### Removals
* 3D item rendering (may come back in future releases).
* Tool durability.

