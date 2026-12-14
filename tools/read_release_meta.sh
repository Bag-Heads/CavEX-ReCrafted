#!/usr/bin/env sh
# Strict release metadata reader/validator shared by Makefile and tests.
# Matches tools/sign_update_manifest.py (read_release_seq_file) and
# cmake/read_release_meta.cmake:
#   - regular file, 1..64 bytes, no NUL bytes
#   - strips ONLY leading/trailing [ \t\r\n] (never deletes internal whitespace,
#     never strips \v or \f)
#   - release_seq: ^[1-9][0-9]*$ and <= 9007199254740991 (2^53 - 1)
#   - version:     ^[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?(-[A-Za-z0-9._-]+)?(\+[A-Za-z0-9._-]+)?$
#
# Usage:
#   read_release_meta.sh <version|release_seq> <path>
#       Prints the validated trimmed value on stdout and exits 0; exits 1 on error.
#   read_release_meta.sh --check-value <version|release_seq> <raw-value>
#       Prints "ok" on stdout and exits 0 if valid; exits 1 on error.
#   read_release_meta.sh --check-env <version|release_seq> <CW_APP_VERSION|CW_APP_RELEASE_SEQ>
#       Validates the named exported env var without shell interpolation;
#       prints "ok" on stdout and exits 0 if valid; exits 1 on error.
set -eu

validate_stream() {
	mode=$1
	LC_ALL=C awk -v mode="$mode" '
	{ s = (NR == 1 ? $0 : s "\n" $0) }
	END {
		sub(/^[ \t\r\n]+/, "", s)
		sub(/[ \t\r\n]+$/, "", s)
		if (mode == "release_seq") {
			if (s ~ /^[1-9][0-9]*$/ && (length(s) < 16 || (length(s) == 16 && s <= "9007199254740991"))) {
				printf "%s\n", s
				exit 0
			}
			exit 1
		}
		if (mode == "version") {
			if (s ~ /^[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?(-[A-Za-z0-9._-]+)?(\+[A-Za-z0-9._-]+)?$/) {
				printf "%s\n", s
				exit 0
			}
			exit 1
		}
		exit 2
	}'
}

if [ "${1:-}" = "--check-env" ]; then
	[ $# -eq 3 ] || exit 2
	mode=$2
	var_name=$3
	case "$var_name" in
		CW_APP_VERSION) raw=${CW_APP_VERSION:-} ;;
		CW_APP_RELEASE_SEQ) raw=${CW_APP_RELEASE_SEQ:-} ;;
		*) exit 2 ;;
	esac
	if [ -z "$raw" ] || [ "${#raw}" -gt 64 ]; then
		exit 1
	fi
	out=$(printf '%s' "$raw" | validate_stream "$mode") || exit 1
	[ "$out" = "$raw" ] || exit 1
	printf 'ok\n'
	exit 0
fi

if [ "${1:-}" = "--check-value" ]; then
	[ $# -eq 3 ] || exit 2
	mode=$2
	raw=$3
	if [ -z "$raw" ] || [ "${#raw}" -gt 64 ]; then
		exit 1
	fi
	out=$(printf '%s' "$raw" | validate_stream "$mode") || exit 1
	# For explicit --check-value (e.g. make CLI overrides), require exact
	# match without leading/trailing whitespace smuggling.
	[ "$out" = "$raw" ] || exit 1
	printf 'ok\n'
	exit 0
fi

[ $# -eq 2 ] || exit 2
mode=$1
path=$2

# Must exist and be a regular file (rejects missing files, directories, FIFOs).
[ -f "$path" ] || exit 1

sz=$(LC_ALL=C wc -c < "$path" | tr -d ' \t\r\n')
case "$sz" in
	''|*[!0-9]*) exit 1 ;;
esac
[ "$sz" -gt 0 ] && [ "$sz" -le 64 ] || exit 1

# Reject embedded NUL bytes before handing off to awk.
nz=$(LC_ALL=C tr -d '\000' < "$path" | wc -c | tr -d ' \t\r\n')
[ "$nz" = "$sz" ] || exit 1

validate_stream "$mode" < "$path"
