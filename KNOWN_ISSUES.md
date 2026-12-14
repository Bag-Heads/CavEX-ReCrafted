# Known issues

Maintainer-signed list (0.1.3, 2026-12-13). Nothing here is a crash, hang, save loss or server kick.

## Issues
1. **A stopped Beta import leaves a hidden folder.** If the Wii loses power or is reset during "Import Beta 1.7.3", a hidden `texturepacks/.beta-import-tmp` folder stays on the card; your existing pack is not changed and the game starts normally (delete the folder on a PC). Repro: cut power partway through an import. Target: 0.1.4.
2. **Power cut during the exact install step of an optional update (Homebrew Channel only).** If power is lost during the brief file swap while installing an update from the optional update check (off by default), Homebrew Channel users may need to rename `boot.dol.bak` (or `boot.dol.prev`) back to `boot.dol` on a PC; Wii Channel forwarder users recover automatically, and worlds are never affected. Repro: cut power during the final install step of an update. Target: documented Wii FAT32/libfat minimum window (no atomic overwrite-rename on FAT32).
3. **About 9 seconds on the pack screen after a sound import.** Opening the texture pack screen right after importing Beta sounds pauses briefly while scanning the imported sound pack. Repro: import Beta sounds, then open the pack screen. Target: 0.1.4.
4. **The first custom backdrop takes about 36 seconds**, and the loading screen may show dirt for a moment while the backdrop renders. Repro: make a custom backdrop for the first time, then enter a world. Target: 0.1.4.

## Notes (not issues)
- Sign colour codes on online servers show as plain text. Planned for a later release.
- The Asset Importer is Windows only for now. A Mac/Linux importer comes later.
- Far view is off by default in split-screen, to keep two players fast.
- Beta 1.7.3 has no minecart rolling or riding sounds, so the 2 minecart sound keys stay silent. Your Beta files fill the other 78 sound keys.
