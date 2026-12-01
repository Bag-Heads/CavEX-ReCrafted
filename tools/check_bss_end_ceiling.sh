#!/bin/sh
# MEM1-HEADROOM item C -- post-link REFUSAL GATE on the static image size.
#
# Usage: check_bss_end_ceiling.sh <elf> <nm> <variant> <ceiling-file>
#
# WHY. Everything the .dol image occupies (text + data + bss, up to
# __bss_end) comes straight out of Arena1, and Arena1 is what split-screen
# Nether admission budgets against (client_admission.c cap_reserve_world:
# free - 4 MiB margin - held >= charged). Build #25 lost the guest-first
# crossing (no_mem1, 12-21 KB short) to +67,520 B of image growth since #19
# that no gate noticed (J/merge/MEM1-SPLIT-DIAG.md). This gate makes the next
# growth a build failure instead of a hardware surprise.
#
# THE CEILING lives in ONE place, the ceiling file: one line per Makefile
# variant (`legacy` = CW_TEST_PROFILES unset, `ship` = 0, `testprof` = 1),
#   <variant> <ceiling-hex> <measured-hex> <allowance-bytes> <source>
# The gate reads only <ceiling-hex>; the rest documents where it came from.
# Raising a ceiling is a reviewed edit of that file, never a side effect.
#
# Exit: 0 OK; 1 __bss_end above the ceiling; 2 cannot check (missing/unparsable
# nm, ELF, symbol, variant or ceiling) -- FAILS CLOSED like
# tools/check_sd0_dma_buffer.sh.
ELF="$1"; NM="$2"; VARIANT="$3"; CEIL_FILE="$4"
fail2() { echo "[bss-end] FAIL (cannot check): $*"; exit 2; }
[ -n "$ELF" ] && [ -f "$ELF" ] || fail2 "ELF not found: '$ELF'"
[ -n "$NM" ] || NM="${DEVKITPPC:+$DEVKITPPC/bin/}powerpc-eabi-nm"
[ -x "$NM" ] || command -v "$NM" >/dev/null 2>&1 || fail2 "nm not found: '$NM'"
[ -n "$VARIANT" ] || fail2 "no variant given"
[ -f "$CEIL_FILE" ] || fail2 "ceiling file not found: '$CEIL_FILE'"

LINES=$("$NM" "$ELF" | awk '$3 == "__bss_end" { print $1 }') || fail2 "nm failed on $ELF"
COUNT=$(printf '%s\n' "$LINES" | grep -c '^[0-9a-fA-F][0-9a-fA-F]*$')
[ "$COUNT" = "1" ] || fail2 "expected exactly one __bss_end in $ELF, found $COUNT"
BSS_END=$((0x$LINES))

ROW=$(awk -v v="$VARIANT" '$1 !~ /^#/ && $1 == v { print $2 }' "$CEIL_FILE")
ROWS=$(printf '%s\n' "$ROW" | grep -c '^0x[0-9a-fA-F][0-9a-fA-F]*$')
[ "$ROWS" = "1" ] || fail2 "expected exactly one 0x ceiling for variant '$VARIANT' in $CEIL_FILE, found $ROWS"
CEIL=$(($ROW))

if [ "$BSS_END" -gt "$CEIL" ]; then
  echo "[bss-end] FAIL: __bss_end 0x$LINES is $((BSS_END - CEIL)) B above the '$VARIANT' ceiling $ROW ($CEIL_FILE)."
  echo "[bss-end]       Every byte here is Arena1 lost to split-screen Nether admission."
  echo "[bss-end]       Shrink the image, or get the lead's sign-off and raise the ceiling in that file."
  exit 1
fi
echo "[bss-end] OK: __bss_end 0x$LINES, $((CEIL - BSS_END)) B under the '$VARIANT' ceiling $ROW"
exit 0
