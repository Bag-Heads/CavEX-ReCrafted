source /c/tmp/cavex-jobs/fix012-1104/wii/b4chain.sh
OUT=$W/b4_r7; SLOT=NPJ_R7_remote_1107; BK=$OUT/fixture
rm -rf $OUT; mkdir -p $OUT
RUNBASE="-WiiHost $WII_HOST -Profile new_player_journey -RunId r7_remote -OutRoot $OUT -Seed 12345 -RemoteSaves"
echo "== snapshot"; powershell -NoProfile -ExecutionPolicy Bypass -File tools/run_staged_wii_hardware.ps1 $RUNBASE -JourneyCardStep snapshot > $W/b4_r7-snapshot.log 2>&1; echo rc=$?; grep -a "Journey card\|status" $W/b4_r7-snapshot.log | tail -2 | cut -c1-200
echo "== corrupt dry-run"; python tools/new_player_card.py corrupt-world --remote $WII_HOST --backup $BK --run-id r7-remote --world-fixture C:/tmp/fixtures/near-spawn-world --slot $SLOT --dry-run 2>&1 | tail -3 | cut -c1-300
echo "== corrupt real"; python tools/new_player_card.py corrupt-world --remote $WII_HOST --backup $BK --run-id r7-remote --world-fixture C:/tmp/fixtures/near-spawn-world --slot $SLOT 2>&1 | tail -4 | cut -c1-300
echo "== journey"
nohup powershell -NoProfile -ExecutionPolicy Bypass -File tools/run_staged_wii_hardware.ps1 $RUNBASE -DolPath $GAME -LaunchAfterStage -AllowDirty -Journey "jar=absent,world=open:$SLOT,play_seconds=60,expect_recovery=1" > $W/b4_r7-run.log 2>&1 &
waitdone b4_r7 60
echo "== back to stage"; cycle_server | tail -1
echo "== verify-recovery"; python tools/new_player_card.py verify-recovery --remote $WII_HOST --backup $BK --run-id r7-remote 2>&1 | tail -6 | cut -c1-400
echo "== restore-fixture"; python tools/new_player_card.py restore-fixture --remote $WII_HOST --backup $BK --run-id r7-remote 2>&1 | tail -4 | cut -c1-300
echo "== cleanup/compare"; cleanup_extras b2_snap | tail -3
echo R7_DONE
