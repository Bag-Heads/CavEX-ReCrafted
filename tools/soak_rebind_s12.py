"""Bind an R5 native-proven route to a fresh named save and release stamp.

No device operation. Historical terrain and current native replay identities
stay distinct; build-stamp binding never certifies new terrain or Wii behavior.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import sys

JOB = Path('C:/tmp/cavex-jobs/fix012-1104/walkerfix')
REPO = Path(os.environ.get('CAVEWII_SOAK_REPO', str(Path(__file__).resolve().parents[1]))).resolve()
sys.path.insert(0, str(Path(__file__).resolve().parent))
from soak_rebind_proof import require_current
# Natural-save receipts derive their source identity from the planner checkout.
sys.path.insert(0, str(REPO/'tools'))
import plan_soak_route as p

PROOF = None


def sha256(path):
    digest = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(1024*1024), b''):
            digest.update(block)
    return digest.hexdigest()


def require_current_equivalence(frozen, entry, route_name):
    """Bind only the unchanged S1/S2 bytes replayed on this whole source tree."""
    if route_name not in ('s1-42', 's2-42'):
        raise ValueError('current equivalence covers only S1/S2')
    proof = require_current(PROOF)
    build_dir = Path(proof['directory'])/'native-build'
    result_dir = Path(proof['directory'])/'s12-equivalence'
    build = json.loads((build_dir/'build-identity.json').read_text())
    result = json.loads((result_dir/'result.json').read_text())
    sys.path.insert(0, str(JOB/'alternate25-prep'))
    import build_parser25 as bp
    current_files, current_digest = bp.source_set(REPO)
    if (p.generator_digest(REPO) != current_digest
            or build['full_product_source_digest'] != current_digest
            or build['full_product_source_files'] != current_files
            or result.get('status') != 'PASS'
            or result.get('cause') is not None
            or any(result.get(key) != current_digest for key in
                   ('fresh_native_source_sha256', 'current_source_before_sha256',
                    'current_source_after_sha256'))):
        raise ValueError('current whole source lacks matching S1/S2 native equivalence; rebuild and replay')
    exe = build_dir/'test_soak_r5_walk.exe'
    inputs = result['input_sha256']
    if (sha256(exe) != build['shadow_exe_sha256']
            or result['fresh_native_executable_sha256'] != sha256(exe)
            or inputs.get(str(exe)) != sha256(exe)
            or inputs.get(str(build_dir/'build-identity.json')) != sha256(build_dir/'build-identity.json')):
        raise ValueError('fresh native executable/build identity differs from equivalence receipt')
    for name, digest in entry['files'].items():
        if inputs.get(str(frozen/name)) != digest:
            raise ValueError('frozen route input absent from fresh equivalence: '+name)
    for name in ('s1-42', 's2-42'):
        manifest = frozen/name/'manifest.json'
        if inputs.get(str(manifest)) != sha256(manifest):
            raise ValueError('immutable S1/S2 manifest differs from fresh equivalence: '+name)
    actors = result['actors']
    for actor, count in enumerate((3003, 2133)):
        if (len(actors) != 2 or actors[actor].get('actor') != actor
                or actors[actor].get('status') != 'IDENTICAL_NATIVE_MOTION'
                or actors[actor].get('exit') != 0
                or actors[actor].get('compared_event_count') != count
                or actors[actor].get('expected_event_count') != count
                or actors[actor].get('log_sha256') != sha256(result_dir/f'actor{actor}.log')):
            raise ValueError('fresh S1/S2 motion comparison receipt or log changed')
    return current_digest, sha256(result_dir/'result.json')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--route', required=True)
    parser.add_argument('--build-id', required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--manifest', type=Path, default=JOB/'r5-frozen/manifest.json')
    parser.add_argument('--proof', type=Path, required=True)
    args = parser.parse_args()
    global PROOF
    PROOF = args.proof
    if not re.fullmatch(r'[A-Za-z0-9_.+-]{1,95}', args.build_id):
        raise ValueError('exact ASCII release build stamp required')
    frozen = (JOB/'r5-frozen').resolve()
    manifest_path = args.manifest.resolve(strict=True)
    if frozen not in manifest_path.parents:
        raise ValueError('manifest must be inside the frozen R5 package')
    manifest = json.loads(manifest_path.read_text())
    if manifest.get('schema') != 'WALKERFIX_R5_FROZEN1':
        raise ValueError('R5 frozen manifest required')
    entry = manifest['routes'][args.route]
    if entry.get('native_status') != 'PASS':
        raise ValueError('route has no frozen R5 native PASS')
    for name, digest in entry['files'].items():
        path = (frozen/name).resolve(strict=True)
        if frozen not in path.parents or sha256(path) != digest:
            raise ValueError('frozen artifact changed: '+name)
    routes = []
    for actor in entry['actors']:
        if any(actor[key] not in entry['files'] for key in
               ('json','controller','native_result','native_log','native_executable')):
            raise ValueError('actor bytes absent from frozen hashes')
        route = json.loads((frozen/actor['json']).read_text())
        text = (frozen/actor['controller']).read_text(encoding='ascii')
        expected = 'CWSOAK_ROUTE 1 {build_id} {seed} {player} {dimension} {seconds} {count}\n'.format(
            count=len(route['waypoints']), **route)
        expected += ''.join(f'{x} {y} {z}\n' for x,y,z in route['waypoints'])
        if text != expected:
            raise ValueError('frozen JSON/controller disagree')
        if (route['player'] != len(routes) or route['seconds'] != 1800
                or route['seed'] != entry['seed']):
            raise ValueError('frozen actor/duration/seed mismatch')
        receipt = json.loads((frozen/actor['native_result']).read_text())
        native_source = actor.get('native_source_sha256', entry['native_source_sha256'])
        result = receipt['generated_walk_result']
        stall = receipt['r5_stall_judge']
        interval = stall.get('max_observed_anchor_interval_ms')
        if (receipt.get('schema') != 'WALKERFIX_R5_NATIVE1'
                or receipt.get('r5_status') != 'PASS'
                or receipt.get('controller_sha256') != entry['files'][actor['controller']]
                or receipt.get('native_source_sha256') != native_source
                or receipt.get('native_log_sha256') != entry['files'][actor['native_log']]
                or receipt.get('native_executable_sha256') != entry['files'][actor['native_executable']]
                or stall.get('first_stalled_sample_ms') is not None
                or type(interval) is not int or not 0 <= interval <= 30000
                or result.get('status') != 'PASS'
                or result.get('actor') != route['player']
                or result.get('dimension') != route['dimension']
                or result.get('seed') != route['seed']
                or result.get('requested_seconds') != route['seconds']
                or result.get('observed_ms') != 1800000
                or result.get('measured_physics_calls') != 36000
                or result.get('controller_ended') is not True
                or result.get('failure') != ''):
            raise ValueError('native R5 receipt does not prove this actor/route duration')
        finals = []
        with (frozen/actor['native_log']).open(encoding='utf-8',errors='replace') as log:
            for line in log:
                try:
                    event = json.loads(line)
                except ValueError:
                    continue
                if isinstance(event,dict) and event.get('event') == 'generated_walk_result':
                    finals.append(event)
        if finals != [result]:
            raise ValueError('native receipt differs from its raw terminal evidence')
        routes.append((route,text,native_source))
    if len(routes) not in (1,2) or routes[0][0]['dimension'] != 0:
        raise ValueError('Overworld host and one or two actors required')
    # Fresh-empty saves support S1/S2. S3 needs its actual sealed portal fixture;
    # this binder must not replace that setup with a guessed arrival.
    if any(route['dimension'] != 0 for route,_,_ in routes):
        raise ValueError('separate-dimension route requires its sealed native setup save')
    current_source, equivalence_sha = require_current_equivalence(frozen, entry, args.route)
    output = p.checked_path(args.output)
    output.mkdir()
    prefix = output/'planned'
    for route,text,native_source in routes:
        old_stamp = route['build_id']
        route['build_id'] = args.build_id
        route['binding'] = dict(original_build_id=old_stamp,
            frozen_manifest_sha256=sha256(manifest_path),
            native_source_sha256=native_source,
            binding_source_sha256=current_source,
            current_equivalence_sha256=equivalence_sha,
            source_changed_since_native=current_source != native_source,
            scope='stamp/save binding only; native terrain and Wii proof are separate')
        header,body = text.split('\n',1)
        fields = header.split(); fields[2] = args.build_id
        (output/f'planned.p{route["player"]}.route').write_text(
            ' '.join(fields)+'\n'+body, encoding='ascii', newline='\n')
        (output/f'planned.p{route["player"]}.json').write_text(json.dumps(route,indent=2)+'\n')
    save = output/f'PlannedSoak{entry["seed"]}'
    receipt = p.write_start_save(routes[0][0],save)
    (output/'start-save.json').write_text(json.dumps(receipt,indent=2)+'\n')
    p.write_world_provenance(save,receipt,prefix,entry['seed'],args.build_id,
                             REPO,actors=len(routes))
    result = dict(prefix=str(prefix),save=str(save),autoload_name=save.name,
        seed=entry['seed'],actors=len(routes),seconds=1800,build_id=args.build_id,
        native_source_sha256=entry['native_source_sha256'],binding_source_sha256=current_source,
        current_equivalence_sha256=equivalence_sha,
        native_source_sha256_by_actor=[source for _,_,source in routes],
        source_changed_since_native=current_source != entry['native_source_sha256'],
        note='Stage this exact save through the booked, backed-up fixture procedure; binding is not Wii proof.')
    if p.generator_digest(REPO) != current_source:
        raise ValueError('whole source changed during binding; rebuild and replay')
    (output/'binding.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps(result))


if __name__ == '__main__':
    main()
