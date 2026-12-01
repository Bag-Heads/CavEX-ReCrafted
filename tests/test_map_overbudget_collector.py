"""MAPOB: accepted/journaled, unknown fields preserved, zero grading effects."""
import importlib.util,json,sys,tempfile
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools'))
spec=importlib.util.spec_from_file_location('mapob_collector',ROOT/'tools/wii_telemetry_server.py')
m=importlib.util.module_from_spec(spec);sys.modules[spec.name]=m;spec.loader.exec_module(m)
with tempfile.TemporaryDirectory() as td:
 c=m.Collector(m._selftest_args(Path(td),'c18','far_walk_6m',expected_build='build4'))
 row=dict(event='map_overbudget',v=1,run_id='c18',seq=3037,rzt=3001,world_time=107,
  dimension=0,x=1,z=-9,kind=0,predicted_pops=0,actual_pops=0,elapsed_us=52158,
  predicted_us=32000,reserve_us=777,actual_us=48418,update_us=100836,deadline_us=100000,
  future_field={'unknown':'preserved'},skipped=0)
 # Explicit dispatch is required; unknown rows otherwise happen to get journaled.
 assert 'if kind == "map_overbudget":' in (ROOT/'tools/wii_telemetry_server.py').read_text()
 before=(c.hb_count,c.done,c.last_hb)
 c.process(row)
 rows=[json.loads(x) for x in c.telemetry_path.read_text().splitlines()]
 assert rows[-1]==row
 assert before==(c.hb_count,c.done,c.last_hb)
 for bad in (dict(row,run_id='stale'),{k:v for k,v in row.items() if k!='run_id'}):c.process(bad)
 assert len(c.telemetry_path.read_text().splitlines())==len(rows)
 print('PASS map_overbudget collector: journal, identity, extra fields, no gate/liveness change')
