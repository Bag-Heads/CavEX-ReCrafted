"""Bind frozen S3 to an exact stamp and a new named original generated save.

The diagnostic setup receipt remains diagnostic. --execute only packages
verified bytes; it never claims native, simultaneous-world or Wii transfer.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile

JOB = Path('C:/tmp/cavex-jobs/fix012-1104/walkerfix')
FROZEN = JOB/'r5-frozen/s3-42'
REPO = Path(os.environ.get('CAVEWII_SOAK_REPO', str(Path(__file__).resolve().parents[1]))).resolve()
sys.path.insert(0,str(Path(__file__).resolve().parent))
sys.path.insert(0,str(JOB))
from soak_rebind_proof import require_current
# Natural-save receipts derive their source identity from the planner checkout.
sys.path.insert(0, str(REPO/'tools'))
import plan_soak_route as p

PROOF = None
from r5_s3_route_format import parse_route, rebind_route
from r5_s1_prepare import leases


def require(ok, why):
    if not ok:
        raise ValueError(why)


def sha(path):
    digest=hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda:stream.read(1024*1024),b''):
            digest.update(block)
    return digest.hexdigest()


def read(path):
    return json.loads(Path(path).read_text(encoding='utf-8-sig'))


def events(path,name):
    found=[]
    with Path(path).open(encoding='utf-8',errors='replace') as stream:
        for line in stream:
            try:
                row=json.loads(line)
            except ValueError:
                continue
            if isinstance(row,dict) and row.get('event')==name:
                found.append(row)
    return found


def validate():
    manifest=read(FROZEN/'manifest.json')
    require(manifest.get('schema')=='WALKERFIX_R5_S3_FROZEN1'
            and manifest.get('status')=='PASS' and manifest.get('seed')==42
            and manifest.get('profile')=='split_dims_6m'
            and manifest.get('original_prep_status')=='FAIL',
            'genuine frozen S3 manifest required')
    require_current(PROOF)
    # Validate frozen historical proof independently of the fresh equivalence.
    current_source=manifest['current_whole_source_sha256']
    native_build=read(FROZEN/'r5-s3-native-build07/build-identity.json')
    native_current=read(FROZEN/'r5-native-run11/build-identity.json')
    equivalence=read(FROZEN/'r5-native-equivalence09/result.json')
    sys.path.insert(0,str(JOB/'alternate25-prep'))
    import build_parser25 as bp
    current_files=native_build['full_product_source_files']
    checked_digest=native_build['full_product_source_digest']
    require(manifest.get('current_whole_source_sha256')==current_source
            and native_build['full_product_source_digest']==current_source
            and checked_digest==current_source
            and native_build['full_product_source_files']==current_files
            and native_current['full_product_source_digest']==current_source
            and native_current['full_product_source_files']==current_files
            and equivalence['status']=='PASS'
            and equivalence['fresh_native_source_sha256']==current_source
            and equivalence['current_source_before_sha256']==current_source
            and equivalence['current_source_after_sha256']==current_source
            and equivalence['fresh_native_executable_sha256']==native_current['shadow_exe_sha256']
            and equivalence['fresh_native_executable_sha256']==manifest['files']['r5-native-run11/test_soak_r5_walk.exe']
            and equivalence['input_sha256'][str(JOB/'r5-native-run11/test_soak_r5_walk.exe')]
                ==manifest['files']['r5-native-run11/test_soak_r5_walk.exe']
            and equivalence['input_sha256'][str(JOB/'r5-native-run11/build-identity.json')]
                ==manifest['files']['r5-native-run11/build-identity.json']
            and all(equivalence['input_sha256'][str(JOB/f'r5-frozen/{name}/manifest.json')]
                    == manifest['files'][f'r5-frozen/{name}/manifest.json']
                    for name in ('s1-42','s2-42'))
            and len(equivalence['actors'])==2
            and all(actor['actor']==index and actor['status']=='IDENTICAL_NATIVE_MOTION'
                    and actor['exit']==0
                    and actor['compared_event_count']==count
                    and actor['expected_event_count']==count
                    and actor['log_sha256']==manifest['files'][f'r5-native-equivalence09/actor{index}.log']
                    for index,(actor,count) in enumerate(zip(equivalence['actors'],(3003,2133)))),
            'bound source differs from frozen S1/S2 equivalence or S3 native build; rebuild and replay')
    for name,digest in manifest['files'].items():
        path=FROZEN/name
        require(not Path(name).is_absolute() and '..' not in Path(name).parts
                and path.resolve(strict=True).is_relative_to(FROZEN.resolve())
                and sha(path)==digest, 'frozen artifact drift: '+name)
    world=FROZEN/'r5-s3-run01/world'
    require(p.world_file_records(world)==manifest['world_files'],
            'original generated world bytes drift')
    prep=read(FROZEN/'r5-s3-run01/result.json')
    fixture=read(FROZEN/'r5-s3-run01/fixture.json')
    setup=read(FROZEN/'r5-s3-run01/setup.json')
    route=read(FROZEN/'r5-s3-route07/planned.json')
    handoff=read(FROZEN/'r5-s3-handoff-run14/result.json')
    native=read(FROZEN/'r5-s3-native-run07/result.json')
    reconciliation=read(FROZEN/'r5-s3-reconciliation01/result.json')
    require(prep['status']=='FAIL' and prep['diagnostic_completed'] is False
            and reconciliation['status']=='DIAGNOSTIC_RECEIPTS_VERIFIED_WITH_LEASE_FAILURE'
            and reconciliation['original_result_sha256']==manifest['files']['r5-s3-run01/result.json']
            and fixture['schema']=='CWSOAK_FIXTURE_DIAG1'
            and fixture['diagnostic_only'] is True
            and fixture['strict_fixture_accepted'] is False
            and fixture['natural'] is True and fixture['survival'] is True
            and fixture['save_payloads_persisted'] is True
            and setup['passed'] is True and setup['seed']==42
            and route['status']=='PREDECLARED_NOT_PROVEN'
            and route['full_s1_suffix_waypoints']==4754
            and handoff['status']=='NATIVE_S3_HANDOFF_PASS'
            and handoff['handoff_proven'] is True
            and handoff['live_handoff_source_digest']==current_source
            and native['status']=='NATIVE_S3_INDIVIDUAL_BODIES_PASS'
            and native['full_product_source_digest']==current_source
            and native['individual_body_only'] is True
            and native['simultaneous_world_proven'] is False,
            'frozen producer proof scope mismatch')
    require(handoff['setup_sha256']==manifest['files']['r5-s3-run01/setup.json']
            and handoff['route_sha256']==manifest['files']['r5-s3-route07/planned.json']
            and handoff['native_log_sha256']==manifest['files']['r5-s3-handoff-run14/native.log']
            and native['exact_across_sha256']==manifest['files']['r5-s3-run01/setup.json']
            and native['route_sha256']==manifest['files']['r5-s3-route07/planned.json']
            and native['native_sha256']==manifest['files']['r5-s3-native-build07/test_soak_r5_walk.exe']
            and len(events(FROZEN/'r5-s3-handoff-run14/native.log','s3_handoff_result'))==1,
            'frozen producer identity/raw handoff mismatch')
    points=[]
    for actor,dim in ((0,0),(1,-1)):
        source=FROZEN/f'r5-s3-route07/planned.p{actor}.route'
        header,body,marker,_,trailer=parse_route(source)
        require(header[3:]==[b'42',str(actor).encode(),str(dim).encode(),b'1800',str(len(body)).encode()]
                and (marker is None if actor==0 else marker==route['guest_loop_start_index']),
                'frozen route identity/point mismatch')
        terminal=events(FROZEN/f'r5-s3-native-run07/actor{actor}.log','generated_walk_result')
        initial=events(FROZEN/f'r5-s3-native-run07/actor{actor}.log','generated_walk_initial')
        require(terminal==[native[f'actor{actor}']['result'][0]]
                and initial==native[f'actor{actor}']['initial']
                and native[f'actor{actor}']['log_sha256']==manifest['files'][f'r5-s3-native-run07/actor{actor}.log']
                and terminal[0]['status']=='PASS' and terminal[0]['failure']==''
                and terminal[0]['observed_ms']==1800000
                and terminal[0]['measured_physics_calls']==36000
                and terminal[0]['controller_ended'] is True,
                'frozen raw native terminal mismatch')
        points.append((header,body,trailer))
    original=(FROZEN/'r5-frozen/s1-42/planned.p0.route').read_text(encoding='ascii').splitlines()[1:]
    require(len(original)==4754
            and [f'{x} {y} {z}' for x,y,z in points[0][1][-4754:]]==original,
            'frozen original S1 suffix missing')
    require(len(manifest['visited_ow_biomes'])>=3
            and len(manifest['planned_ow_biomes'])>=3
            and all(distance>=1000 for distance in
                    manifest['host_outward_blocks_by_declared_spawn'].values())
            and len(manifest['nether_visited_witnesses'])>=2,
            'frozen movement diversity proof missing')
    return manifest,world,points


def emit_world(directory,prefix,build_id,files):
    """Audited R5 diagnostic-origin emitter; exact normal CWSOAK_WORLD bytes.

    This does not call the production emitter, whose strict receipt schema
    correctly rejects CWSOAK_FIXTURE_DIAG1. Never change or forge that gate.
    """
    directory=p.world_ancestors(directory)
    leaf=p.world_component(directory.name,leaf=True)
    routes=[Path(str(prefix)+f'.p{i}.route') for i in (0,1)]
    output=Path(str(prefix)+'.world')
    p.check_output_paths((output,),routes)
    p.outside_trees((output,*routes),(directory,))
    require(not output.exists(), 'world companion output already exists')
    require(p.world_file_records(directory)==files, 'bound save bytes changed')
    route_records=[p.world_file_record(path) for path in routes]
    for actor,path in enumerate(routes):
        with p.world_read_file(path) as stream:
            header=stream.readline(1024).split()
        require(header[:6]==[b'CWSOAK_ROUTE',b'1',build_id.encode(),b'42',str(actor).encode(),
                              (b'0' if actor==0 else b'-1')]
                and len(header)==8 and header[6]==b'1800',
                'bound route header mismatch')
    text=f'CWSOAK_WORLD 1 {build_id} 42 {leaf.hex()} 2 {len(files)}\n'
    text+=''.join(f'{actor} {record["sha256"]}\n'
                  for actor,record in enumerate(route_records))
    text+=''.join(f'{name.encode("ascii").hex()} {record["size"]} {record["sha256"]}\n'
                  for name,record in files.items())
    encoded=text.encode('ascii')
    require(len(encoded)<=p.WORLD_BYTES,'world companion exceeds8MiB')
    descriptor,temporary=tempfile.mkstemp(prefix='.cw-world-',dir=output.parent)
    try:
        with os.fdopen(descriptor,'wb') as stream:
            stream.write(encoded)
            stream.flush()
            os.fsync(stream.fileno())
        require(p.world_file_records(directory)==files
                and [p.world_file_record(path) for path in routes]==route_records,
                'bound inputs changed before companion publication')
        if os.name=='nt':
            os.rename(temporary,output)
        else:
            os.link(temporary,output)
            os.unlink(temporary)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)
    require(p.world_file_records(directory)==files
            and [p.world_file_record(path) for path in routes]==route_records,
            'bound inputs changed during companion emission')
    return output


def bind(args):
    manifest,source,points=validate()
    output=p.checked_path(args.output)
    require(output.is_relative_to(JOB.resolve())
            and not output.is_relative_to(FROZEN.resolve())
            and not output.exists(),
            'binding output must be a new job-only path outside frozen evidence')
    output.mkdir()
    save=output/'PlannedSoak42S3'
    shutil.copytree(source,save)
    require(p.world_file_records(save)==manifest['world_files'],
            'bound save differs from original generated world')
    prefix=output/'planned'
    for actor,(header,body,trailer) in enumerate(points):
        path=Path(str(prefix)+f'.p{actor}.route')
        with path.open('xb') as stream:
            stream.write(rebind_route(header,trailer,args.build_id))
    companion=emit_world(save,prefix,args.build_id,manifest['world_files'])
    native_identity=read(FROZEN/'r5-s3-native-prep07/identity-v3.json')
    current_source=p.generator_digest(REPO)
    require(current_source==require_current(PROOF)['source_digest'],
            'whole source changed during binding')
    result=dict(schema='WALKERFIX_R5_S3_BIND1',build_id=args.build_id,
        frozen_manifest_sha256=sha(FROZEN/'manifest.json'),
        save=save.name,save_origin='original pre-setup generated seed42 world',
        source_world_files=manifest['world_files'],
        route_sha256=[sha(Path(str(prefix)+f'.p{i}.route')) for i in (0,1)],
        companion_sha256=sha(companion),
        native_source_sha256=native_identity['canonical_sha256'],
        historical_generator_source_sha256=read(FROZEN/'r5-s3-run01/result.json')['source_digest'],
        binding_generator_source_sha256=current_source,
        current_equivalence_sha256=sha(PROOF),
        source_changed_since_historical_generation=(current_source!=read(FROZEN/'r5-s3-run01/result.json')['source_digest']),
        scope='stamp/save packaging only; native, simultaneous-world and Wii transfer unproven')
    require(p.generator_digest(REPO)==current_source,
            'whole source changed during companion binding')
    with (output/'binding.json').open('x',encoding='utf-8',newline='\n') as stream:
        json.dump(result,stream,indent=2)
        stream.write('\n')
    print(json.dumps({'status':'BOUND','binding':str(output/'binding.json'),
                      'save':str(save),'companion':str(companion)}))


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--execute',action='store_true')
    parser.add_argument('--build-id',required=True)
    parser.add_argument('--output',type=Path,required=True)
    parser.add_argument('--proof', type=Path, required=True)
    args=parser.parse_args()
    global PROOF
    PROOF=args.proof
    require(bool(re.fullmatch(r'[A-Za-z0-9_.+-]{1,95}',args.build_id)),
            'exact ASCII release stamp required')
    if not args.execute:
        print('INERT: --execute required; no binding or runner claim')
        return
    with leases():
        bind(args)


if __name__=='__main__':
    main()
