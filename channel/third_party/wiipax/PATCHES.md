# Local changes to the vendored wiipax

Upstream: see `UPSTREAM.txt` (fail0verflow/hbc @ 13305cfbe5db47eebc5e62aeed14f7adfbb83a5a, GPL-2.0).

No source file is modified. Two layout differences and two build-time settings:

1. **`client/stub_*.c` are not vendored.** Upstream they are git symlinks to
   `../stub/stub_*.c`, which the stub Makefile generates with `xxd -i` from the
   freshly built stub ELFs. On Windows (core.symlinks=false) the symlinks check
   out as 18-byte text files holding the link path, which do not compile.
   `channel/Makefile` builds the stubs from source (`make -C stub release`) in a
   scratch copy under `channel/build/wiipax/` and copies the generated
   `stub/stub_*.c` into `client/` there. So no prebuilt stub blob is used.
2. **`COPYING`, `common.mk`, `broadway.mk`** are the hbc repo-root files that
   wiipax's Makefiles include as `../../common.mk` and `../../broadway.mk`. The
   scratch copy places them two levels up so the includes resolve unchanged.
3. **Windows host build (client only), passed on the make command line by
   `channel/Makefile`:**
   - the host gcc is MinGW (ucrt64); `open()` there defaults to TEXT mode, which
     corrupts the ELF bytes wiipax reads and writes ("Could not read from file:
     No error" on the first try). MinGW `binmode.o` did NOT fix it under UCRT.
     The client is compiled with `-include win32_binary_open.h` (our own
     helper file in this folder, not upstream), which re-defines `O_RDONLY` /
     `O_WRONLY` to add `O_BINARY` on `_WIN32` only. No upstream file is edited.
   - `common.h` selects byte order with `#if BYTE_ORDER == BIG_ENDIAN`; MinGW's
     headers define neither macro, so both would read as 0 and pick the
     big-endian path on an x86 host. The client is compiled with
     `-DBYTE_ORDER=1234 -DBIG_ENDIAN=4321 -DLITTLE_ENDIAN=1234`.
4. The OSC README says `wiipax -c dkppcchannel`; wiipax's `main.c` only accepts
   `-s <stub>`, so the build uses `-s dkppcchannel`.
