# Contributing to CavEX: ReCrafted

Thanks for wanting to help. This page says what kind of help fits the project and how to send it.

## The short version
- **Bug reports and parity reports are welcome.** Use the issue forms.
- **Pull requests: please open an issue first** and wait for a reply, so nobody does work that cannot be merged.
- **Never add Mojang or Nintendo files** to an issue or a pull request: no jars, textures, sounds, decompiled code, ROMs or keys.

## What the project is
**Beta 1.7.3 for the Wii**: a fan-made homebrew game that follows Beta 1.7.3's rules, runs fast, and is fully playable with only Wii controllers. The order is fixed:

1. **Beta 1.7.3 parity first.** A missing or wrong Beta behaviour comes before any new feature.
2. **Additions come second**, are clearly documented in `CHANGES.md`, and never change the world's rules (world generation, block rules, recipes, redstone and tick timing, fluids, mob spawning).

## Reporting a bug
Use the **Bug report** form. The most useful reports say: the game version, SD or USB, which controller, the steps, what you expected, what happened, and the exact words on the screen. A photo or short video helps a lot. Check [`KNOWN_ISSUES.md`](KNOWN_ISSUES.md) and [`docs/troubleshooting.md`](docs/troubleshooting.md) first.

## Reporting a difference from Beta 1.7.3
Use the **Beta parity report** form. Say what Beta 1.7.3 does, what this game does, and how to see it (seed, place, steps). If you know where the behaviour lives in Beta, **name the class and method** (for example "`BlockRedstoneWire.updateAndPropagateCurrentStrength`"). **Do not paste decompiled code**; a name and a plain description are enough.

## Code changes
Open an issue first. If we agree on the change:

- **Cite the Beta behaviour** you are matching by class and method name in the commit message. Do not copy decompiled code into the repository; write the behaviour fresh in C.
- **Tests come with the change.** A fix shows a test that fails without it and passes with it. Changes to tick-timed mechanisms (redstone, pistons, furnaces, fluids) need a test that pins the exact timing before the code changes.
- **No silent shortcuts.** No stubs, caps or approximations without saying so in the change.
- **Performance changes need a measurement**, and must not change what the simulation does.
- **Keep it small.** One topic per pull request. Follow `.clang-format` and `.editorconfig`.
- **Do not import code wholesale from other forks.** Credit and licence must stay clear.
- Your contribution is licensed under GPLv3, like the project (see [`LICENSE`](LICENSE)).

## Building and testing
On a PC (tests):

    cmake --preset verify
    cmake --build --preset verify
    ctest --test-dir build-verify

For the Wii you need devkitPro devkitPPC and the patched libogc described in [`third_party/libogc-kernel-heap/README.md`](third_party/libogc-kernel-heap/README.md). See "Building from source" in the [README](README.md#building-from-source). Tool versions are listed in [`DEPENDENCIES.md`](DEPENDENCIES.md).

A PC build or an emulator cannot prove that something works on a real Wii. Changes to rendering, memory, saving, input or networking are tested on a real console by the maintainers before a release.

## Art and sound
Only original work, or work under a licence that allows it, with the source and licence written down (see [`NOTICE`](NOTICE) and [`ASSET_ATTRIBUTION.md`](ASSET_ATTRIBUTION.md)). Nothing traced, recoloured or derived from Mojang's art or sound.

## Be kind
Be patient and polite. This is a hobby project.

Release packaging rules (what the packager refuses, proof-shot overlay): [`docs/release-packaging.md`](docs/release-packaging.md).
