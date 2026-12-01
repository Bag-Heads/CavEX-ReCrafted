#!/usr/bin/env bash
# integ-gate.sh - PLAN-012-INTEGRITY rules R1 + R3 + R4 (merge/PLAN-012-INTEGRITY.md section 2).
#
#   integ-gate.sh <repo> <build-dir> <base-commit>   one full PC test run for the batch base..HEAD
#   integ-gate.sh --check <sha|rev> [repo]           exit 0 only if a pass file exists for that commit
#
# Gate run, in order (cheap checks first, so a bad batch never costs a full run):
#   0. (r2) The pass file for HEAD is deleted FIRST: a failed or aborted run never leaves an
#      older pass behind. CTEST_EXTRA_ARGS (any filter) is refused, and the build dir must be
#      configured from <repo> (CMakeCache CMAKE_HOME_DIRECTORY, normalized paths).
#   1. <repo> HEAD is the commit under test; a tracked change in the work tree refuses (the
#      build would not be that commit). Untracked files are not checked.
#   2. R4: every non-merge commit in <base>..HEAD that edits an existing test file, collector,
#      rig profile or CTest registration (r4_class below) must carry BOTH a
#      `Test-Change-Ruling:` and a `Test-Change-Reviewer:` with a real value (r3: the
#      reviewer must contain ACCEPT and must not contain "pending"; see reviewer_ok). Brand-new files are
#      exempt (git status A). Merge commits are skipped; the commits they bring in are checked.
#   3. Rig quiet (R2): tools-local/quiet-gate.sh "integ-gate ..." --wait-rig registers a waiter
#      ticket (C:/tmp/cw-rig-waiters, name contains integ-gate, follows THIS pid) and waits while
#      our rig runner holds C:/tmp/cw-rig-lock. Never --rig-override here.
#   4. R1: the existing incremental build (`cmake --build <build-dir> -j N`, cache allowed) and
#      ONE full `ctest --test-dir <build-dir> -j N`. ctest's own summary line is the count.
#   5. R3: every failing test must be a valid <repo>/KNOWN_RED.md entry (r2 format, one line:
#      `- name | row | maintainer YYYY-MM-DD: "quote"`). A crash, hang or not-run (any status
#      but "Failed", or a Windows "Exit code 0x..." / Exception / SEGFAULT / Timeout / aborted
#      progress line) can never be known-red, listed or not.
# Pass: writes $GATE_PASS_DIR/<full-sha>.json (commit, base, date, ctest totals, known-red hits,
# build dir, log) and exits 0. Fail: no pass file, one "integ-gate: FAIL: <reason>" line, exit 1
# (2 = usage / bad input). Env (self-test hooks, defaults in brackets): GATE_PASS_DIR
# [C:/tmp/cavex-jobs/fix012-1104/merge/gate-pass], GATE_JOBS [8], QUIET_GATE
# [C:/tmp/cavex-jobs/fix012-1104/tools-local/quiet-gate.sh; set-but-empty skips it, self-test only], CMAKE_BIN [cmake], CTEST_BIN [ctest],
# CTEST_EXTRA_ARGS must stay unset/empty (r2: no filters, the gate refuses any).
set -u -o pipefail

GATE_PASS_DIR=${GATE_PASS_DIR:-/c/tmp/cavex-jobs/fix012-1104/merge/gate-pass}
GATE_JOBS=${GATE_JOBS:-8}
QUIET_GATE=${QUIET_GATE-/c/tmp/cavex-jobs/fix012-1104/tools-local/quiet-gate.sh}  # set but empty = no rig gate (self-test only)
CMAKE_BIN=${CMAKE_BIN:-cmake}
CTEST_BIN=${CTEST_BIN:-ctest}
CTEST_EXTRA_ARGS=${CTEST_EXTRA_ARGS:-}

# msys login shells (cwbuild.ps1's Invoke-MsysBash) have no git: same fallback as build-verify.sh
if ! command -v git >/dev/null 2>&1; then
	if [ -f "/c/Program Files/Git/bin/git.exe" ]; then export PATH="/c/Program Files/Git/bin:$PATH"
	elif [ -f "/c/Program Files/Git/cmd/git.exe" ]; then export PATH="/c/Program Files/Git/cmd:$PATH"; fi
fi
fail() { echo "integ-gate: FAIL: $*" >&2; exit 1; }
usage() { echo "usage: integ-gate.sh <repo> <build-dir> <base-commit> | --check <sha|rev> [repo]" >&2; exit 2; }

# ---------------------------------------------------------------- --check
if [ "${1:-}" = "--check" ]; then
	rev=${2:-}; [ -n "$rev" ] || usage
	repo=${3:-.}
	if printf '%s' "$rev" | grep -Eq '^[0-9a-f]{40}$'; then
		sha=$rev
	else
		sha=$(git -C "$repo" rev-parse --verify --quiet "$rev^{commit}") \
			|| fail "--check: cannot resolve '$rev' in $repo"
		# A named revision means "the tree about to be built": it must BE that commit.
		[ -z "$(git -C "$repo" status --porcelain --untracked-files=no)" ] \
			|| fail "--check: $repo has tracked changes; the build would not be the tested commit $sha"
	fi
	pass="$GATE_PASS_DIR/$sha.json"
	[ -f "$pass" ] && grep -q "\"commit\": \"$sha\"" "$pass" \
		|| fail "--check: no integ-gate pass file for $sha ($pass); run the batch's full test first (R1)"
	echo "integ-gate: --check ok: $sha passed ($pass)"
	exit 0
fi

# ---------------------------------------------------------------- gate run
[ $# -eq 3 ] || usage
repo=$1; build=$2; base=$3
git -C "$repo" rev-parse --git-dir >/dev/null 2>&1 || { echo "integ-gate: not a git repo: $repo" >&2; exit 2; }
head=$(git -C "$repo" rev-parse --verify HEAD) || { echo "integ-gate: no HEAD in $repo" >&2; exit 2; }
# r2 (Astra): a run that does not end in PASS must never leave an older pass for this commit,
# so the pass file is revoked BEFORE anything else; only a complete PASS writes it again.
pass_file="$GATE_PASS_DIR/$head.json"
rm -f -- "$pass_file" || { echo "integ-gate: cannot revoke $pass_file" >&2; exit 1; }
[ -e "$pass_file" ] && { echo "integ-gate: cannot revoke $pass_file" >&2; exit 1; }
# r2: no filters. The pass file means "the WHOLE suite ran"; CTEST_EXTRA_ARGS (any -R/-E/-L/-I
# or other ctest argument) is refused outright.
[ -z "$CTEST_EXTRA_ARGS" ] || fail "CTEST_EXTRA_ARGS is refused ('$CTEST_EXTRA_ARGS'): the gate runs the whole suite, no filters"
[ -f "$build/CMakeCache.txt" ] || { echo "integ-gate: not a configured build dir: $build" >&2; exit 2; }
# r2: the build dir must be configured from THIS repo (CMakeCache CMAKE_HOME_DIRECTORY).
norm_dir() { (cd "$1" 2>/dev/null && { pwd -W 2>/dev/null || pwd; }) | tr 'A-Z\\' 'a-z/' | sed 's|/*$||'; }
home=$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$build/CMakeCache.txt" | tr -d '\r' | head -1)
[ -n "$home" ] || fail "no CMAKE_HOME_DIRECTORY in $build/CMakeCache.txt"
[ -n "$(norm_dir "$home")" ] && [ "$(norm_dir "$home")" = "$(norm_dir "$repo")" ] \
	|| fail "build dir $build belongs to $home, not to $repo"
base_sha=$(git -C "$repo" rev-parse --verify --quiet "$base^{commit}") \
	|| { echo "integ-gate: cannot resolve base '$base'" >&2; exit 2; }
git -C "$repo" merge-base --is-ancestor "$base_sha" "$head" || fail "base $base_sha is not an ancestor of HEAD $head"
[ -z "$(git -C "$repo" status --porcelain --untracked-files=no)" ] \
	|| fail "tracked changes in $repo: the build would not be commit $head"
echo "integ-gate: commit $head, batch $base_sha..$head, build $build"

# R4 path classes. Paths are repo-relative; the classes are explicit on purpose.
#   test       tests/**              every test source, support header, fixture, golden, oracle
#              cmake/check_*.cmake   CMake-script checks run as tests
#   collector  tools/wii_telemetry_server.py, tools/collect_staged_wii.ps1,
#              tools/validate_wii_pass.ps1, tools/**/*collect*   the rig result judges
#   profile    tools/run_wii_hardware.ps1, tools/run_staged_wii_hardware.ps1,
#              tools/wait_and_run_wii_hardware.ps1, tools/run_wii_profile_matrix.ps1,
#              tools/hw_card_package/configs/**, tools/config_capture.json,
#              source/game/test_profiles.h   rig profile tables, run settings, card configs
#   ctest      CMakeLists.txt / *.cmake (any level): any changed line INSIDE an add_test(...),
#              set_tests_properties(...) or set_property(... TEST ...) call, on any line of a
#              multi-line call (r2; r3: also when TEST is on a continuation line of
#              set_property), plus any changed line outside a call that names a test
#              property (WILL_FAIL, DISABLED, SKIP_RETURN_CODE, TIMEOUT, FIXTURES_,
#              PASS/FAIL_REGULAR_EXPRESSION). Exempt: a whole call this commit adds, if it is an
#              add_test, or sets properties only on tests (r3: EVERY listed target) whose
#              add_test this commit also adds.
r4_class() {
	case "$1" in
		tests/*|cmake/check_*.cmake) echo test ;;
		tools/wii_telemetry_server.py|tools/collect_staged_wii.ps1|tools/validate_wii_pass.ps1|tools/*collect*) echo collector ;;
		tools/run_wii_hardware.ps1|tools/run_staged_wii_hardware.ps1|tools/wait_and_run_wii_hardware.ps1|tools/run_wii_profile_matrix.ps1|tools/hw_card_package/configs/*|tools/config_capture.json|source/game/test_profiles.h) echo profile ;;
		CMakeLists.txt|*/CMakeLists.txt|*.cmake) echo cmake ;;
		*) echo "" ;;
	esac
}
# CMake text on stdin -> "start end kind names" per registration call; kind add|prop, names a
# comma list (add_test: its NAME; set_tests_properties / set_property(TEST ...): every target)
reg_ranges() {
	awk '
	function cnt(s, ch,   n, i) { n = 0; for(i = 1; i <= length(s); i++) if(substr(s, i, 1) == ch) n++; return n }
	function emit(   t, lt, nm, w, nw, i, u, names) {
		t = text; lt = tolower(t); nm = ""
		if(kind == "add") {
			if(match(t, /NAME[ \t]+[^ \t)]+/)) { nm = substr(t, RSTART, RLENGTH); sub(/^NAME[ \t]+/, "", nm) }
			else { nm = t; sub(/^[^(]*\([ \t]*/, "", nm); sub(/[ \t)].*$/, "", nm) }
			print start, NR, kind, (nm == "" ? "?" : nm); return
		}
		# set_property: a registration only when its first argument is TEST
		if(kind == "setprop" && lt !~ /set_property[ \t]*\([ \t]*test([ \t)]|$)/) return
		sub(/^[^(]*\(/, "", t); gsub(/\)/, " ", t)
		nw = split(t, w, /[ \t]+/); names = ""
		for(i = 1; i <= nw; i++) {
			if(w[i] == "") continue
			# r4: CMake keywords are case-sensitive and positional. set_tests_properties:
			# every word up to PROPERTIES is a target (a test may be named "append").
			# set_property(TEST <targets> [DIRECTORY d] [APPEND|APPEND_STRING] PROPERTY ...).
			u = w[i]
			if(kind == "setprop" && u == "TEST" && names == "" && !seen_test) { seen_test = 1; continue }
			if(kind == "prop" && u == "PROPERTIES") break
			if(kind == "setprop" && (u == "PROPERTY" || u == "APPEND" || u == "APPEND_STRING" || u == "DIRECTORY")) break
			names = names (names == "" ? "" : ",") w[i]
		}
		seen_test = 0
		print start, NR, "prop", (names == "" ? "?" : names)
	}
	{ line = $0; sub(/\r$/, "", line); sub(/#.*$/, "", line) }
	!inr {
		l = tolower(line)
		if(match(l, /(^|[^a-z0-9_])(add_test|set_tests_properties|set_property)[ \t]*\(/)) {
			rest = substr(line, RSTART); lrest = tolower(rest)
			kind = (lrest ~ /^[^a-z0-9_]?add_test/) ? "add" : (lrest ~ /^[^a-z0-9_]?set_property/) ? "setprop" : "prop"
			inr = 1; start = NR; text = rest; depth = cnt(rest, "(") - cnt(rest, ")")
			if(depth <= 0) { emit(); inr = 0 }
		}
		next
	}
	{ text = text " " line; depth += cnt(line, "(") - cnt(line, ")"); if(depth <= 0) { emit(); inr = 0 } }
	END { if(inr) print start, NR, (kind == "add" ? "add" : "prop"), "?" }'
}
# diff -U0 on stdin -> "-<TAB>oldline<TAB>text" / "+<TAB>newline<TAB>text"
diff_lines() {
	awk '
	/^@@ / { split($2, o, ","); split($3, n, ","); ol = substr(o[1], 2) + 0; nl = substr(n[1], 2) + 0; next }
	/^(---|\+\+\+) / { next }
	/^-/ { print "-\t" ol "\t" substr($0, 2); ol++; next }
	/^\+/ { print "+\t" nl "\t" substr($0, 2); nl++; next }'
}
PROP_RE='WILL_FAIL|DISABLED|SKIP_RETURN_CODE|TIMEOUT|FIXTURES_|(PASS|FAIL)_REGULAR_EXPRESSION'
# prints the reason when commit $1 edits an existing registration in CMake file $2 (old path $3)
cmake_reg_edit() {
	local c=$1 f=$2 of=${3:-$2} d
	d=$(mktemp -d) || { echo "no temp dir"; return; }
	git -C "$repo" show "$c^:$of" 2>/dev/null | reg_ranges > "$d/old"
	git -C "$repo" show "$c:$f" 2>/dev/null | reg_ranges > "$d/new"
	git -C "$repo" show --format= --unified=0 "$c" -- "$f" "$of" | diff_lines > "$d/chg"
	awk -F'\t' -v PROP_RE="$PROP_RE" -v OLD="$d/old" -v NEW="$d/new" '
	BEGIN {
		while((getline l < OLD) > 0) { split(l, a, " "); no++; os[no] = a[1]; oe[no] = a[2] }
		while((getline l < NEW) > 0) { split(l, a, " "); nn++; ns[nn] = a[1]; ne[nn] = a[2]; nk[nn] = a[3]; nm[nn] = a[4] }
	}
	{ sign[NR] = $1; num[NR] = $2; txt[NR] = $3; if($1 == "+") plus[$2] = 1 }
	END {
		for(i = 1; i <= NR; i++) {
			hit = 0
			if(sign[i] == "-") { for(r = 1; r <= no; r++) if(num[i] >= os[r] && num[i] <= oe[r]) hit = 1
				if(hit) { print "changes/removes an existing registration (old line " num[i] ")"; exit } }
			else { for(r = 1; r <= nn; r++) if(num[i] >= ns[r] && num[i] <= ne[r]) { hit = r; break }
				if(hit) { if(!(ns[hit] in plus)) { print "edits inside an existing registration call (line " num[i] ")"; exit }
					used[hit] = 1; continue } }
			if(!hit && txt[i] ~ PROP_RE) { print "changes a test property outside a registration call (line " num[i] ")"; exit }
		}
		for(r in used) if(nk[r] == "add") added[nm[r]] = 1
		for(r in used) if(nk[r] == "prop") {
			k = split(nm[r], tl, ",")
			for(j = 1; j <= k; j++) if(!(tl[j] in added)) { print "sets properties on a test it does not add (" tl[j] ")"; exit }
		}
	}' "$d/chg"
	rm -rf -- "$d"
}
# r3: a trailer counts only with a real value. Ruling: non-empty, not just "pending". Reviewer:
# must contain ACCEPT and must not contain "pending" (any case), so "Astra (pending)",
# "reviewed r1; r2 pending" and a BLOCK with no ACCEPT do not count.
trailer() { printf '%s\n' "$1" | sed -nE "s/^$2:[[:space:]]*(.*[^[:space:]])[[:space:]]*\$/\\1/p" | tail -1; }
ruling_ok() { [ -n "$1" ] && ! printf '%s' "$1" | grep -Eiq '^[([:space:]]*pending[)[:space:].]*$'; }
reviewer_ok() { printf '%s' "$1" | grep -q ACCEPT && ! printf '%s' "$1" | grep -iq pending; }
r4_bad=0
while IFS= read -r c; do
	[ -n "$c" ] || continue
	msg=$(git -C "$repo" log -1 --format=%B "$c")
	ruling=$(trailer "$msg" Test-Change-Ruling); reviewer=$(trailer "$msg" Test-Change-Reviewer)
	ruling_ok "$ruling" && reviewer_ok "$reviewer" && continue
	hits=()
	while IFS=$'\t' read -r st p1 p2; do
		[ -n "$st" ] || continue
		path=${p2:-$p1}
		case "$st" in A*) continue ;; esac   # brand-new file: exempt
		cls=$(r4_class "$p1"); [ -n "$cls" ] || cls=$(r4_class "$path")
		[ -n "$cls" ] || continue
		if [ "$cls" = cmake ]; then
			why=$(cmake_reg_edit "$c" "$path" "$p1"); [ -n "$why" ] || continue
			hits+=("ctest:$path ($why)")
		else
			hits+=("$cls:$p1 ($st)")
		fi
	done < <(git -C "$repo" show --format= --name-status -M "$c")
	if [ ${#hits[@]} -gt 0 ]; then
		r4_bad=$((r4_bad + 1))
		echo "integ-gate: R4 $(git -C "$repo" log -1 --format='%h %s' "$c" | cut -c1-100)" >&2
		missing=""
		ruling_ok "$ruling" || missing="$missing Test-Change-Ruling:[${ruling:-none}]"
		reviewer_ok "$reviewer" || missing="$missing Test-Change-Reviewer:[${reviewer:-none}]"
		echo "integ-gate:    missing$missing; edits: ${hits[*]}" >&2
	fi
done < <(git -C "$repo" rev-list --no-merges "$base_sha..$head")
[ "$r4_bad" -eq 0 ] || fail "R4: $r4_bad commit(s) in $base_sha..$head change test expectations without a valid Test-Change-Ruling: and Test-Change-Reviewer: (listed above)"
echo "integ-gate: R4 ok"

# R2 rig quiet: the ticket follows this pid ($$ is quiet-gate's $PPID), so the runner waits
# until this script (build + ctest) exits.
if [ -n "$QUIET_GATE" ]; then
	bash "$QUIET_GATE" "integ-gate full ctest ${head:0:12}" --wait-rig || fail "rig-quiet gate refused (rc $?)"
fi

log="$build/integ-gate-$head.log"
echo "integ-gate: build + full ctest -j$GATE_JOBS, log $log"
"$CMAKE_BIN" --build "$build" -j "$GATE_JOBS" > "$log" 2>&1 || fail "build failed (cmake --build rc $?), see $log"
"$CTEST_BIN" --test-dir "$build" -j "$GATE_JOBS" >> "$log" 2>&1
ctest_rc=$?
summary=$(grep -E '^[0-9]+% tests passed, [0-9]+ tests? failed out of [0-9]+' "$log" | tail -1)
[ -n "$summary" ] || fail "no ctest summary line (ctest rc $ctest_rc), see $log"
failed=$(printf '%s\n' "$summary" | sed -E 's/.* ([0-9]+) tests? failed out of ([0-9]+).*/\1/')
total=$(printf '%s\n' "$summary" | sed -E 's/.* failed out of ([0-9]+).*/\1/')
[ "$total" -gt 0 ] || fail "ctest ran 0 tests, see $log"
# ctest prints its lists as blocks of "\t<n> - <name> (<status>)" lines under a header.
# GATE-SKIP-PARSE: only the block under "The following tests FAILED:" holds failures; it ends
# at the first line that is not such an entry (blank line / next block). The "The following
# tests did not run:" block (Skipped: disabled or SKIP_RETURN_CODE) is never a failure, and is
# reported (output + pass file), never hidden.
# GATE-LABEL-PARSE: ctest appends a test's LABELS after the status, padded and space-separated
# ("\t288 - test_make_release (Failed)          cw_tools", "... (Failed)   alpha beta"). That
# suffix (no parentheses in it) is cut off first, so it never leaks into the name or status;
# a line without labels parses exactly as before. Both blocks use this one parser.
ctest_block() {
	tr -d '\r' < "$log" | awk -v H="$1" '
		$0 == H { on = 1; next }
		on && /^[ \t]+[0-9]+ - [^ ]+ \(.*\)([ \t]+[^() \t][^()]*)?[ \t]*$/ {
			l = $0; sub(/^[ \t]+[0-9]+ - /, "", l)
			sub(/\)[ \t]+[^() \t][^()]*$/, ")", l)
			n = l; sub(/ \(.*$/, "", n)
			st = l; sub(/^[^ ]+ \(/, "", st); sub(/\)[ \t]*$/, "", st)
			print n "\t" st; next }
		{ on = 0 }'
}
fails=$(ctest_block "The following tests FAILED:")
skipped=$(ctest_block "The following tests did not run:" | cut -f1)
nskipped=$(printf '%s' "$skipped" | grep -c . || true)
if [ "$nskipped" -gt 0 ]; then
	echo "integ-gate: ctest skipped $nskipped (not failures): $(printf '%s\n' "$skipped" | tr '\n' ' ' | sed 's/ $//')"
fi
nlisted=$(printf '%s' "$fails" | grep -c . || true)
[ "$nlisted" -eq "$failed" ] || fail "ctest says $failed failed but lists $nlisted, see $log"
[ "$failed" -eq 0 ] || [ "$ctest_rc" -ne 0 ] || fail "ctest rc 0 with $failed failures, see $log"
[ "$failed" -ne 0 ] || [ "$ctest_rc" -eq 0 ] || fail "ctest rc $ctest_rc with 0 failures, see $log"

# R3 (r2 format): an entry is ONE line
#   - <exact_ctest_name> | <row> | maintainer YYYY-MM-DD: "<quoted words>"
# Any other "- name" line is not an entry. Only status "Failed" with no crash/hang marker on
# the test's progress line can be known-red (Windows: "Exit code 0x...", Exception, SEGFAULT,
# Timeout, "Subprocess aborted", Child aborted, ILLEGAL, BUS error, Not Run).
KR_RE='^- ([^ |]+) \| [^|]*[^ |][^|]* \| maintainer [0-9]{4}-[0-9]{2}-[0-9]{2}: "[^"]+"[[:space:]]*$'
known=""; listed=""
if [ -f "$repo/KNOWN_RED.md" ]; then
	known=$(tr -d '\r' < "$repo/KNOWN_RED.md" | grep -E "$KR_RE" | sed -E 's/^- ([^ |]+) .*/\1/')
	listed=$(tr -d '\r' < "$repo/KNOWN_RED.md" | sed -nE 's/^- `?([^ |`]+)`?.*/\1/p')
fi
CRASH_RE='Exit code 0x|Exception|SEGFAULT|Timeout|[Aa]borted|ILLEGAL|BUS error|Not Run|OTHER_FAULT|INTERRUPT'
hits=(); bad=()
while IFS=$'\t' read -r name status; do
	[ -n "$name" ] || continue
	progress=$(grep -F -- " $name " "$log" | grep -E 'Test +#[0-9]+:' | tail -1)
	if [ "$status" != Failed ] || printf '%s\n' "$progress" | grep -Eq "$CRASH_RE"; then
		bad+=("$name ($status): a crash/hang/not-run is never known-red (R3)"); continue
	fi
	if printf '%s\n' "$known" | grep -Fxq -- "$name"; then hits+=("$name")
	elif printf '%s\n' "$listed" | grep -Fxq -- "$name"; then bad+=("$name: KNOWN_RED.md line lacks the required '| row | maintainer YYYY-MM-DD: \"quote\"' form")
	else bad+=("$name ($status): not in KNOWN_RED.md"); fi
done <<< "$fails"
if [ ${#bad[@]} -gt 0 ]; then
	for b in "${bad[@]}"; do echo "integ-gate:    red: $b" >&2; done
	fail "R3: ${#bad[@]} failing test(s) not allowed by KNOWN_RED.md ($summary), see $log"
fi

mkdir -p "$GATE_PASS_DIR" || fail "cannot create $GATE_PASS_DIR"
json_list() { local first=1 x; printf '['; for x in "$@"; do [ $first = 1 ] || printf ', '; first=0; printf '"%s"' "$x"; done; printf ']'; }
tmp="$GATE_PASS_DIR/.$head.json.tmp.$$"
{
	printf '{\n'
	printf '  "commit": "%s",\n' "$head"
	printf '  "base": "%s",\n' "$base_sha"
	printf '  "date": "%s",\n' "$(date '+%Y-%m-%dT%H:%M:%S%z')"
	printf '  "repo": "%s",\n' "$repo"
	printf '  "build_dir": "%s",\n' "$build"
	printf '  "jobs": %s,\n' "$GATE_JOBS"
	printf '  "ctest_filters": "none",\n'
	printf '  "ctest": {"total": %s, "failed": %s, "passed": %s, "summary": "%s"},\n' "$total" "$failed" "$((total - failed))" "$summary"
	printf '  "known_red_hits": %s,\n' "$(json_list ${hits[@]+"${hits[@]}"})"
	# shellcheck disable=SC2046
	printf '  "skipped": %s,\n' "$(json_list $(printf '%s\n' "$skipped"))"
	printf '  "log": "%s"\n' "$log"
	printf '}\n'
} > "$tmp" && mv -f "$tmp" "$pass_file" || fail "cannot write the pass file"
echo "integ-gate: PASS $head ($summary; known-red hits ${#hits[@]}) -> $pass_file"
exit 0
