"""Offline duration/route/collector integration; never connects to a rig."""
import sys, tempfile, unittest, math, subprocess, shutil
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1]/'tools'))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import wii_telemetry_server as srv
from soak_distance import SoakDistance

class SoakTests(unittest.TestCase):
 def test_default_tables_unchanged(self):
  for profile, seconds in [('far_walk_6m',360),('split_anchor_6m',360),('split_dims_6m',360),('mp_lan_walk_10m',600),('perf_stress_5m',300),('save_reload_3m',210)]:
   self.assertEqual(srv.PROFILES[profile]['duration'], seconds)
 def test_parser_duration(self):
  a=srv.parse_collector_args(['--profile','far_walk_6m','--soak-minutes','30'])
  self.assertEqual(a.duration,1800)
 def test_parser_refuses_conflicts(self):
  for flags in [ ['--profile','far_walk_6m','--soak-minutes','9'], ['--profile','far_walk_6m','--soak-minutes','10'], ['--profile','heartbeat_selftest','--soak-minutes','30'], ['--profile','save_reload_3m','--soak-minutes','30'], ['--profile','far_walk_6m','--soak-minutes','30','--duration','360'] ]:
   with self.assertRaises(SystemExit): srv.parse_collector_args(flags)
 def route(self, profile, position):
  d=SoakDistance(profile,1800)
  for t in range(1801):
   x,z=position(t)
   d.note(dict(up_ms=t*1000,x=x,z=z,gx=x,gz=z,dims_active=True,anchor_measuring=True,anchor_sep=256,dim_v0=0,dim_v1=-1,dims_phase="across"))
  return d
 def test_outward(self):
  self.assertIsNone(self.route('mp_lan_walk_10m',lambda t:(0,3*t)).complete_error())
 def test_circle_refused(self):
  self.assertIsNotNone(self.route('mp_lan_walk_10m',lambda t:(40*math.sin(t/20),40*math.cos(t/20))).complete_error())
 def test_far_soak_keeps_going_outward(self):
  self.assertIsNone(self.route('far_walk_6m',lambda t:(0,3*t)).complete_error())
 def test_stall_before_return_refused(self):
  self.assertIsNotNone(self.route('far_walk_6m',lambda t:(0,t if t<600 else 600 if t<900 else 1500-t)).complete_error())
 def test_jittered_stall_before_return_refused(self):
  d=SoakDistance('far_walk_6m',1800)
  for t in range(1801):
   age=t+(0.4 if 300<=t<600 else 0.8 if 600<=t<900 else 0.2 if t>=900 else 0)
   z=t if t<600 else 600 if t<900 else 600*(1800-t)/900
   d.note(dict(up_ms=int(age*1000),x=0,z=z))
  self.assertIsNotNone(d.complete_error())
 def test_eleven_minute_boundary_slack(self):
  d=SoakDistance('far_walk_6m',660)
  for t in range(659):d.note(dict(up_ms=t*1000,x=0,z=3*t,dim_v0=0))
  self.assertIsNone(d.complete_error())
 def test_duplicate_completion_after_deadline_is_not_extra_route(self):
  d=self.route('far_walk_6m',lambda t:(0,3*t))
  d.note(dict(up_ms=1800200,x=0,z=5400,dim_v0=0))
  self.assertIsNone(d.complete_error())
 def test_r5_return_walk_allowed(self):
  self.assertIsNone(self.route('far_walk_6m',lambda t:(0,3*t if t<900 else 3*(1800-t))).complete_error())
 def test_r5_nether_loop_allowed(self):
  self.assertIsNone(self.route('split_dims_6m',lambda t:(40*math.sin(t/20),40*math.cos(t/20))).complete_error())
 def test_anchor_separation(self):
  d=SoakDistance('split_anchor_6m',1800)
  d.note(dict(up_ms=0,x=0,z=0,anchor_measuring=True,anchor_sep=128))
  self.assertIn('separation',d.complete_error())
 def test_short_stall_inside_good_window_fails(self):
  d=self.route('mp_lan_walk_10m',lambda t:(0,4*(t if t<400 else 400 if t<470 else t-70)))
  self.assertIn('stall',d.complete_error())
 def test_slow_drift_is_not_walking(self):
  d=self.route('mp_lan_walk_10m',lambda t:(0,0.5*t))
  self.assertIsNotNone(d.complete_error())
 def test_dimension_switch_never_counts_portal_offset(self):
  d=SoakDistance('split_dims_6m',1800)
  for t in range(1801):
   dim=0 if t<100 else -1
   z=8000 if dim==0 else 1000
   d.note(dict(up_ms=t*1000,x=0,z=0,gx=0,gz=z,dim_v0=-1 if dim==0 else 0,dim_v1=dim,
               dims_active=True,dims_phase='host_trip' if dim==0 else 'across',anchor_measuring=True))
  r=d.report()
  self.assertEqual(r['players']['1']['0']['max_displacement_blocks'],0)
  self.assertEqual(r['players']['1']['-1']['max_displacement_blocks'],0)
  self.assertEqual(r['max_displacement_blocks'],0)
  self.assertEqual(r['status'],'FAIL')
 def test_reentry_starts_new_segment(self):
  d=SoakDistance('mp_lan_walk_10m',1800)
  for t in range(1801):
   dim=-1 if 600<=t<700 else 0
   z=3*t+(10000 if t>=700 else 0)
   d.note(dict(up_ms=t*1000,x=0,z=z,dim_v0=dim))
  r=d.report()
  self.assertLess(r['players']['0']['0']['max_displacement_blocks'],4000)
  self.assertEqual(r['players']['0']['0']['segments'],2)
 def test_wrong_way_dimensions_do_not_qualify(self):
  d=SoakDistance('split_dims_6m',1800)
  for t in range(1801):
   d.note(dict(up_ms=t*1000,x=0,z=0,gx=0,gz=4*t,dim_v0=-1,dim_v1=0,
               dims_active=True,dims_phase='timeout',anchor_measuring=True))
  self.assertEqual(d.report()['status'],'FAIL')
 def test_both_players_and_dimensions_reported(self):
  d=self.route('split_dims_6m',lambda t:(0,3*t))
  r=d.report()
  self.assertEqual(r['status'],'PASS')
  self.assertEqual(r['players']['0']['0']['max_displacement_blocks'],5400)
  self.assertEqual(r['players']['1']['-1']['max_displacement_blocks'],5400)
 def test_missing_mp_dimension_fails_closed(self):
  d=SoakDistance('mp_lan_walk_10m',1800)
  d.note(dict(up_ms=0,x=0,z=0))
  self.assertIn('dimension',d.complete_error())
 def collector(self, root, soak=True):
  return srv.Collector(srv._selftest_args(Path(root),'soak','perf_stress_5m',soak_minutes=30 if soak else 0,duration=1800))
 def test_collector_leak_blocks_pass(self):
  with tempfile.TemporaryDirectory() as td:
   c=self.collector(td)
   for t in range(1801):
    c.leak_judge.note(dict(event='heartbeat',up_ms=t*1000,mem1_free_kb=20000-t,mem2_free_kb=20000,heap_free_kb=20000))
   c.pass_('synthetic finish')
   self.assertEqual(c.failure_class,'soak_evidence_failed')
   self.assertIsNone(c.pass_reason)
 def test_collector_no_samples_blocks_pass(self):
  with tempfile.TemporaryDirectory() as td:
   c=self.collector(td);c.pass_('synthetic finish')
   self.assertEqual(c.failure_class,'soak_evidence_failed')
 def test_collector_flat_pass_preserves_default(self):
  with tempfile.TemporaryDirectory() as td:
   c=self.collector(td)
   self.assertEqual(c.profile['duration'],1800)
   self.assertEqual(srv.PROFILES['perf_stress_5m']['duration'],300)
   from test_leak_judge import heartbeat, note
   for t in range(1801):note(c.leak_judge,heartbeat(t,20000))
   c.pass_('synthetic finish')
   self.assertEqual(c.pass_reason,'synthetic finish')
   c.write_result()
   import json
   report=json.loads((Path(td)/'PASS.json').read_text())
   self.assertEqual(report['soak_leak']['status'],'PASS')
 def test_collector_actual_heartbeat_ingestion(self):
  with tempfile.TemporaryDirectory() as td:
   c=self.collector(td)
   c.process(dict(event='heartbeat',run_id='soak',profile='perf_stress_5m',build_id='abc_06.27',tick=0,up_ms=0,mem1_free_kb=10000,mem2_free_kb=10000,heap_free_kb=10000))
   self.assertEqual(c.leak_judge.heartbeats,1)
 def test_default_no_leak_gate(self):
  with tempfile.TemporaryDirectory() as td:
   c=self.collector(td,False);self.assertIsNone(c.leak_judge)
 @unittest.skipUnless(shutil.which('powershell'),'powershell.exe is not available on this host')
 def test_powershell_forwarding_and_validation(self):
  repo=Path(__file__).resolve().parents[1]
  for file in ('run_wii_hardware.ps1','run_staged_wii_hardware.ps1','stage_wii_dol.ps1','collect_staged_wii.ps1'):
   s=(repo/'tools'/file).read_text()
   self.assertIn('Assert-SoakOptions -Profile $Profile -Minutes $SoakMinutes',s)
  script=". './tools/soak_options.ps1'; Assert-SoakOptions -Profile far_walk_6m -Minutes 30; if((Get-SoakDuration -Minutes 30 -DefaultSeconds 360) -ne 1800){exit 1}; try { Assert-SoakOptions -Profile heartbeat_selftest -Minutes 30; exit 2 } catch {}; try { Assert-SoakOptions -Profile save_reload_3m -Minutes 30; exit 3 } catch {}; exit 0"
  r=subprocess.run(['powershell','-NoProfile','-Command',script],cwd=repo,capture_output=True,text=True)
  self.assertEqual(r.returncode,0,r.stdout+r.stderr)

if __name__=='__main__':unittest.main()
