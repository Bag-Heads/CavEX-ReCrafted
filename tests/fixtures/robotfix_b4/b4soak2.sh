source /c/tmp/cavex-jobs/fix012-1104/wii/b4chain.sh
RB=C:/tmp/cavex-jobs/fix012-1104/walkerfix/rebind-20261107T083822-c9cauldw
getlock() { until mkdir /c/tmp/cw-rig-lock 2>/dev/null; do sleep 60; done; echo "CaveWii B4" > /c/tmp/cw-rig-lock/owner.txt; }
rellock() { rm -rf /c/tmp/cw-rig-lock; ls /c/tmp/cw-rig-lock 2>&1 | head -1; }
soak() { # id profile pkgdir sdname setarg [extra]
  id=$1; prof=$2; pkg=$3; nm=$4; setarg=$5; shift 5
  echo "2026-11-07 $(date +%H:%M) CaveWii fix012-1104/B4 soak $id ($prof 30 min, <=60 min); lock taken (HaloCEWii not on rig)" >> /c/tmp/wii-rig-schedule.txt
  python $W/b4push.py $RB/$pkg/$nm $nm $WII_HOST
  compare_tree b2_snap | cut -c1-120
  rm -rf $W/$id; mkdir -p $W/$id
  nohup powershell -NoProfile -ExecutionPolicy Bypass -File tools/run_staged_wii_hardware.ps1 -WiiHost $WII_HOST -DolPath $GAME -ExpectedBuild f175a89_11.07 -AllowDirty -Profile $prof -SoakMinutes 30 -Seed 42 -SoakRoutePrefix "$RB/$pkg/planned" -AutoloadName $nm -RunId $id -OutRoot $W/$id -LaunchAfterStage -Set "$setarg" "$@" > $W/$id-run.log 2>&1 &
  waitdone $id 300
  echo "--- restore after $id"; cycle_server | tail -1; cleanup_extras b2_snap | tail -3
  echo "2026-11-07 $(date +%H:%M) DONE CaveWii fix012-1104/B4 soak $id" >> /c/tmp/wii-rig-schedule.txt
}
soak b4_s2 split_anchor_6m s2-42 PlannedSoak42 "experimental.local_splitscreen=1,game.difficulty=0,lod.high_detail_radius=2,lod.far_view_distance=6" -RequireResidency
echo "S2 done"; rellock; getlock
soak b4_s3 split_dims_6m s3-42 PlannedSoak42S3 "experimental.local_splitscreen=1,game.difficulty=0,lod.high_detail_radius=2,lod.far_view_distance=6" -RequireResidency
echo SOAKS_DONE
