# Where are my Beta sounds?

Beta 1.7.3 textures are in your client jar. Its sounds and music are separate:
the launcher keeps them in `.minecraft/resources`, or in
`.minecraft/assets/indexes/pre-1.6.json` and `.minecraft/assets/objects`.
`paulscode/sound` inside `client.jar` contains sound-engine **class files**,
not `.ogg` recordings. Extracting that folder will not supply sounds.

On a PC, `.minecraft` is `%appdata%\.minecraft` (Windows),
`~/Library/Application Support/minecraft` (Mac, no dot) or `~/.minecraft`
(Linux). The sound files appear after you start Beta 1.7.3 once in the launcher.
Copy them only for yourself; do not upload or share them.

## On a PC: Pack Helper

Open the [Pack Helper](pack_helper.md), choose your own Beta 1.7.3 jar (normally
`.minecraft/versions/b1.7.3/b1.7.3.jar`), choose the card, and import. The helper
finds sounds beside the jar, including the legacy assets store. You can also
point its sounds input at your `.minecraft` folder. On Windows it looks in
`%APPDATA%\.minecraft` by itself. A jar copied alone can supply textures only. No Mojang files are included in CavEX.

## On the Wii: import step by step

You only need two things from your `.minecraft` folder. Do not copy the whole
folder. It can be 1 to 2 GB and it holds your launcher account files. The two
things you need are about 50 MB together.

1. Find your `.minecraft` folder on the PC. On Windows press Win+R, type
   `%appdata%\.minecraft` and press Enter.
2. Make this folder on the card (SD or USB), inside the folder that holds
   `boot.dol`:
   `apps/cavex-recrafted/beta/.minecraft/`
   Keep the dot in `.minecraft`. Do not make `.minecraft/.minecraft`.
3. Copy the jar into it, keeping the folders:
   `versions/b1.7.3/b1.7.3.jar`
4. Copy the sounds folder into it:
   `resources/` (the whole folder, with `sound`, `newsound`, `music` and
   `streaming` inside).
   If you have no `resources` folder, copy `assets/indexes/pre-1.6.json` and the
   whole `assets/objects/` folder instead. Keep every file where it was.
5. The card now has these two paths:
   ```
   apps/cavex-recrafted/beta/.minecraft/versions/b1.7.3/b1.7.3.jar
   apps/cavex-recrafted/beta/.minecraft/resources/
   ```
6. Put the card in the Wii and start the game. On the title screen, open
   **Texture Packs**. The first card in the list is **Import Beta 1.7.3**. It
   only shows up when the game has found your jar.
7. Press it and wait. The screen counts the sounds as it converts them.
8. Read the result screen. A good result says **Beta 1.7.3 imported** and
   **Textures found: yes | N sounds imported**, where N is more than 0 (after a re-import with only the jar, N can be 0 and
   the screen says **Your existing Beta sounds were kept.** instead).
   It then says either that the Beta textures and sounds are now active, or to
   pick Beta 1.7.3 in the list and press **A** (**Use pack**; the message may call it "Apply Pack"). Do that if it asks.

Spare room: the import makes a temporary copy of the audio (about 50 MB)
while it works, then the new pack, and it keeps your old pack (see below).
Make sure the card has room for all of that.

**Check that it worked.** Start a world. You should hear Beta's own sounds and
the C418 music. Walk on grass and stone, and open a door. They sound different
from the built-in ones.

**Doing it again.** Importing again is safe. The old "Beta 1.7.3" pack is kept
as `texturepacks/Beta-1.7.3-old-N` (N is a number). The game tells you its
name on the result screen. Delete that folder by hand when you do not need it.
If you import again with only the jar, your existing Beta sounds, music and
records are kept and carried into the new pack. The result screen says so.

**Switching back to the built-in sounds.** On the title screen open
**Texture Packs**. Press the button at the top right until it says **Sounds**
(the screen title changes to **Sound Packs**). Pick **Built-in sounds**
and press **A** (**Use pack**). Textures and sounds are chosen separately, so your
Beta textures stay. The Sounds list is not available inside a world.

> **If you hear the old sounds**
> - The result said "Sounds aren't inside the jar". The importer did not find
>   your sounds. Check
>   step 4: the `resources` folder must be inside `beta/.minecraft/`, and it
>   must hold files. Start Beta 1.7.3 once in the launcher if you never did.
> - The result said "N sounds were skipped: the Wii ran out of memory". Quit
>   the game, start it again and import again.
> - You did not choose the pack. Open **Texture Packs**, press the
>   top-right button until it says **Sounds**, pick **Beta 1.7.3**, press
>   **A** (**Use pack**).
> - The jar alone has no sounds. Sounds never come from the jar.

Also accepted: `<home>/.minecraft/`, and the old `<home>/beta/b1.7.3.jar`
plus `<home>/beta/resources/` or `<home>/beta/assets/`. Old `bin/minecraft.jar`
inside a whole-folder copy is accepted only if it validates as Beta 1.7.3.
Renamed jars directly in `beta/` remain supported. Renaming a newer jar cannot
make it Beta; the importer refuses it.

Jar selection: exact `versions/b1.7.3/b1.7.3.jar` paths first, then
`b1.7.3.jar`, then `bin/minecraft.jar`. Ties prefer `beta/.minecraft`, then
`.minecraft`, then `beta`. Finally, validated renamed jars in `beta/` are
sorted by filename. A fallback listing over 256 entries is refused; use an
exact path instead. No full-card search occurs. For sounds, nonempty explicit
`beta/resources` wins; otherwise each whole-folder root above tries resources,
then assets. The first nonempty source wins; sources are not mixed.

Each legacy sound-directory listing is limited to 2048 entries (including
unrelated files and directory markers). Exceeding it fails with a reason;
use a clean copy of your sound folders or the PC Pack Helper.

Objects are streamed, checked against the index's SHA-1 and size, and copied
temporarily inside import staging before conversion. Allow spare card space
for that audio copy and the new pack. Scratch is removed before installation.
Corrupt/missing indexed sound objects or malformed indexes fail with a reason
and preserve the installed pack. Empty indexes allow textures-only imports.
Explicit limits: 4 MiB index, 8192 entries, JSON nesting 16, strings 255 bytes,
path depth 8, 64 MiB/object and 512 MiB total temporary audio. A limit refuses
the import rather than choosing a partial set.

The importer opens only the jar and sound locations described here. It does
not import accounts, worlds or launcher settings, contact a download server,
or send player data off the console. Original files are read only.

## On a phone: PojavLauncher

PojavLauncher's public docs describe a **game directory** button that opens
`.minecraft` in its file browser. Use that documented entry point to locate
your own folder. [PojavLauncher directory instructions](https://github.com/TeamPojavLauncher/teampojavlauncher.github.io/blob/main/markdown/wiki/faq/INSTALLATIONOFMODSRPWORLDS.md)

The CavEX destination is the Wii path above; retain `versions` and whichever
sound store exists. **Unverified on a phone:** exporting/copying the complete
folder to an SD/USB card, exact Android storage permissions, and whether a
given PojavLauncher build has cached the pre-1.6 sounds. These steps have not
been tested on a phone; file-manager and Android-version behavior varies.
The documented directory button does not establish that sound objects exist.
If your folder contains only the jar, sounds cannot be recovered from classes.
