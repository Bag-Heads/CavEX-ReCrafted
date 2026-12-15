# SPDX-License-Identifier: GPL-3.0-or-later
#
# CavEX: ReCrafted Wii Menu forwarder (channel content 2).
#
# Normally driven by channel/Makefile (`make -C channel forwarder`).
# Link with LIBOGC_LIB=<libogc sidecar stage-lib> on the command line
# (channel/Makefile passes it). The forwarder never starts WPAD, so the
# sidecar's bigger KERNEL_HEAP is not what matters here; its patch 0005
# (64-byte aligned __sd0_functions) is what the post-link sd0 DMA gate needs.
#
# The chainload code is reused from the stage server through VPATH and
# include paths ONLY (never copied or edited):
#   tools/wii_stage_server/source/dol_runprep.c, dol_launch.c,
#   dol_loader_stub.S (+ dol_runprep.h, dol_launch.h)
#---------------------------------------------------------------------------------
.SUFFIXES:

ifeq ($(strip $(DEVKITPPC)),)
$(error "DEVKITPPC is required: make DEVKITPRO=<devkitPro dir> DEVKITPPC=<devkitPro dir>/devkitPPC")
endif

include $(DEVKITPPC)/wii_rules

FWD_DIR    := $(abspath $(dir $(firstword $(MAKEFILE_LIST))))
REPO_ROOT  := $(abspath $(FWD_DIR)/../..)
FWD_SRC    := $(FWD_DIR)/source
STAGE_SRC  := $(REPO_ROOT)/tools/wii_stage_server/source
OUT_DIR    ?= $(REPO_ROOT)/channel/build
OBJ_DIR    ?= $(OUT_DIR)/forwarder-obj
TARGET     := forwarder

# Build ID: CVXFWD_<git short sha of this clone's HEAD>.
FWD_SHA    ?= $(shell git -C "$(REPO_ROOT)" rev-parse --short HEAD)
ifeq ($(strip $(FWD_SHA)),)
$(error "could not read the git short sha of $(REPO_ROOT)")
endif
BUILD_ID   := CVXFWD_$(FWD_SHA)

# LIBOGC_LIB must come from the make command line; otherwise wii_rules silently
# selects the stock libogc, which the sd0 gate refuses.
ifneq ($(origin LIBOGC_LIB),command line)
$(error "LIBOGC_LIB is required on the make command line: LIBOGC_LIB=<libogc sidecar stage-lib>")
endif

ifeq ($(FWD_INNER),)
#---------------------------------------------------------------------------------
# outer pass: make the object dir, then re-run this Makefile inside it
#---------------------------------------------------------------------------------
.PHONY: all clean
all:
	@mkdir -p "$(OBJ_DIR)" "$(OBJ_DIR)/tmp"
	@$(MAKE) --no-print-directory -C "$(OBJ_DIR)" -f "$(FWD_DIR)/Makefile" \
		FWD_INNER=1 OUT_DIR="$(OUT_DIR)" OBJ_DIR="$(OBJ_DIR)" FWD_SHA="$(FWD_SHA)"

clean:
	@rm -rf "$(OBJ_DIR)" "$(OUT_DIR)/$(TARGET).elf" "$(OUT_DIR)/$(TARGET).dol" \
		"$(OUT_DIR)/$(TARGET).elf.map"

else
#---------------------------------------------------------------------------------
# inner pass (cwd = OBJ_DIR)
#---------------------------------------------------------------------------------
# devkitPPC gcc on Windows can pick C:\Windows as its temp dir and fail
# mid-link without an error (devkitppc-build-gates section 1).
export TMP    := $(OBJ_DIR)/tmp
export TEMP   := $(OBJ_DIR)/tmp
export TMPDIR := $(OBJ_DIR)/tmp

VPATH   := $(FWD_SRC) $(STAGE_SRC)
DEPSDIR := $(OBJ_DIR)

FWD_CFILES   := main.c fwd_device.c fwd_argv.c
STAGE_CFILES := dol_runprep.c dol_launch.c
SFILES       := dol_loader_stub.S
OFILES       := $(FWD_CFILES:.c=.o) $(STAGE_CFILES:.c=.o) $(SFILES:.S=.o)

INCLUDE  := -I$(FWD_SRC) -I$(STAGE_SRC) -I$(LIBOGC_INC)
LIBPATHS := -L$(LIBOGC_LIB)
LIBS     := -lfat -logc

# Same source -> same bytes from any folder (devkitppc-build-gates section 2).
PREFIX_MAP := -ffile-prefix-map=$(REPO_ROOT)=. -fmacro-prefix-map=$(REPO_ROOT)=. \
              -fdebug-prefix-map=$(REPO_ROOT)=.

CFLAGS   := -g -O2 -Wall -Werror $(MACHDEP) $(INCLUDE) $(PREFIX_MAP)
ASFLAGS  := -g $(MACHDEP) $(INCLUDE)
LDFLAGS   = -g $(MACHDEP) -Wl,-Map,$(notdir $@).map
LD       := $(CC)

.DEFAULT_GOAL := all

# Our own files also build with -Wextra.
$(FWD_CFILES:.c=.o): CFLAGS += -Wextra
main.o: CFLAGS += -DCVX_FWD_BUILD_ID=\"$(BUILD_ID)\"

# Rebuild main.o whenever the build ID changes (a commit does not bump mtimes).
BUILD_ID_STAMP := $(OBJ_DIR)/build_id.stamp
$(shell [ "`cat '$(BUILD_ID_STAMP)' 2>/dev/null`" = "$(BUILD_ID)" ] || \
	printf '%s' '$(BUILD_ID)' > '$(BUILD_ID_STAMP)')
main.o: $(BUILD_ID_STAMP)

.PHONY: all
all: $(OUT_DIR)/$(TARGET).dol

$(OUT_DIR)/$(TARGET).dol: $(OUT_DIR)/$(TARGET).elf
	@echo "TLS check ... $(notdir $<)"
	@tls_out=$$("$(DEVKITPPC)/bin/powerpc-eabi-readelf" -S -s "$<") || { \
		echo "TLS check: FAIL (readelf failed on $(notdir $<))" >&2; exit 1; }; \
	if printf '%s\n' "$$tls_out" | grep -E '\.tdata|\.tbss|[[:space:]]TLS[[:space:]]' ; then \
		echo "TLS check: FAIL (thread-local storage in $(notdir $<))" >&2; exit 1; fi
	@echo "sd0 DMA gate ... $(notdir $<)"
	@sh "$(REPO_ROOT)/tools/check_sd0_dma_buffer.sh" "$<" "$(DEVKITPPC)/bin/powerpc-eabi-nm" || { \
		elf2dol $< $(OUT_DIR)/$(TARGET)-REFUSED-sd0dma.dol; rm -f $@; \
		echo "sd0 gate refused: output renamed $(TARGET)-REFUSED-sd0dma.dol" >&2; exit 9; }
	$(SILENTMSG) output ... $(notdir $@)
	$(SILENTCMD)elf2dol $< $@

$(OUT_DIR)/$(TARGET).elf: $(OFILES)
	$(SILENTMSG) linking ... $(notdir $@)
	$(SILENTCMD)$(LD) $(OFILES) $(LDFLAGS) $(LIBPATHS) $(LIBS) -o $@

-include $(OFILES:.o=.d)

endif
