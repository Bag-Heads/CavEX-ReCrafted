# Known issues

Maintainer-signed list (0.1.2, 2026-11-30). Nothing here is a crash, hang, save loss or server kick. Fixes are planned for 0.1.3.

## Issues
1. **Statistics save hitch every 5 minutes.** One frame takes about 0.15-0.25 seconds while statistics are written. Repro: play any world for 5 minutes.
2. **Autosave pause.** Every 30 seconds autosave pauses world activity for about 0.35 seconds, up to 0.7 seconds; drawing continues. Worst at the first save after loading a world. Repro: play any world and watch each autosave.
3. **A stopped Beta import leaves a hidden folder.** If the Wii loses power or is reset during "Import Beta 1.7.3", a hidden `texturepacks/.beta-import-tmp` folder stays on the card. Your existing pack is not changed and the game starts normally. Delete the folder on a PC. Repro: cut power partway through an import.
4. **About 9 seconds on the pack screen after a sound import.** Repro: import Beta sounds, then open the pack screen.
5. **The first custom backdrop takes about 36 seconds**, and the loading screen may show dirt for a moment. Repro: make a backdrop for the first time, then enter a world.

## Notes (not issues)
- Sign colour codes on online servers show as plain text. Planned for a later release.
- The Asset Importer is Windows only for now. A Mac/Linux importer comes later.
- Far view is off in split-screen by design, to keep two players fast.
- Beta 1.7.3 has no minecart rolling or riding sounds, so the 2 minecart sound keys stay silent. Your Beta files fill the other 78 sound keys.
