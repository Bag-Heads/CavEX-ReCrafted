# Local patches to the vendored OSC nandloader

Upstream: see `UPSTREAM.txt` (OpenShopChannel/nandloader @ 944ddc7f6c2204e8efd04de74a016355eaa5c25b, GPL-2.0).

## 0001 - remove the prebuilt HBC stub copy to 0x80001800

File: `source/main.c`.

```diff
-#include "stub_bin.h"
 #include "isfs.h"
@@ int main() {
-  // Stub from the homebrew channel
-  memcpy((u32 *) 0x80001800, stub_bin, stub_bin_size);
-  DCFlushRange((u32 *) 0x80001800, stub_bin_size);
+  /* CavEX patch 0001: the prebuilt HBC stub copy to 0x80001800 was
+     removed (no data/stub.bin). See channel/nandloader/PATCHES.md. */
```

`data/stub.bin` is not vendored, so the Makefile's `DATA := data` finds no files and
links no blob.

**Reason:** `data/stub.bin` is a prebuilt binary (the Homebrew Channel's
"return to HBC" reload stub). We do not have its exact source revision or build
recipe, so we cannot rebuild it from source or show what it contains. A GPL
release (and our own provenance rule) needs the corresponding source for every
binary we ship, so the blob is dropped instead of shipped.

**Effect:** nothing is written at 0x80001800, so libogc's `exit()` path in the
launched game finds no `STUBHAXX` stub there and falls back to
`SYS_ResetSystem(SYS_RETURNTOMENU)`: quitting the game returns to the Wii Menu
instead of the Homebrew Channel. [UNVERIFIED on hardware; whatever the Wii Menu
leaves at 0x80001800 is not controlled by us.]

The patch still builds with the upstream flags (`-Wall -Werror`).

## 0002 - no SD/USB access in the nandloader (drop init_fat)

File: `source/main.c`. Removed the `sd_slot` / `usb` `DISC_INTERFACE` globals,
the whole `init_fat()` function (USB + SD startup, `fatMountSimple("fat", ...)`,
the "No SD Card or USB is inserted" message with `sleep(5)`), and its call after
`ISFS_Initialize()`. Comments mark both places.

**Reason:** the forwarder (content 2) owns SD and USB. Upstream mounted them
here and jumped to content 2 without unmounting or shutting them down, so the
forwarder opened `/dev/sdio/slot0` and USB a second time while our handles were
still held; and with no device ready at its single check, upstream stalled 5 s
before content 2 even started. Now no device handle is held across the jump.

**Effect:** the `state.txt` branch (OSC "launch an app by path" installs) can no
longer open its file, because nothing is mounted; it prints its error and
returns. This channel never writes `state.txt`, so content 2 is always loaded.
wiisd is no longer linked into the nandloader (no `__sd0_functions`).

## 0003 - reset VI and keep successful launches black

File: `source/main.c`. Write zero to VI DCR (`*(vu16*)0xCC002002 = 0`)
before `VIDEO_Init`, then configure video with black enabled. Allocate and
attach the console framebuffer and un-black only in `show_error`, called by
the two existing error messages. The success path creates no framebuffer.

**Reason:** avoid inherited Wii Menu video state and old pixels in the
nandloader console during launch. Error messages retain their five-second
dwell. Status: fix candidate, hardware-unconfirmed.

## Build-time adaptation (not a source patch)

Upstream `LDFLAGS` use `-specs=newrvl.spec`, which devkitPPC 15.2.0 no longer
ships (`-mrvl` already selects `rvl.ld`). `channel/Makefile` passes the same
LDFLAGS minus that spec on the make command line (keeping
`-Wl,--section-start,.init=0x81330000`) and `LIBOGC_LIB=<libogc sidecar
stage-lib>`, then runs `tools/check_sd0_dma_buffer.sh` on `nandloader.elf` if wiisd is
linked at all (after patch 0002 it should not be; the build then says so).
