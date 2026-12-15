# SPDX-License-Identifier: GPL-3.0-or-later
#
# CavEX: ReCrafted Wii Menu channel - the two DOL parts.
#
#   make -C channel            -> build/forwarder.dol + build/nandloader.dol
#   make -C channel forwarder  -> build/forwarder.{elf,dol}  (content 2, our GPL-3.0 code)
#   make -C channel nandloader -> build/nandloader.dol        (content 1, OSC nandloader GPL-2.0
#                                                             + wiipax dkppcchannel stub)
#   make -C channel wiipax     -> build/wiipax/.../client/wiipax(.exe) (host tool)
#
# Required make variables (the build stops with an error if one is missing):
#   DEVKITPRO=<devkitPro install dir>       (DEVKITPPC defaults to $(DEVKITPRO)/devkitPPC)
#   LIBOGC_LIB=<libogc sidecar stage-lib>   (docs/wii_libogc_kernel_heap_sidecar.md,
#                                            tools/build_libogc_sidecar.sh)
# Optional: HOSTCC=<host C compiler for wiipax> (default gcc), XXD=<xxd> (default xxd).
#
# On Windows use MSYS2 make, e.g. from Git Bash:
#   PATH=/c/msys64/usr/bin:$PATH /c/msys64/usr/bin/make -C channel \
#     DEVKITPRO=/c/msys64/opt/devkitpro LIBOGC_LIB=<sidecar stage-lib> \
#     HOSTCC=/c/msys64/ucrt64/bin/gcc.exe XXD="<Git for Windows>/usr/bin/xxd.exe"
#
# Vendored trees (nandloader/, third_party/wiipax/) are never built in place:
# each build copies them into build/ first, so the vendored folders stay clean.
#---------------------------------------------------------------------------------

ifeq ($(strip $(DEVKITPRO)),)
$(error "DEVKITPRO is required: make DEVKITPRO=<devkitPro install dir>")
endif
DEVKITPPC ?= $(DEVKITPRO)/devkitPPC
export DEVKITPRO DEVKITPPC

CHANNEL_DIR := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))

# Both DOLs link the patched libogc sidecar stage-lib (its patch 0005 makes
# __sd0_functions 64-byte aligned, which tools/check_sd0_dma_buffer.sh
# requires; stock libogc aligns it to 32 only and the gate refuses that on
# purpose). No default and no silent stock fallback.
ifeq ($(strip $(LIBOGC_LIB)),)
$(error "LIBOGC_LIB is required: make LIBOGC_LIB=<libogc sidecar stage-lib> (see docs/wii_libogc_kernel_heap_sidecar.md)")
endif
ifeq ($(wildcard $(LIBOGC_LIB)/libogc.a),)
$(error "LIBOGC_LIB=$(LIBOGC_LIB) has no libogc.a")
endif
BUILD       := $(CHANNEL_DIR)/build
HOSTCC      ?= gcc
XXD         ?= xxd
ELF2DOL     ?= $(DEVKITPRO)/tools/bin/elf2dol
READELF     := $(DEVKITPPC)/bin/powerpc-eabi-readelf

# devkitPPC gcc temp trap on Windows (devkitppc-build-gates section 1).
export TMP    := $(BUILD)/tmp
export TEMP   := $(BUILD)/tmp
export TMPDIR := $(BUILD)/tmp

WIIPAX_ROOT := $(BUILD)/wiipax/hbc
WIIPAX_DIR  := $(WIIPAX_ROOT)/wiipax
WIIPAX_BIN  := $(WIIPAX_DIR)/client/wiipax

.PHONY: all forwarder nandloader wiipax clean
all: forwarder nandloader

$(BUILD)/tmp:
	@mkdir -p "$@"

#---------------------------------------------------------------------------------
# content 2: forwarder
#---------------------------------------------------------------------------------
FWD_OUT_DIR := $(BUILD)
# Explicit IOS58 builds retain their separate output; the source default is IOS58.
ifneq ($(strip $(FWD_IOS_RELOAD)),)
ifneq ($(strip $(FWD_IOS_RELOAD)),58)
$(error FWD_IOS_RELOAD must be 58)
endif
FWD_OUT_DIR := $(BUILD)/iosreload
FWD_TEST_FLAGS := CPPFLAGS="-DFWD_IOS_RELOAD=58"
endif

forwarder: | $(BUILD)/tmp
	@$(MAKE) --no-print-directory -C "$(CHANNEL_DIR)/forwarder" OUT_DIR="$(FWD_OUT_DIR)" \
		DEVKITPRO="$(DEVKITPRO)" DEVKITPPC="$(DEVKITPPC)" LIBOGC_LIB="$(LIBOGC_LIB)" \
		$(FWD_TEST_FLAGS)
ifneq ($(strip $(FWD_IOS_RELOAD)),)
	@cp "$(BUILD)/iosreload/forwarder.dol" "$(BUILD)/forwarder-iosreload.dol"
	@cp "$(BUILD)/iosreload/forwarder.elf" "$(BUILD)/forwarder-iosreload.elf"
endif

#---------------------------------------------------------------------------------
# host tool: wiipax (client) + its PPC stubs, all from source
#---------------------------------------------------------------------------------
# Windows host notes (third_party/wiipax/PATCHES.md):
#  - MinGW open() defaults to TEXT mode and wiipax opens ELFs with plain
#    O_RDONLY / O_WRONLY: win32_binary_open.h is force-included to add
#    O_BINARY (MinGW binmode.o was tried first and did NOT work under UCRT:
#    "Could not read from file: No error");
#  - MinGW defines no BYTE_ORDER / BIG_ENDIAN, which common.h needs.
WIIPAX_CFLAGS := -Wall -W -Os -g -DBYTE_ORDER=1234 -DBIG_ENDIAN=4321 -DLITTLE_ENDIAN=1234 \
                 -include $(CHANNEL_DIR)/third_party/wiipax/win32_binary_open.h

wiipax: | $(BUILD)/tmp
	@rm -rf "$(BUILD)/wiipax"
	@mkdir -p "$(WIIPAX_DIR)"
	@cp -r "$(CHANNEL_DIR)/third_party/wiipax/client" "$(CHANNEL_DIR)/third_party/wiipax/stub" \
		"$(CHANNEL_DIR)/third_party/wiipax/Makefile" "$(WIIPAX_DIR)/"
	@cp "$(CHANNEL_DIR)/third_party/wiipax/common.mk" "$(CHANNEL_DIR)/third_party/wiipax/broadway.mk" \
		"$(CHANNEL_DIR)/third_party/wiipax/COPYING" "$(WIIPAX_ROOT)/"
	@mkdir -p "$(BUILD)/hostbin"
	@printf '#!/bin/sh\nexec "%s" "$$@"\n' "$(XXD)" > "$(BUILD)/hostbin/xxd"
	@chmod +x "$(BUILD)/hostbin/xxd"
	@echo "wiipax: building PPC stubs from source"
	@PATH="$(BUILD)/hostbin:$$PATH" $(MAKE) --no-print-directory -C "$(WIIPAX_DIR)/stub" release \
		DEVKITPPC="$(DEVKITPPC)"
	@cp "$(WIIPAX_DIR)"/stub/stub_*.c "$(WIIPAX_DIR)/client/"
	@echo "wiipax: building host client with $(HOSTCC)"
	@PATH="$(dir $(HOSTCC)):$$PATH" $(MAKE) --no-print-directory -C "$(WIIPAX_DIR)/client" \
		CC="$(HOSTCC)" CFLAGS="$(WIIPAX_CFLAGS)"
	@test -f "$(WIIPAX_BIN)" || test -f "$(WIIPAX_BIN).exe"

#---------------------------------------------------------------------------------
# content 1: OSC nandloader -> wiipax dkppcchannel -> elf2dol
#---------------------------------------------------------------------------------
# Upstream LDFLAGS use -specs=newrvl.spec, which current devkitPPC no longer
# ships (-mrvl in MACHDEP already selects rvl.ld). Same flags otherwise,
# including .init at 0x81330000 (out of the way of content 2).
NL_MACHDEP := -g -DGEKKO -mrvl -mcpu=750 -meabi -mhard-float
NL_LDFLAGS := -g $(NL_MACHDEP) -Wl,-Map,nandloader.elf.map -Wl,--section-start,.init=0x81330000

nandloader: wiipax | $(BUILD)/tmp
	@rm -rf "$(BUILD)/nandloader"
	@mkdir -p "$(BUILD)/nandloader"
	@cp -r "$(CHANNEL_DIR)/nandloader/Makefile" "$(CHANNEL_DIR)/nandloader/source" "$(BUILD)/nandloader/"
	@$(MAKE) --no-print-directory -C "$(BUILD)/nandloader" \
		DEVKITPRO="$(DEVKITPRO)" DEVKITPPC="$(DEVKITPPC)" LDFLAGS="$(NL_LDFLAGS)" \
		LIBOGC_LIB="$(LIBOGC_LIB)"
	@# Patch 0002 removed the nandloader's own SD/USB use, so wiisd (and its
	@# __sd0_functions DMA buffer) should not be linked at all. If it is
	@# linked anyway, the sd0 gate must pass.
	@if "$(DEVKITPPC)/bin/powerpc-eabi-nm" "$(BUILD)/nandloader/nandloader.elf" | grep -q ' __sd0_functions$$'; then \
		sh "$(CHANNEL_DIR)/../tools/check_sd0_dma_buffer.sh" "$(BUILD)/nandloader/nandloader.elf" \
			"$(DEVKITPPC)/bin/powerpc-eabi-nm" || { echo "nandloader: sd0 gate refused" >&2; exit 9; }; \
	else echo "nandloader: wiisd not linked (no __sd0_functions); sd0 gate not applicable"; fi
	@echo "wiipax -s dkppcchannel nandloader.elf"
	@cd "$(BUILD)/nandloader" && "$(WIIPAX_BIN)" -s dkppcchannel nandloader.elf nandloader-pax.elf
	@"$(ELF2DOL)" "$(BUILD)/nandloader/nandloader-pax.elf" "$(BUILD)/nandloader.dol"
	@echo "output ... nandloader.dol"

clean:
	rm -rf "$(BUILD)"
