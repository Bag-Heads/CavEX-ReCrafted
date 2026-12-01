#!/usr/bin/env bash
# Self-test for tools/integ-gate.sh: a throwaway git repo, a fake build dir, a fake cmake and a
# fake ctest that prints a canned log. No real build, no real ctest, no rig gate. CTest-free.
#   bash tools/test_integ_gate.sh        -> "integ-gate self-test: N/N ok", exit 0
set -u -o pipefail
if ! command -v git >/dev/null 2>&1; then # msys login shell: same fallback as integ-gate.sh
	if [ -f "/c/Program Files/Git/bin/git.exe" ]; then export PATH="/c/Program Files/Git/bin:$PATH"
	elif [ -f "/c/Program Files/Git/cmd/git.exe" ]; then export PATH="/c/Program Files/Git/cmd:$PATH"; fi
fi
GATE="$(cd "$(dirname "$0")" && pwd)/integ-gate.sh"
T=$(mktemp -d) || exit 2
trap 'rm -rf "$T"' EXIT
ok=0; n=0
expect() { # expect <0|1|2> <label> -- cmd...
	local want=$1 label=$2; shift 3; n=$((n + 1))
	"$@" > "$T/out.txt" 2>&1; local rc=$?
	if [ "$rc" = "$want" ]; then ok=$((ok + 1)); echo "ok   $label"
	else echo "FAIL $label (rc $rc, wanted $want)"; sed 's/^/     | /' "$T/out.txt"; fi
}
grep_out() { n=$((n + 1)); if grep -q -- "$1" "$T/out.txt"; then ok=$((ok + 1)); echo "ok   $2"; else echo "FAIL $2 (no '$1')"; sed 's/^/     | /' "$T/out.txt"; fi; }
truth() { n=$((n + 1)); if eval "$1"; then ok=$((ok + 1)); echo "ok   $2"; else echo "FAIL $2"; fi; }

R="$T/repo"; B="$T/build"; mkdir -p "$R/tests" "$B"
win() { (cd "$1" && { pwd -W 2>/dev/null || pwd; }); }
printf 'CMAKE_HOME_DIRECTORY:INTERNAL=%s\n' "$(win "$R")" > "$B/CMakeCache.txt"
mkdir -p "$T/other"; B2="$T/build2"; mkdir -p "$B2"
printf 'CMAKE_HOME_DIRECTORY:INTERNAL=%s\n' "$(win "$T/other")" > "$B2/CMakeCache.txt"
cat > "$T/cmake" <<'EOF'
#!/usr/bin/env bash
exit 0
EOF
cat > "$T/ctest" <<'EOF'
#!/usr/bin/env bash
cat "$FAKE_CTEST_LOG"; exit "${FAKE_CTEST_RC:-0}"
EOF
chmod +x "$T/cmake" "$T/ctest"
export CMAKE_BIN="$T/cmake" CTEST_BIN="$T/ctest" QUIET_GATE="" GATE_PASS_DIR="$T/pass"
unset CTEST_EXTRA_ARGS
WAITERS=/c/tmp/cw-rig-waiters  # QUIET_GATE="" must keep the self-test out of the real rig queue
tickets() { ls "$WAITERS" 2>/dev/null | grep -c "^integ-gate" || true; }
T0=$(tickets)
g() { git -C "$R" -c core.autocrlf=false -c user.name=t -c user.email=t@t "$@" >/dev/null; }
g init -q
printf 'add_test(NAME test_a COMMAND a)\nadd_test(NAME append COMMAND a)\nset_tests_properties(test_a PROPERTIES\n\tENVIRONMENT "X=1"\n\tLABELS "fast")\nset_property(\n\tTEST test_a\n\tPROPERTY COST 5)\nset_property(\n\tTARGET liba\n\tPROPERTY FOLDER "x")\n' > "$R/CMakeLists.txt"
printf 'int a;\n' > "$R/tests/test_a.c"
{
	printf -- '- test_b | R1 | maintainer 2026-11-25: "ok to ship red"\n'
	printf -- '- test_c | R2 | maintainer 2026-11-25: "ok"\n'
	printf -- '- `test_d` - row R3, no quote\n'
} > "$R/KNOWN_RED.md"
g add -A; g commit -q -m base
BASE=$(git -C "$R" rev-parse HEAD)

mk() { printf '%b' "$2" > "$T/$1.log"; }
mk green '100% tests passed, 0 tests failed out of 3\n'
mk red_known '  2/3 Test  #2: test_b ...........***Failed    0.1 sec\n67% tests passed, 1 tests failed out of 3\n\nThe following tests FAILED:\n\t  2 - test_b (Failed)\nErrors while running CTest\n'
mk red_unknown '67% tests passed, 1 tests failed out of 3\n\nThe following tests FAILED:\n\t  3 - test_z (Failed)\n'
mk red_crash '67% tests passed, 1 tests failed out of 3\n\nThe following tests FAILED:\n\t  4 - test_c (Exception)\n'
mk red_exitcode '  4/3 Test  #4: test_c ...........Exit code 0xc0000409\n***Failed    1.8 sec\n67% tests passed, 1 tests failed out of 3\n\nThe following tests FAILED:\n\t  4 - test_c (Failed)\n'
mk red_aborted '67% tests passed, 1 tests failed out of 3\n\nThe following tests FAILED:\n\t  4 - test_c (Subprocess aborted)\n'
mk red_noquote '67% tests passed, 1 tests failed out of 3\n\nThe following tests FAILED:\n\t  5 - test_d (Failed)\n'
mk nosum 'no summary here\n'
# GATE-SKIP-PARSE: ctest's "did not run" block (Skipped) is not the FAILED block
mk skip_green '100% tests passed, 0 tests failed out of 3\n\nTotal Test time (real) = 1.0 sec\n\nThe following tests did not run:\n\t  7 - test_s1 (Skipped)\n\t  8 - test_s2 (Skipped)\n'
mk red2_skip '33% tests passed, 2 tests failed out of 3\n\nThe following tests did not run:\n\t  7 - test_s1 (Skipped)\n\nThe following tests FAILED:\n\t  2 - test_b (Failed)\n\t  3 - test_z (Failed)\nErrors while running CTest\n'
mk red_both '67% tests passed, 1 tests failed out of 3\n\nThe following tests did not run:\n\t  3 - test_z (Skipped)\n\nThe following tests FAILED:\n\t  3 - test_z (Failed)\n'
mk red_both_rev '67% tests passed, 1 tests failed out of 3\n\nThe following tests FAILED:\n\t  3 - test_z (Failed)\n\nThe following tests did not run:\n\t  3 - test_z (Skipped)\n'
# GATE-LABEL-PARSE: ctest 4.x appends LABELS after the status (real format, padded, space-separated)
mk lbl_known '  2/3 Test  #2: test_b ...........***Failed    0.1 sec\n67% tests passed, 1 tests failed out of 3\n\nThe following tests FAILED:\n\t  2 - test_b (Failed)                        cw_tools\nErrors while running CTest\n'
mk lbl_unknown '67% tests passed, 1 tests failed out of 3\n\nThe following tests FAILED:\n\t288 - test_z (Failed)                        cw_tools\n'
mk lbl_multi '  2/3 Test  #2: test_b ...........***Failed    0.1 sec\n67% tests passed, 1 tests failed out of 3\n\nThe following tests FAILED:\n\t  2 - test_b (Failed)                                    alpha beta gamma\n'
mk lbl_skip '100% tests passed, 0 tests failed out of 3\n\nThe following tests did not run:\n\t  7 - test_s1 (Skipped)                    cw_tools\n\t  8 - test_s2 (Skipped)\n'
mk lbl_mixed '33% tests passed, 2 tests failed out of 3\n\nThe following tests did not run:\n\t  7 - test_s1 (Skipped)       cw_tools slow\n\nThe following tests FAILED:\n\t  2 - test_b (Failed)          cw_tools\n\t  3 - test_z (Failed)\n'
mk lbl_notrun '67% tests passed, 1 tests failed out of 3\n\nThe following tests FAILED:\n\t  4 - test_c (Not Run)                cw_tools\n'
mk lbl_plain_trail '  2/3 Test  #2: test_b ...........***Failed    0.1 sec\n67% tests passed, 1 tests failed out of 3\n\nThe following tests FAILED:\n\t  2 - test_b (Failed)   \n'
run() { env FAKE_CTEST_LOG="$T/$1.log" FAKE_CTEST_RC="${2:-0}" bash "$GATE" "$R" "$B" "$BASE"; }

# 1. new test file + its own registration (multi-line set_tests_properties): exempt; green -> pass
printf 'int b;\n' > "$R/tests/test_b.c"
printf 'add_test(NAME test_b COMMAND b)\nset_tests_properties(test_b PROPERTIES\n\tTIMEOUT 9)\n' >> "$R/CMakeLists.txt"
g add -A; g commit -q -m "new test b"
H=$(git -C "$R" rev-parse HEAD)
expect 0 "green batch with a brand-new test passes" -- run green
truth "grep -q '\"commit\": \"$H\"' '$T/pass/$H.json' && grep -q '\"total\": 3, \"failed\": 0' '$T/pass/$H.json'" "pass file names the commit and the totals"
expect 0 "--check finds the pass file (full sha)" -- bash "$GATE" --check "$H"
expect 0 "--check HEAD in a clean repo" -- bash "$GATE" --check HEAD "$R"
expect 1 "--check refuses an untested commit" -- bash "$GATE" --check "$BASE" "$R"
# 2. r2: a failing run revokes the earlier pass for the same commit; so does a missing summary
expect 1 "a red run on an already-passed commit fails" -- run red_unknown 8
truth "[ ! -e '$T/pass/$H.json' ]" "the red run revoked the old pass file"
expect 1 "--check no longer passes the stale commit" -- bash "$GATE" --check "$H"
expect 0 "re-pass" -- run green
expect 1 "no ctest summary line fails" -- run nosum
truth "[ ! -e '$T/pass/$H.json' ]" "a missing summary leaves no pass file"
# GATE-SKIP-PARSE regressions
expect 0 "(a) 0 failed + a did-not-run (Skipped) block passes" -- run skip_green
grep_out "ctest skipped 2 (not failures): test_s1 test_s2" "(a) the skipped tests are listed in the gate output"
truth "grep -q '\"skipped\": \[\"test_s1\", \"test_s2\"\]' '$T/pass/$H.json'" "(a) the pass file records the skipped tests"
expect 1 "(b) 2 failed + a did-not-run block still fails" -- run red2_skip 8
grep_out "R3: 1 failing test(s) not allowed" "(b) exactly the 2 FAILED tests are counted (test_b known-red, test_z not)"
expect 1 "(c) a Failed test also listed as did-not-run is never dropped" -- run red_both 8
grep_out "test_z (Failed): not in KNOWN_RED.md" "(c) the failed test is reported"
expect 1 "(c) same with the FAILED block first" -- run red_both_rev 8
grep_out "test_z (Failed): not in KNOWN_RED.md" "(c) the failed test is reported (FAILED block first)"
# GATE-LABEL-PARSE regressions: labels never leak into the name or status
expect 0 "(L1) a known-red FAILED line with one label passes" -- run lbl_known 8
grep_out "known-red hits 1" "(L1) the labelled known-red test is counted"
truth "grep -q '\"known_red_hits\": \[\"test_b\"\]' '$T/pass/$H.json'" "(L1) the pass file records the bare name test_b"
expect 1 "(L2) an unknown FAILED line with a label fails" -- run lbl_unknown 8
grep_out "red: test_z (Failed): not in KNOWN_RED.md" "(L2) the reason names test_z with status Failed (not a count mismatch)"
truth "! grep -q 'cw_tools' '$T/out.txt' && ! grep -q 'but lists' '$T/out.txt'" "(L2) the label is not in the gate output and the count matches"
expect 0 "(L3) a known-red FAILED line with several labels passes" -- run lbl_multi 8
truth "grep -q '\"known_red_hits\": \[\"test_b\"\]' '$T/pass/$H.json' && ! grep -qE 'alpha|beta|gamma' '$T/pass/$H.json'" "(L3) none of the labels reach the pass file"
expect 0 "(L4) a Skipped line with a label is listed as skipped, not failed" -- run lbl_skip
grep_out "ctest skipped 2 (not failures): test_s1 test_s2$" "(L4) both skipped names are bare (label dropped)"
truth "grep -q '\"skipped\": \[\"test_s1\", \"test_s2\"\]' '$T/pass/$H.json'" "(L4) the pass file records the bare skipped names"
expect 1 "(L5) labelled + plain FAILED lines with a labelled skip block" -- run lbl_mixed 8
grep_out "R3: 1 failing test(s) not allowed" "(L5) both failures are listed (test_b labelled known-red, test_z plain)"
grep_out "ctest skipped 1 (not failures): test_s1$" "(L5) the labelled skip with two labels parses"
expect 1 "(L6) a labelled 'Not Run' line keeps its two-word status" -- run lbl_notrun 8
grep_out "red: test_c (Not Run): a crash/hang/not-run is never known-red" "(L6) status is exactly 'Not Run'"
expect 0 "(L7) the plain form with trailing blanks still parses" -- run lbl_plain_trail 8
grep_out "known-red hits 1" "(L7) the plain trailing-blank line is counted"
expect 0 "re-pass after the skip cases" -- run green
# 3. r2: build dir of another repo, and any ctest filter, are refused
expect 1 "a build dir configured from another repo is refused" -- env FAKE_CTEST_LOG="$T/green.log" bash "$GATE" "$R" "$B2" "$BASE"
grep_out "belongs to" "the reason names the build dir's source"
expect 1 "CTEST_EXTRA_ARGS (-R filter) is refused" -- env FAKE_CTEST_LOG="$T/green.log" CTEST_EXTRA_ARGS="-R test_a" bash "$GATE" "$R" "$B" "$BASE"
expect 1 "CTEST_EXTRA_ARGS (-E filter) is refused" -- env FAKE_CTEST_LOG="$T/green.log" CTEST_EXTRA_ARGS="-E tool_" bash "$GATE" "$R" "$B" "$BASE"
# 4. R3
expect 0 "a plain Failed test with a quoted entry passes" -- run red_known 8
grep_out "known-red hits 1" "the pass reports its known-red hit"
expect 1 "a failure not in KNOWN_RED.md fails" -- run red_unknown 8
grep_out "test_z (Failed): not in KNOWN_RED.md" "the reason names the test"
expect 1 "an entry without the maintainer quote does not count" -- run red_noquote 8
grep_out "lacks the required" "the reason names the missing quote"
expect 1 "a listed test that crashed (Exception) fails" -- run red_crash 8
expect 1 "a listed test with Windows 'Exit code 0xc0000409' fails" -- run red_exitcode 8
expect 1 "a listed test with 'Subprocess aborted' fails" -- run red_aborted 8
# 5. R4: test file edits and trailers
printf 'int a2;\n' > "$R/tests/test_a.c"; g add -A; g commit -q -m "tweak test a"
expect 1 "editing an existing test without trailers fails R4" -- run green
grep_out "missing Test-Change-Ruling:\[none\] Test-Change-Reviewer:\[none\]" "R4 names both missing trailers"
g reset -q --hard HEAD~1
printf 'int a3;\n' > "$R/tests/test_a.c"; g add -A
g commit -q -m "tweak test a" -m "Test-Change-Ruling: maintainer 2026-11-25 \"yes\"" -m "Test-Change-Reviewer: Astra 2026-11-25 round 1 ACCEPT"
expect 0 "the same edit with both real trailers passes" -- run green
g reset -q --hard HEAD~1
printf 'int a4;\n' > "$R/tests/test_a.c"; g add -A; g commit -q -m "tweak test a" -m "Test-Change-Ruling: maintainer 2026-11-25 \"yes\""
expect 1 "only one trailer fails R4" -- run green
g reset -q --hard HEAD~1
printf 'int a5;\n' > "$R/tests/test_a.c"; g add -A
g commit -q -m "tweak test a" -m "Test-Change-Ruling: maintainer 2026-11-25 \"yes\"" -m "Test-Change-Reviewer: Astra (pending)"
expect 1 "Test-Change-Reviewer: Astra (pending) does not count" -- run green
g reset -q --hard HEAD~1
printf 'int a6;\n' > "$R/tests/test_a.c"; g add -A
g commit -q -m "tweak test a" -m "Test-Change-Ruling: maintainer 2026-11-25 \"yes\"" -m "Test-Change-Reviewer:"
expect 1 "an empty reviewer does not count" -- run green
g reset -q --hard HEAD~1
printf 'int a7;\n' > "$R/tests/test_a.c"; g add -A
g commit -q -m "tweak test a" -m "Test-Change-Ruling: maintainer 2026-11-25 \"yes\"" -m "Test-Change-Reviewer: Astra (gpt-6-astra) 2026-11-25 reviewed r1; r2 pending"
expect 1 "a reviewer 'reviewed r1; r2 pending' does not count (r3)" -- run green
g reset -q --hard HEAD~1
printf 'int a8;\n' > "$R/tests/test_a.c"; g add -A
g commit -q -m "tweak test a" -m "Test-Change-Ruling: maintainer 2026-11-25 \"yes\"" -m "Test-Change-Reviewer: Astra (gpt-6-astra) 2026-11-25 round 1 BLOCK"
expect 1 "a reviewer with a BLOCK and no ACCEPT does not count" -- run green
g reset -q --hard HEAD~1
printf 'int a9;\n' > "$R/tests/test_a.c"; g add -A
g commit -q -m "tweak test a" -m "Test-Change-Ruling: maintainer 2026-11-25 \"yes\"" -m "Test-Change-Reviewer: Astra (gpt-6-astra) 2026-11-25 round 2 ACCEPT (round 1 BLOCK, fixed)"
expect 0 "a reviewer with ACCEPT and no 'pending' counts" -- run green
g reset -q --hard HEAD~1
# 6. R4 on CTest registration
printf 'set_tests_properties(test_a PROPERTIES WILL_FAIL TRUE)\n' >> "$R/CMakeLists.txt"; g add -A; g commit -q -m "loosen a"
expect 1 "adding WILL_FAIL to an existing test fails R4" -- run green
g reset -q --hard HEAD~1
sed -i 's/LABELS "fast")/LABELS "slow")/' "$R/CMakeLists.txt"; g add -A; g commit -q -m "relabel a"
expect 1 "a change on a continuation line of a multi-line call fails R4" -- run green
grep_out "existing registration (old line 5)" "the reason points at the continuation line of the call"
g reset -q --hard HEAD~1
sed -i 's/\tENVIRONMENT "X=1"/\tENVIRONMENT "X=2"/' "$R/CMakeLists.txt"; g add -A; g commit -q -m "env a"
expect 1 "an argument change in the middle of a multi-line call fails R4" -- run green
g reset -q --hard HEAD~1
sed -i 's/\tPROPERTY COST 5)/\tPROPERTY COST 9)/' "$R/CMakeLists.txt"; g add -A; g commit -q -m "cost a"
expect 1 "a continuation-line edit of a multi-line set_property( TEST ...) fails R4" -- run green
g reset -q --hard HEAD~1
sed -i 's/\tPROPERTY FOLDER "x")/\tPROPERTY FOLDER "y")/' "$R/CMakeLists.txt"; g add -A; g commit -q -m "folder"
expect 0 "a multi-line set_property( TARGET ...) edit is not a test registration" -- run green
g reset -q --hard HEAD~1
printf 'int e;\n' > "$R/tests/test_e.c"; printf 'add_test(NAME test_e COMMAND e)\nset_tests_properties(test_e test_a PROPERTIES TIMEOUT 5)\n' >> "$R/CMakeLists.txt"
g add -A; g commit -q -m "new test e, also touches a"
expect 1 "adding test_e does not exempt test_a in the same set_tests_properties list" -- run green
grep_out "does not add (test_a)" "the reason names the existing target"
g reset -q --hard HEAD~1
printf 'int e;\n' > "$R/tests/test_e.c"; printf 'add_test(NAME test_e COMMAND e)\nset_property(TEST test_e test_a PROPERTY LABELS "x")\n' >> "$R/CMakeLists.txt"
g add -A; g commit -q -m "new test e, set_property list"
expect 1 "adding test_e does not exempt test_a in a set_property(TEST ...) list" -- run green
g reset -q --hard HEAD~1
printf 'int e;\n' > "$R/tests/test_e.c"; printf 'add_test(NAME test_e COMMAND e)\nset_tests_properties(test_e PROPERTIES TIMEOUT 5)\n' >> "$R/CMakeLists.txt"
g add -A; g commit -q -m "new test e only"
expect 0 "a new test with properties only on itself stays exempt" -- run green
g reset -q --hard HEAD~1
printf 'int e;\n' > "$R/tests/test_e.c"; printf 'add_test(NAME test_e COMMAND e)\nset_tests_properties(test_e append PROPERTIES DISABLED TRUE)\n' >> "$R/CMakeLists.txt"
g add -A; g commit -q -m "new test e, disables the existing test named append"
expect 1 "set_tests_properties(new append PROPERTIES ...) does not exempt an existing test named append" -- run green
grep_out "does not add (append)" "the reason names the test called append"
g reset -q --hard HEAD~1
printf 'int e;\n' > "$R/tests/test_e.c"; printf 'add_test(NAME test_e COMMAND e)\nset_property(TEST test_e APPEND PROPERTY LABELS "x")\n' >> "$R/CMakeLists.txt"
g add -A; g commit -q -m "new test e, set_property APPEND keyword"
expect 0 "set_property(TEST new APPEND PROPERTY ...) treats APPEND as the keyword (exempt)" -- run green
g reset -q --hard HEAD~1
printf 'int e;\n' > "$R/tests/test_e.c"; printf 'add_test(NAME test_e COMMAND e)\nset_property(TEST test_e append APPEND PROPERTY LABELS "x")\n' >> "$R/CMakeLists.txt"
g add -A; g commit -q -m "new test e, set_property on append"
expect 1 "set_property(TEST new append APPEND PROPERTY ...) still sees the test named append" -- run green
g reset -q --hard HEAD~1
printf '# a comment\n' >> "$R/CMakeLists.txt"; g add -A; g commit -q -m "cmake comment"
expect 0 "a CMake edit that touches no registration passes" -- run green
# 7. dirty tree
printf 'x\n' >> "$R/tests/test_a.c"
expect 1 "tracked changes refuse the gate" -- run green
expect 1 "tracked changes refuse --check HEAD" -- bash "$GATE" --check HEAD "$R"
truth "[ \"\$(tickets)\" = \"$T0\" ]" "no rig waiter ticket was created"
echo "integ-gate self-test: $ok/$n ok"
[ "$ok" = "$n" ]
