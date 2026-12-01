"""MAPSNAP: map_overbudget v2 rows (boost/cap instants, frame/VI ids, closing
partition) are journaled verbatim, never graded, never refresh liveness."""
import importlib.util,json,sys,tempfile
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools'))
spec=importlib.util.spec_from_file_location('mapsnap_collector',ROOT/'tools/wii_telemetry_server.py')
m=importlib.util.module_from_spec(spec);sys.modules[spec.name]=m;spec.loader.exec_module(m)
# The row keys the C formatter emits (hw_telemetry.c) are the ones tested here.
src=(ROOT/'source/platform/hw_telemetry.c').read_text()
for key in ('\\"v\\":2,','\\"clock_us\\":[','\\"boost\\":[','\\"frame\\":[','\\"vi\\":[',
            '\\"close\\":[','\\"close_spans\\":['):
    assert key in src,key
with tempfile.TemporaryDirectory() as td:
    c=m.Collector(m._selftest_args(Path(td),'c29','far_walk_6m',expected_build='mapsnap'))
    row=dict(event='map_overbudget',v=2,run_id='c29',seq=1,detect_seq=2,rzt=3001,
             world_time=107,dimension=0,x=1,z=-9,kind=0,first_part=0,predicted_pops=0,
             actual_pops=0,elapsed_us=52158,predicted_us=32000,reserve_us=777,actual_us=48418,
             update_us=100836,deadline_us=100000,phase_scope='through_unit',phase_valid=1,
             skipped=0,clock_us=[1052158,48418],boost=[1,1,60000,1,0,-52158,7,8,7842],
             frame=[900,902],vi=[1800,1803],close=[1,100836,48418,1],
             close_spans=[100576,0,0,0,0,0,260,0,0,0],boost_skips=0)
    before=(c.hb_count,c.done,c.last_hb,getattr(c,'failed',None))
    c.process(row)
    rows=[json.loads(x) for x in c.telemetry_path.read_text().splitlines()]
    assert rows[-1]==row
    assert before==(c.hb_count,c.done,c.last_hb,getattr(c,'failed',None))
    # A v1 row (build #4 tapes) is still journaled the same way.
    v1={k:v for k,v in row.items() if k not in ('clock_us','boost','frame','vi','close','close_spans')}
    v1['v']=1
    c.process(v1)
    rows=[json.loads(x) for x in c.telemetry_path.read_text().splitlines()]
    assert rows[-1]==v1
    for bad in (dict(row,run_id='stale'),):
        c.process(bad)
    assert len(c.telemetry_path.read_text().splitlines())==len(rows)
print('PASS map_overbudget v2 collector: journaled verbatim, v1 kept, no gate/liveness change')
