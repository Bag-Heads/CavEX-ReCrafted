/* SPDX-License-Identifier: GPL-2.0-only */
/* CavEX build helper, NOT part of upstream wiipax: force-included (-include)
 * into the host client on Windows only. MinGW open() defaults to TEXT mode,
 * which mangles the ELF bytes wiipax reads/writes; upstream passes plain
 * O_RDONLY / O_WRONLY. Re-define both to add O_BINARY. See PATCHES.md. */
#ifndef CAVEX_WIIPAX_WIN32_BINARY_OPEN_H
#define CAVEX_WIIPAX_WIN32_BINARY_OPEN_H
#include <fcntl.h>
#if defined(_WIN32) && defined(O_BINARY)
#undef O_RDONLY
#define O_RDONLY (_O_RDONLY | O_BINARY)
#undef O_WRONLY
#define O_WRONLY (_O_WRONLY | O_BINARY)
#endif
#endif
