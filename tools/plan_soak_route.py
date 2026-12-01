#!/usr/bin/env python3
"""Plan conservative survival walks on captured, populated CaveWii terrain.

No terrain edits, seed search, swimming or flight. Capture with dump_soak_terrain;
this tool considers all four headings FROM the requested start and ranks viable
routes by diversity, never flatness. A failed diversity gate produces no route.
Beta citations: EntityPlayer.java:152 (0.6 x 1.8 body), EntityLiving.java:67
(stepHeight .5; a one-block ascent requires JUMP), :660 (.42 jump), :fall
(ceil(distance-3) damage). Full cube routes conservatively exclude partial blocks.
"""
import argparse
import contextlib
import os
import stat
import tempfile
from collections import Counter
import hashlib
import heapq
import json
import math
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
from soak_process import run_helper, available_memory, HEADROOM

MAGIC = b'CWSOAK1\0'
HEADER = struct.Struct('<8sqiiiiiI')
CHUNK_BYTES = 8 + 32768 + 256
# BlockPortal.java:getCollisionBoundingBoxFromPool returns null. A captured
# existing portal can be exited with ordinary walking during setup.
PASSABLE = frozenset((0, 6, 31, 32, 37, 38, 39, 40, 78, 90))
SUPPORT = frozenset((1, 2, 3, 4, 7, 12, 13, 14, 15, 16, 21, 24, 48, 49,
                     56, 73, 74, 80, 82, 87))
HAZARDS = frozenset((10, 11, 51, 81))
FEATURES = ('forest', 'shore', 'desert', 'snow', 'cave_or_overhang')
MIN_BIOMES, MIN_HEIGHT_RANGE = 4, 16
MIN_BLOCKS_PER_SECOND = 2.0
# Measured conservative planner primitives from WALKERFIX time-cost-primitives.json:
# flat/up1/down1/down2/down3. This is a search estimate, not a physics change or
# a traversal guarantee; turns, braking, phase and pacing are non-additive.
PRIMITIVE_TICKS = {0: 6, 1: 9, -1: 10, -2: 12, -3: 14}


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def planner_digest():
    directory = Path(__file__).resolve().parent
    names = ('plan_soak_route.py','soak_distance.py','soak_process.py')
    return hashlib.sha256(''.join(name+':'+sha256(directory/name)+'\n' for name in names).encode()).hexdigest()


PLANNER_SHA256 = sha256(__file__)
PLANNER_BUNDLE_SHA256 = planner_digest()


def verify_planner_source():
    if planner_digest() != PLANNER_BUNDLE_SHA256:
        raise ValueError('planner/judge source changed after import; rerun frozen sources')


def rank_survey(survey, target, width=160):
    """Rank candidate starts/headings for one FIXED seed by biome variety.
    Climate samples guide capture selection only; none certifies walkability.
    Every candidate is a real-world corridor; there is no flatness term.
    """
    if survey.get('schema') != 'CWSOAK_SURVEY1' or survey.get('population') is not False:
        raise ValueError('expected a climate-only native survey')
    stride = survey['stride']
    samples = {(x, z): biome for x, z, biome in survey['samples']}
    xs = sorted({x for x, _ in samples})
    zs = sorted({z for _, z in samples})
    extent = math.ceil(target/stride)*stride
    candidates = []
    for hx, hz in ((1,0),(-1,0),(0,1),(0,-1)):
        for x in xs[::2]:
            for z in zs[::2]:
                if (x+hx*extent,z+hz*extent) not in samples:
                    continue
                counts = Counter()
                for along in range(0, extent+1, stride):
                    for lateral in (-stride,0,stride):
                        biome = samples.get((x+hx*along-hz*lateral,z+hz*along+hx*lateral))
                        if biome:
                            counts[biome] += 1
                # Desert/snow make the required variety possible; a later
                # full-population/path witness gate still has to prove it.
                if 8 not in counts or not ({7,10,11} & counts.keys()):
                    continue
                score = (len(counts),min(counts.values()),
                         sum(counts.get(b,0) for b in (7,10,11)),counts[8])
                end = (x+hx*(extent+64),z+hz*(extent+64))
                half = width//2
                bounds = (min(x,end[0])-half,min(z,end[1])-half,
                          max(x,end[0])+half,max(z,end[1])+half)
                candidates.append(dict(score=score,start_xz=(x,z),heading=(hx,hz),
                    sampled_biomes=dict(counts),chunk_bounds=tuple(v//16 for v in bounds)))
    candidates.sort(key=lambda c:c['score'], reverse=True)
    return dict(schema='CWSOAK_CORRIDORS1', seed=survey['seed'],
                selection='biome diversity only; no height or flatness term',
                population=False, target=target, candidates=candidates[:20])


def generator_digest(repo):
    repo = Path(repo)
    # Population calls block/light/session code and textual .inc files outside
    # worldgen. Bind all native source inputs rather than an incomplete subset.
    paths = sorted([path for path in (repo/'source').rglob('*')
                    if path.suffix in ('.c', '.h', '.inc')]
                   + [repo/'tools/soak_terrain.c'],
                   key=lambda p: p.relative_to(repo).as_posix())
    lines = ''.join(p.relative_to(repo).as_posix()+':'+sha256(p)+'\n' for p in paths)
    return hashlib.sha256(lines.encode('utf-8')).hexdigest()


def validate_manifest(terrain, manifest, repo, capture_path=None, sealed=True):
    bounds = [terrain.bounds[0]//16, terrain.bounds[1]//16,
              terrain.bounds[2]//16, terrain.bounds[3]//16]
    if (manifest.get('schema') != 'CWSOAK1' or manifest.get('seed') != terrain.seed
        or manifest.get('dimension') != terrain.dimension or manifest.get('bounds') != bounds
        or manifest.get('chunks') != len(terrain.chunks) or manifest.get('halo') != 1
        or manifest.get('load_order') != 'x-major,z-minor'
        or manifest.get('population') != 'server_world_load_chunk automatic 2x2 quadrants'
        or manifest.get('tile_entity_tables_initialized') is not True
        or manifest.get('light_drain') is not True or manifest.get('simulation_ticks') != 0):
        raise ValueError('capture/manifest identity or complete-population mismatch')
    if manifest.get('generator_source_sha256') != generator_digest(repo):
        raise ValueError('capture generator build is stale: source digest mismatch')
    if sealed and (capture_path is None or manifest.get('terrain_sha256') != sha256(capture_path)):
        raise ValueError('terrain bytes differ from sealed capture manifest')


def capture(helper, seed, dimension, bounds, terrain_path, manifest_path, scratch, repo,
            resident_budget=4096, resource_baseline=None):
    """Run the native provider once; publish a hash seal only after success."""
    paths = [Path(p).resolve() for p in (terrain_path, manifest_path, scratch)]
    if len({str(p).casefold() for p in paths}) != 3 or any(p.exists() for p in paths):
        raise ValueError('capture paths must be distinct and new')
    before = generator_digest(repo)
    helper_hash = sha256(helper)
    resource_path = Path(str(paths[1])+'.resources.json')
    check_output_paths((*paths, resource_path), (helper,))
    baseline = json.loads(Path(resource_baseline).read_text()) if resource_baseline else None
    resource = run_helper([str(Path(helper).resolve()), '--resident-budget', str(resident_budget), str(seed), str(dimension),
                             *(str(v) for v in bounds), str(paths[0]), str(paths[1]),
                             str(paths[2])], resource_path, resident_budget, baseline)
    terrain = Terrain(paths[0])
    manifest = json.loads(paths[1].read_text(encoding='utf-8-sig'))
    validate_manifest(terrain, manifest, repo, sealed=False)
    if before != generator_digest(repo) or helper_hash != sha256(helper):
        raise ValueError('source/helper changed during capture')
    resource.update(resident_high_water=manifest['resident_high_water'],
                    helper_sha256=helper_hash, generator_source_sha256=before)
    resource_path.write_text(json.dumps(resource, indent=2)+'\n')
    manifest.update(terrain_sha256=sha256(paths[0]), helper_sha256=helper_hash)
    manifest['resource_receipt_sha256'] = sha256(resource_path)
    paths[1].write_text(json.dumps(manifest, indent=2)+'\n', encoding='utf-8')
    return terrain, manifest


def checked_path(path):
    """Check lexical components before resolve can hide a Windows junction."""
    path = Path(path).absolute()
    if any(part.is_symlink() or part.is_junction() for part in (path, *path.parents)):
        raise ValueError('save paths cannot contain links/junctions')
    return path.resolve()


def outside_trees(outputs, roots):
    roots = [checked_path(root) for root in roots]
    for output in outputs:
        path = checked_path(output)
        if any(path == root or root in path.parents for root in roots):
            raise ValueError('outputs must remain outside saved worlds')


def save_hashes(directory):
    """Seal complete production saves, including both dimensions and TE payloads."""
    root = checked_path(directory)
    result = {}
    for path in sorted(root.rglob('*')):
        if path.is_symlink() or path.is_junction():
            raise ValueError('save cannot contain links/junctions')
        if path.is_file() and path.relative_to(root).as_posix() != 'CWSOAK_OWNED_CLONE':
            result[path.relative_to(root).as_posix()] = sha256(path)
    if 'level.dat' not in result:
        raise ValueError('save has no primary level.dat')
    return result


def make_portal_fixture(helper, seed, start, rng_seed, directory, manifest_path,
                        build_id, repo, resident_budget=4096, resource_baseline=None):
    """Create a NEW production saved fixture; no actors are moved to route origins."""
    directory, manifest_path = Path(directory), Path(manifest_path)
    resource_path = Path(str(manifest_path)+'.resources.json')
    check_output_paths((directory, manifest_path, resource_path), (helper,))
    checked_path(directory)
    outside_trees((manifest_path, resource_path), (directory,))
    if directory.exists() or manifest_path.exists():
        raise ValueError('fixture outputs must be new')
    before, helper_hash = generator_digest(repo), sha256(helper)
    baseline = json.loads(Path(resource_baseline).read_text()) if resource_baseline else None
    resource = run_helper([str(Path(helper).resolve()), '--resident-budget', str(resident_budget),
        '--fixture', str(seed), *map(str, start), str(rng_seed), str(directory.resolve()),
        str(manifest_path.resolve())], resource_path, resident_budget, baseline)
    manifest = json.loads(manifest_path.read_text())
    if (manifest.get('schema') != 'CWSOAK_FIXTURE1' or manifest.get('seed') != seed
        or manifest.get('generator_source_sha256') != before
        or manifest.get('natural') is not True or manifest.get('save_payloads_persisted') is not True
        or generator_digest(repo) != before or sha256(helper) != helper_hash):
        raise ValueError('fixture identity or production save verification failed')
    resource.update(resident_high_water=manifest['resident_high_water'],
                    helper_sha256=helper_hash, generator_source_sha256=before)
    resource_path.write_text(json.dumps(resource, indent=2)+'\n')
    manifest.update(seal='SHA256', build_id=build_id, helper_sha256=helper_hash,
        save_files=save_hashes(directory), resource_receipt_sha256=sha256(resource_path))
    manifest_path.write_text(json.dumps(manifest, indent=2)+'\n')
    return manifest


def clone_fixture(directory, manifest, destination, seed, build_id, repo):
    """Mutating native load is allowed only on this new, provenance-checked copy."""
    before = save_hashes(directory)
    checked_path(destination)
    if (Path(directory)/'CWSOAK_OWNED_CLONE').exists():
        raise ValueError('original fixture cannot carry an ownership marker')
    if (manifest.get('seal') != 'SHA256' or manifest.get('seed') != seed
        or manifest.get('build_id') != build_id or manifest.get('save_files') != before
        or manifest.get('generator_source_sha256') != generator_digest(repo)):
        raise ValueError('saved fixture seed/build/source/file mismatch')
    destination = Path(destination)
    if destination.exists():
        raise ValueError('clone destination must be new')
    # Parent/child aliases cannot become recursive copies.
    source = Path(directory).resolve()
    if source == destination.resolve() or source in destination.resolve().parents:
        raise ValueError('clone must be outside original fixture')
    shutil.copytree(source, destination)
    if save_hashes(directory) != before or save_hashes(destination) != before:
        raise ValueError('save changed during cloning')
    marker = destination/'CWSOAK_OWNED_CLONE'
    with marker.open('x', encoding='ascii', newline='\n') as stream:
        stream.write(f'CWSOAK_OWNED_CLONE 1 {seed} {generator_digest(repo)}\n')
    return before


def capture_saved(helper, original, original_manifest, clone, seed, build_id, dimension,
                  bounds, terrain_path, manifest_path, repo, resident_budget=4096,
                  resource_baseline=None, previous_manifest=None):
    """Mutate only an admitted clone; later dimensions require its prior seal."""
    def read_receipt(path):
        world_ancestors(path)
        with world_read_file(path) as stream:
            raw = stream.read(WORLD_BYTES+1)
        if len(raw) > WORLD_BYTES:
            raise ValueError('saved receipt exceeds8MiB')
        value = json.loads(raw)
        if not isinstance(value, dict):
            raise ValueError('saved receipt must be an object')
        return value, hashlib.sha256(raw).hexdigest()

    original_full = world_file_records(original)
    if 'CWSOAK_OWNED_CLONE' in original_full:
        raise ValueError('original fixture cannot carry a clone ownership marker')
    original_before = {name: record['sha256'] for name, record in original_full.items()}
    identity, original_sha = read_receipt(original_manifest)
    before = generator_digest(repo)
    if (identity.get('seal') != 'SHA256' or identity.get('seed') != seed or identity.get('build_id') != build_id
        or identity.get('schema') != 'CWSOAK_FIXTURE1' or identity.get('natural') is not True
        or identity.get('save_payloads_persisted') is not True
        or identity.get('save_files') != original_before
        or identity.get('generator_source_sha256') != before):
        raise ValueError('original fixture identity mismatch')
    clone = checked_path(clone)
    if clone == checked_path(original) or checked_path(original) in clone.parents:
        raise ValueError('capture-save requires a separately owned clone')
    expected = f'CWSOAK_OWNED_CLONE 1 {seed} {before}\n'.encode('ascii')
    marker_record = dict(size=len(expected), sha256=hashlib.sha256(expected).hexdigest())
    clone_before = world_file_records(clone)
    if clone_before.get('CWSOAK_OWNED_CLONE') != marker_record:
        raise ValueError('capture-save clone marker mismatch')
    previous_sha = None
    if previous_manifest is None:
        admitted = dict(original_full, CWSOAK_OWNED_CLONE=marker_record)
    else:
        previous, previous_sha = read_receipt(previous_manifest)
        if (previous.get('schema') != 'CWSOAK1' or previous.get('seal') != 'SHA256'
            or previous.get('seed') != seed or previous.get('build_id') != build_id
            or previous.get('natural') is not True or previous.get('save_payloads_persisted') is not True
            or previous.get('generator_source_sha256') != before
            or previous.get('original_manifest_sha256') != original_sha
            or previous.get('save_files') != {name: record['sha256'] for name, record in clone_before.items()
                                             if name != 'CWSOAK_OWNED_CLONE'}):
            raise ValueError('previous natural saved-capture receipt identity mismatch')
        admitted = previous.get('save_files_full')
    if clone_before != admitted:
        raise ValueError('input clone differs from admitted original/previous complete payload set')
    terrain_path, manifest_path = Path(terrain_path), Path(manifest_path)
    resource_path = Path(str(manifest_path)+'.resources.json')
    receipt_inputs = (original_manifest,) + ((previous_manifest,) if previous_manifest is not None else ())
    check_output_paths((terrain_path, manifest_path, resource_path), (*receipt_inputs, helper))
    outside_trees((terrain_path, manifest_path, resource_path), (original, clone))
    if terrain_path.exists() or manifest_path.exists():
        raise ValueError('capture outputs must be new')
    helper_hash = sha256(helper)
    baseline = json.loads(Path(resource_baseline).read_text()) if resource_baseline else None
    def assert_inputs():
        if (world_file_records(original) != original_full
            or read_receipt(original_manifest)[1] != original_sha
            or (previous_manifest is not None and read_receipt(previous_manifest)[1] != previous_sha)):
            raise ValueError('immutable original/previous receipt changed; refusing saved capture')
    assert_inputs()
    if (world_file_records(clone) != clone_before or generator_digest(repo) != before
        or sha256(helper) != helper_hash):
        raise ValueError('admitted clone/source/helper changed before native capture')
    try:
        resource = run_helper([str(Path(helper).resolve()), '--resident-budget', str(resident_budget),
            '--capture-save', str(clone.resolve()), str(seed), str(dimension), *map(str,bounds),
            str(terrain_path.resolve()), str(manifest_path.resolve())],
            resource_path, resident_budget, baseline)
    finally:
        assert_inputs()
    terrain = Terrain(terrain_path)
    manifest = json.loads(manifest_path.read_text())
    validate_manifest(terrain, manifest, repo, sealed=False)
    if not manifest.get('save_payloads_persisted') or generator_digest(repo) != before or sha256(helper) != helper_hash:
        raise ValueError('saved corridor persistence/source verification failed')
    resource.update(resident_high_water=manifest['resident_high_water'],
                    helper_sha256=helper_hash, generator_source_sha256=before)
    resource_path.write_text(json.dumps(resource, indent=2)+'\n')
    saved_full = world_file_records(clone)
    if saved_full.get('CWSOAK_OWNED_CLONE') != marker_record:
        raise ValueError('clone ownership marker changed during native capture')
    manifest.update(seal='SHA256', natural=True, build_id=build_id, terrain_sha256=sha256(terrain_path),
        helper_sha256=helper_hash,
        save_files={name: record['sha256'] for name, record in saved_full.items() if name != 'CWSOAK_OWNED_CLONE'},
        save_files_full=saved_full, input_save_files_full=clone_before,
        original_manifest_sha256=original_sha, previous_manifest_sha256=previous_sha,
        resource_receipt_sha256=sha256(resource_path))
    assert_inputs()
    if world_file_records(clone) != saved_full or generator_digest(repo) != before or sha256(helper) != helper_hash:
        raise ValueError('saved payload/source/helper changed before reseal')
    manifest_path.write_text(json.dumps(manifest, indent=2)+'\n')
    return terrain, manifest


class Terrain:
    def __init__(self, path, surface_depth=None):
        data = Path(path).read_bytes()
        if len(data) < HEADER.size:
            raise ValueError('truncated terrain header')
        magic, self.seed, self.dimension, x0, z0, x1, z1, count = HEADER.unpack_from(data)
        if magic != MAGIC or self.dimension not in (0, -1):
            raise ValueError('unsupported terrain capture')
        self._surface_depth = (16 if self.dimension == 0 else 0) if surface_depth is None else surface_depth
        if not isinstance(self._surface_depth,int) or not 0 <= self._surface_depth <= 128:
            raise ValueError('surface depth must be0..128')
        if self.dimension == -1 and self._surface_depth:
            raise ValueError('Nether routes use interior layers, not an exterior envelope')
        if count != (x1-x0+1)*(z1-z0+1) or len(data) != HEADER.size+count*CHUNK_BYTES:
            raise ValueError('terrain capture size/bounds mismatch')
        self.chunks, self.columns = {}, {}
        self.bounds = (x0*16, z0*16, (x1+1)*16-1, (z1+1)*16-1)
        for offset in range(HEADER.size, len(data), CHUNK_BYTES):
            cx, cz = struct.unpack_from('<ii', data, offset)
            if (cx, cz) in self.chunks or not (x0 <= cx <= x1 and z0 <= cz <= z1):
                raise ValueError('duplicate/out-of-bounds terrain chunk')
            self.chunks[cx, cz] = memoryview(data)[offset+8:offset+CHUNK_BYTES]

    @property
    def surface_depth(self):
        return self._surface_depth

    def block(self, x, y, z):
        chunk = self.chunks.get((x//16, z//16))
        if chunk is None or not 0 <= y < 128:
            return 255  # unknown is never air
        return chunk[((x % 16)*16+z % 16)*128+y]

    def biome(self, x, z):
        return self.chunks[x//16, z//16][32768+(x % 16)*16+z % 16]

    def stands(self, x, z):
        key = (x, z)
        if key not in self.columns:
            # Nether interior layers, never the roof. Overworld includes cave
            # mouths but not tree-canopy paths (leaves/logs are not support).
            limit = 122 if self.dimension == -1 else 126
            low = 1
            depth = getattr(self,'surface_depth',0)
            if self.dimension == 0 and depth:
                # Route scope only: preserve every captured block/collision.
                # Thick roofs can conservatively exclude a shallow cave mouth.
                top = max((y+1 for y in range(128) if self.block(x,y,z) in SUPPORT),default=0)
                low = max(1,top-depth)
            self.columns[key] = tuple(y for y in range(low, limit)
                if self.block(x, y-1, z) in SUPPORT
                and self.block(x, y, z) in PASSABLE
                and self.block(x, y+1, z) in PASSABLE
                and not any(self.block(x+dx, yy, z+dz) in HAZARDS
                    for dx, dz in ((0, 0), (1, 0), (-1, 0), (0, 1), (0, -1))
                    for yy in (y-1, y, y+1)))
        return self.columns[key]

    def step_ok(self, a, b):
        x, y, z = a
        nx, ny, nz = b
        if abs(x-nx)+abs(z-nz) != 1 or not -3 <= ny-y <= 1:
            return False
        if ny not in self.stands(nx, nz) or y not in self.stands(x, z):
            return False
        if ny > y:
            # Clearance for the jump's apex, in both columns. Deliberately
            # conservative: no diagonal corner cuts or jumping under leaves.
            return all(self.block(bx, yy, bz) in PASSABLE
                       for bx, bz, low in ((x, z, y), (nx, nz, ny))
                       for yy in range(low, ny+3))
        return all(self.block(nx, yy, nz) in PASSABLE
                   for yy in range(ny, y+2))

    def neighbors(self, point):
        x, y, z = point
        for dx, dz in ((0, 1), (1, 0), (0, -1), (-1, 0)):
            for ny in self.stands(x+dx, z+dz):
                nxt = (x+dx, ny, z+dz)
                if self.step_ok(point, nxt):
                    yield nxt


def point_features(terrain, point):
    cache = getattr(terrain, 'feature_cache', None)
    if cache is None:
        cache = terrain.feature_cache = {}
    if point in cache:
        return cache[point]
    x,y,z = point
    found = {}
    # Real block witnesses within3 columns of the walk. Names alone never
    # establish forests/shores/snow, and water itself is not a walking edge.
    for dx in range(-3, 4):
        for dz in range(-3, 4):
            for yy in range(max(0, y-3), min(128, y+5)):
                block = terrain.block(x+dx, yy, z+dz)
                kind = ('forest' if block == 17 else 'shore' if block in (8,9)
                        else 'snow' if block in (78,80) else None)
                if kind:
                    found[kind]=(x+dx,yy,z+dz,block)
    if terrain.biome(x,z) in (8,10) and terrain.block(x,y-1,z) == 12:
        found['desert']=(x,y-1,z,12)
    for yy in range(y+2,min(y+13,128)):
        if terrain.block(x,yy,z) in SUPPORT:
            found['cave_or_overhang']=(x,yy,z,terrain.block(x,yy,z))
            break
    cache[point]=found
    return found


def segment_stats(terrain, path):
    biomes, counts, heights = Counter(), Counter(), []
    witnesses = {}
    for x,y,z in path:
        biomes[str(terrain.biome(x,z))] += 1
        heights.append(y)
        found=point_features(terrain,(x,y,z))
        for kind, witness in found.items():
            counts[kind] += 1
            witnesses.setdefault(kind, witness)
    return dict(biomes=dict(biomes), min_height=min(heights), max_height=max(heights),
                features=dict(counts), witnesses=witnesses)


def variety_error(stats, dimension):
    if dimension == -1:
        # Nether has one biome: require actual interior elevation variety.
        return 'Nether elevation range below16' if stats['max_height']-stats['min_height'] < 16 else None
    if len(stats['biomes']) < MIN_BIOMES:
        return 'fewer than4 biomes'
    if stats['max_height']-stats['min_height'] < MIN_HEIGHT_RANGE:
        return 'elevation range below16'
    missing = [feature for feature in FEATURES if not stats['features'].get(feature)]
    return 'missing terrain witnesses: '+','.join(missing) if missing else None


def validate(terrain, path, seed):
    if seed != terrain.seed:
        raise ValueError('route seed differs from generated terrain')
    if not path or path[0][1] not in terrain.stands(path[0][0], path[0][2]):
        raise ValueError('route start is not standable')
    for i, (a, b) in enumerate(zip(path, path[1:])):
        if not terrain.step_ok(tuple(a), tuple(b)):
            raise ValueError('unsafe Beta walk edge at waypoint '+str(i))
    return True


def radial_deadlines(path, seconds):
    """High-water controls waiting only; every detour still requires physics."""
    origin = path[0]
    high, radii = 0.0, []
    for x, _, z in path:
        high = max(high, math.hypot(x-origin[0],z-origin[2]))
        radii.append(high)
    if high <= 0 or not math.isfinite(high):
        raise ValueError('route has no finite outward radius')
    return [math.ceil(radius*seconds*1000/high) for radius in radii]


def simulate_walk(terrain, path, seconds=None):
    """Independent swept full-cube body replay, with Beta jump/gravity.

    EntityLiving.jump: .42; moveEntityWithHeading: -.08, *.98. Horizontal
    controller caps at .18/tick (below normal ~.216), stopping at every checked
    center. Axis clipping models Entity.moveEntity; no stairs/half-block step
    assumption is used. This certifies static route geometry, not Wii TPS.
    """
    x, y, z = path[0][0]+0.5, float(path[0][1]), path[0][2]+0.5
    velocity, grounded, ticks = 0.0, True, 0
    trace = []
    deadlines = radial_deadlines(path,seconds) if seconds else None
    judge = None
    if seconds:
        from soak_distance import SoakDistance
        judge = SoakDistance('far_walk_6m', seconds)

    def record():
        if judge and ticks % 20 == 0:
            trace.append([ticks*50,x,z])
            judge.note(dict(up_ms=ticks*50, x=x, z=z, world_loaded=True,
                            dim_v0=terrain.dimension))
        if seconds and ticks > seconds*20+40:
            raise ValueError(f'simulated body cannot finish planned duration: waypoint {index}/{len(path)-1}, ticks={ticks}')

    def collides(px, py, pz):
        for bx in range(math.floor(px-0.3+1e-7), math.ceil(px+0.3-1e-7)):
            for bz in range(math.floor(pz-0.3+1e-7), math.ceil(pz+0.3-1e-7)):
                for by in range(math.floor(py+1e-7), math.ceil(py+1.8-1e-7)):
                    if terrain.block(bx, by, bz) not in PASSABLE:
                        return True
        return False

    def clip_axis(px, py, pz, axis, delta):
        coordinates = [px, py, pz]
        coordinates[axis] += delta
        if not collides(*coordinates):
            return coordinates[axis], False
        low, high = 0.0, 1.0
        for _ in range(24):
            middle = (low+high)/2
            coordinates[axis] = (px, py, pz)[axis]+delta*middle
            if collides(*coordinates):
                high = middle
            else:
                low = middle
        return (px, py, pz)[axis]+delta*low, True

    if collides(x, y, z):
        raise ValueError('simulated walk starts inside collision')
    record()
    for index, (nx, ny, nz) in enumerate(path[1:], 1):
        for _ in range(160):
            dx, dz = nx+0.5-x, nz+0.5-z
            distance = math.hypot(dx, dz)
            if distance < 0.02 and grounded and abs(y-ny) < 0.02:
                break
            if grounded and ny > y+0.1:
                velocity = 0.42
            y, hit = clip_axis(x, y, z, 1, velocity)
            grounded = hit and velocity < 0
            if hit:
                velocity = 0.0
            amount = min(0.18, distance)
            if distance:
                x, _ = clip_axis(x, y, z, 0, dx/distance*amount)
                z, _ = clip_axis(x, y, z, 2, dz/distance*amount)
            velocity = (velocity-0.08)*0.98
            ticks += 1
            record()
        else:
            raise ValueError('simulated Beta body blocked at waypoint '+str(index))
        if seconds:
            until = math.ceil(deadlines[index]/50)
            while ticks < until:
                ticks += 1
                record()
    if judge and judge.complete_error():
        raise ValueError('simulated timed body: '+judge.complete_error())
    return dict(status='PASS', physics_ticks=ticks, body=[0.6, 1.8],
                jump=0.42, gravity=0.08, drag=0.98, horizontal_cap=0.18,
                walk_trace=trace, pacing='radial-high-water-deadline; every edge uses physics',
                timed_distance=judge.report() if judge else None)


def trace_samples(trace, seconds):
    if not trace:
        raise ValueError('radial schedule requires actual body trace')
    samples = {}
    previous = -1
    for ms,x,z in trace:
        if (not isinstance(ms,int) or ms <= previous or ms % 1000
            or not math.isfinite(x) or not math.isfinite(z)):
            raise ValueError('invalid actual body trace')
        samples[ms//1000]=(x,z)
        previous=ms
    if any(second not in samples for second in range(seconds+1)):
        raise ValueError('actual body trace does not cover requested duration')
    return samples


def validate_schedule(path, seconds, trace=None):
    """Judge ACTUAL simulated positions; equal deadlines never teleport edges."""
    samples = trace_samples(trace,seconds)
    start = path[0]
    radii = []
    high_water, progress_at, progress_radius = 0.0, 0, 0.0
    for second in range(seconds+1):
        x,z = samples[second]
        radius = math.hypot(x-samples[0][0], z-samples[0][1])
        radii.append(radius)
        if second-progress_at > 60:
            raise ValueError('planned route has >60s without radial progress')
        if radius >= progress_radius+1:
            progress_at, progress_radius = second, radius
        high_water = max(high_water, radius)
    for begin in range(0, seconds, 300):
        end = min(begin+300, seconds)
        if radii[end]-radii[begin] < (end-begin)*MIN_BLOCKS_PER_SECOND:
            raise ValueError('planned route below600blocks/300s outward floor')
    # The independent replay caps horizontal input below normal walk speed.
    # A route requiring more than3.6 steps/s cannot meet its own schedule.
    if (len(path)-1)/seconds > 3.6:
        raise ValueError('planned route requires excessive walking speed')
    return dict(status='PASS', max_displacement=high_water,
                end_displacement=radii[-1], timed_waypoints=len(path))


def validate_pair_schedule(host, guest_path, seed, build_id, seconds, player, dimension, guest_trace=None):
    """Reject an S2 pair whose paced paths cannot preserve real separation."""
    identity = (host.get('schema'), host.get('seed'), host.get('build_id'),
                host.get('player'), host.get('dimension'), host.get('seconds'))
    if identity != ('cavewii-soak-route-v1', seed, build_id, 0, 0, seconds) or player != 1 or dimension != 0:
        raise ValueError('paired route requires matching host/guest Overworld identity')
    host_path = host['waypoints']
    if len(host_path) < 2 or len(guest_path) < 2:
        raise ValueError('paired routes need at least two points')
    host_samples = trace_samples(host.get('static_body_replay',{}).get('walk_trace'),seconds)
    guest_samples = trace_samples(guest_trace,seconds)
    minimum = math.inf
    for second in range(120, seconds+1):
        a, b = host_samples[second], guest_samples[second]
        separation = math.hypot(a[0]-b[0], a[1]-b[1])
        minimum = min(minimum, separation)
        if separation < 256:
            raise ValueError('paired route separation below256 after120s')
    return dict(status='PASS', setup_seconds=120, min_separation_blocks=minimum)


def search(terrain, start, heading, target, max_nodes=2000000, progress=None, strategy='astar'):
    """A*, weighted, greedy, or estimated-time search; same validation gates.

    Time uses primitive ticks and g+1.25*(6*remaining forward blocks).
    Weighted/time/greedy are bounded alternatives, not optimality claims.
    It changes neither the terrain nor the walk/pace/diversity gates.
    """
    if strategy not in ('astar','weighted','greedy','time'):
        raise ValueError('unknown route search strategy')
    hx, hz = heading
    def forward(p):
        return (p[0]-start[0])*hx+(p[2]-start[2])*hz
    def heuristic(p):
        return (6 if strategy == 'time' else 1)*max(0, target-forward(p))
    queue, cost, parent = [(target, 0, start)], {start: 0}, {}
    next_report = 100000
    popped = 0
    while queue:
        _, negative_distance, point = heapq.heappop(queue)
        distance = -negative_distance
        if distance != cost[point]:
            continue
        if strategy == 'time':
            popped += 1
            if popped % 4096 == 0 and available_memory() < HEADROOM:
                raise ValueError('time-cost search leaves less than2GiB physical headroom')
        forward_distance = forward(point)
        if progress and len(cost) >= next_report:
            progress(dict(stage='search_nodes',nodes=len(cost),queue=len(queue),
                          forward_blocks=forward_distance))
            next_report += 100000
        if forward_distance >= target:
            path = [point]
            while path[-1] != start:
                path.append(parent[path[-1]])
            return path[::-1]
        if len(cost) > max_nodes:
            raise ValueError('planner node budget exhausted; no route certified')
        for nxt in terrain.neighbors(point):
            edge_cost = 1
            if strategy == 'time':
                dy = nxt[1]-point[1]
                if dy not in PRIMITIVE_TICKS or abs(nxt[0]-point[0])+abs(nxt[2]-point[2]) != 1:
                    raise ValueError('edge outside primitive-time cardinal/height graph')
                edge_cost = PRIMITIVE_TICKS[dy]
            new = distance+edge_cost
            if strategy == 'greedy' and nxt in cost:
                # Best-first is explicitly nonoptimal: keep the first legal
                # parent instead of repeatedly reopening the whole frontier.
                continue
            if new < cost.get(nxt, math.inf):
                if strategy == 'time' and nxt not in cost and len(cost) >= max_nodes:
                    raise ValueError('planner node budget exhausted; no route certified')
                cost[nxt], parent[nxt] = new, point
                # Break equal-priority ties with larger g to avoid flooding
                # every cave/side branch. Time mode already includes the
                # primitive traversal cost; there is no extra biome ranking.
                weight = 1.25 if strategy in ('weighted','time') else 1.0
                priority = weight*heuristic(nxt) + (new if strategy != 'greedy' else 0)
                heapq.heappush(queue, (priority, -new, nxt))
    return None


def search_to(terrain, start, goal, bounds, max_nodes=100000):
    """A bounded local connector for deliberate terrain-feature detours."""
    def estimate(p):
        return abs(p[0]-goal[0])+abs(p[2]-goal[2])
    queue,cost,parent=[(estimate(start),0,start)],{start:0},{}
    x0,z0,x1,z1=bounds
    while queue:
        _,distance,point=heapq.heappop(queue)
        if distance != cost[point]:
            continue
        if point == goal:
            path=[point]
            while path[-1] != start:
                path.append(parent[path[-1]])
            return path[::-1]
        if len(cost) > max_nodes:
            return None  # explicit admission; never author an unchecked edge
        for nxt in terrain.neighbors(point):
            if not (x0 <= nxt[0] <= x1 and z0 <= nxt[2] <= z1):
                continue
            new=distance+1
            if new < cost.get(nxt,math.inf):
                cost[nxt],parent[nxt]=new,point
                heapq.heappush(queue,(new+estimate(nxt),new,nxt))
    return None


def shorten_path(terrain, path):
    """Replace greedy detours with shorter legal walks, never straight-line hops.

    Bounded 512-edge A* windows include the original walk plus an eight-block
    margin. On budget/no-path refusal the original verified window is retained.
    Diversity is measured and repaired AFTER these replacements.
    """
    output = [path[0]]
    for first in range(0, len(path)-1, 512):
        window = path[first:min(first+513,len(path))]
        bounds = (min(p[0] for p in window)-8, min(p[2] for p in window)-8,
                  max(p[0] for p in window)+8, max(p[2] for p in window)+8)
        candidate = search_to(terrain,window[0],window[-1],bounds)
        chosen = candidate if candidate and len(candidate)<len(window) else window
        output.extend(chosen[1:])
    return output


def add_variety_detours(terrain,path):
    """Explicitly seek missing witnesses/biomes near the outward route.
    Failure remains a bounded planning refusal; there is no terrain edit,
    flat-world fallback, or claim that all possible paths were exhausted.
    """
    detours=[]
    for _ in range(8):
        stats=segment_stats(terrain,path)
        if not variety_error(stats,terrain.dimension):
            break
        missing=set(FEATURES)-stats['features'].keys() if terrain.dimension == 0 else set()
        candidates=[]
        for index in range(64,len(path)-64,64):
            x,y,z=path[index]
            before,after=path[index-1],path[index+1]
            hx,hz=after[0]-before[0],after[2]-before[2]
            scale=max(abs(hx),abs(hz),1)
            hx,hz=round(hx/scale),round(hz/scale)
            for lateral in (-48,-32,-16,-8,8,16,32,48):
                nx,nz=x-hz*lateral,z+hx*lateral
                for ny in terrain.stands(nx,nz):
                    if abs(ny-y) > 16:
                        continue
                    point=(nx,ny,nz)
                    features=point_features(terrain,point)
                    new_features=len(missing & features.keys())
                    new_biome=str(terrain.biome(nx,nz)) not in stats['biomes']
                    height_gain=max(0,ny-stats['max_height'],stats['min_height']-ny)
                    score=(new_features,int(new_biome),height_gain,-abs(lateral))
                    if new_features or (new_biome and len(stats['biomes']) < MIN_BIOMES) or (
                        height_gain and stats['max_height']-stats['min_height'] < MIN_HEIGHT_RANGE):
                        candidates.append((score,index,point))
        candidates.sort(reverse=True)
        changed=False
        for score,index,point in candidates[:24]:
            lo,hi=index-64,index+64
            a,b=path[lo],path[hi]
            bounds=(min(a[0],b[0],point[0])-8,min(a[2],b[2],point[2])-8,
                    max(a[0],b[0],point[0])+8,max(a[2],b[2],point[2])+8)
            left=search_to(terrain,a,point,bounds)
            right=search_to(terrain,point,b,bounds) if left else None
            if not right:
                continue
            replacement=left+right[1:]
            if len(replacement) > hi-lo+129:
                continue
            path=path[:lo]+replacement+path[hi+1:]
            detours.append(dict(through=point,features=point_features(terrain,point),
                                additional_steps=len(replacement)-(hi-lo+1)))
            changed=True
            break
        if not changed:
            break
    return path,detours


def plan(terrain, start, target, seed, build_id, player=0, seconds=1800,
         require_variety=True, paired_route=None, progress=None, search_strategy='astar',
         node_budget=2000000):
    verify_planner_source()
    if seed != terrain.seed:
        raise ValueError('requested seed differs from terrain capture')
    if seconds <= 0 or target <= 0:
        raise ValueError('duration and target must be positive')
    if not 1 <= node_budget <= 4000000:
        raise ValueError('planner node budget must be1..4000000')
    if node_budget > 2000000 and available_memory() < HEADROOM+node_budget*600:
        raise ValueError('expanded planner budget leaves insufficient memory headroom')
    if require_variety and target < seconds*MIN_BLOCKS_PER_SECOND:
        raise ValueError('target below predeclared2blocks/s floor')
    candidates, failures = [], []
    for heading in ((0, 1), (1, 0), (0, -1), (-1, 0)):
        if hasattr(terrain, 'bounds'):
            x0, z0, x1, z1 = terrain.bounds
            available = max((x-start[0])*heading[0]+(z-start[2])*heading[1]
                            for x, z in ((x0,z0),(x0,z1),(x1,z0),(x1,z1)))
            if available < target:
                failures.append(dict(heading=heading, error='capture shorter than outward target'))
                continue
        try:
            if progress:
                progress(dict(stage='search',heading=heading,start=start,target=target))
            path = search(terrain, tuple(start), heading, target, max_nodes=node_budget,
                          progress=progress, strategy=search_strategy)
        except ValueError as error:
            failures.append(dict(heading=heading, error=str(error)))
            continue
        if not path:
            failures.append(dict(heading=heading, error='no safe outward path'))
            continue
        if search_strategy == 'greedy':
            raw_steps = len(path)-1
            if progress:
                progress(dict(stage='shorten_greedy_walk',steps=raw_steps))
            path = shorten_path(terrain,path)
            if progress:
                progress(dict(stage='shortened_greedy_walk',raw_steps=raw_steps,steps=len(path)-1))
        if progress:
            progress(dict(stage='variety_detours',heading=heading,steps=len(path)-1))
        path,detours = add_variety_detours(terrain,path) if require_variety else (path,[])
        try:
            validate(terrain, path, seed)
            if progress:
                progress(dict(stage='static_physics_replay',steps=len(path)-1))
            # Time search retains both job-proven body checks. The timed
            # trace can end before the last edge, so it cannot certify the
            # complete route's swept body by itself.
            unpaced = (simulate_walk(terrain, path)
                       if search_strategy == 'time' and require_variety else None)
            simulation = simulate_walk(terrain, path, seconds if require_variety else None)
            if unpaced is not None:
                simulation['unpaced_body_replay'] = unpaced
        except ValueError as error:
            failures.append(dict(heading=heading, error=str(error)))
            continue
        stats = segment_stats(terrain, path)
        error = variety_error(stats, terrain.dimension) if require_variety else None
        if error:
            failures.append(dict(heading=heading, error=error, stats=stats))
            continue
        try:
            schedule = validate_schedule(path, seconds, simulation['walk_trace']) if require_variety else None
            pair_schedule = validate_pair_schedule(paired_route, path, seed, build_id,
                seconds, player, terrain.dimension, simulation['walk_trace']) if paired_route else None
        except ValueError as error:
            failures.append(dict(heading=heading, error=str(error), stats=stats))
            continue
        rank = (len(stats['biomes']), sum(bool(stats['features'].get(k)) for k in FEATURES),
                stats['max_height']-stats['min_height'], sum(stats['features'].values()))
        candidates.append((rank, path, stats, heading, simulation, schedule, detours, pair_schedule))
    if not candidates:
        raise ValueError('no route meets walk/variety gates: '+json.dumps(failures))
    rank, path, stats, heading, simulation, schedule, detours, pair_schedule = max(candidates, key=lambda c: c[0])
    verify_planner_source()
    return dict(schema='cavewii-soak-route-v1', seed=seed, build_id=build_id,
                planner_sha256=PLANNER_SHA256, planner_bundle_sha256=PLANNER_BUNDLE_SHA256,
                search_strategy=search_strategy,
                search_node_budget=node_budget,
                player=player, dimension=terrain.dimension, seconds=seconds,
                start=path[0], target_outward_blocks=target, heading=heading,
                waypoints=path, stats=stats, candidate_failures=failures,
                static_body_replay=simulation,
                planned_schedule=schedule,
                paired_schedule=pair_schedule,
                variety_detours=detours,
                selection='maximum diversity among reachable cardinal corridors at fixed seed/start',
                segments=[dict(first=i, last=min(i+128, len(path))-1,
                               **segment_stats(terrain, path[i:i+128]))
                          for i in range(0, len(path), 128)],
                policy=dict(min_biomes=MIN_BIOMES, min_height_range=MIN_HEIGHT_RANGE,
                            exterior_support_depth=getattr(terrain,'surface_depth',0),
                            min_blocks_per_second=MIN_BLOCKS_PER_SECOND,
                            stall_seconds=60, blocked_seconds=8,
                            max_replans_per_30min=6, water='excluded', flight='disabled'))


def route_outputs(output, player, controller_prefix=None):
    output = Path(output)
    prefix = Path(controller_prefix) if controller_prefix else output.with_suffix('')
    return output, Path(str(prefix)+'.p'+str(player)+'.route')


def check_output_paths(outputs, inputs=()):
    """Refuse aliases before writing any route or capture provenance."""
    canonical = lambda path: str(Path(path).resolve()).casefold()
    keys = [canonical(path) for path in outputs]
    if len(keys) != len(set(keys)) or set(keys) & {canonical(path) for path in inputs}:
        raise ValueError('output paths must be distinct from each other and inputs')


def write_route(route, output, controller_prefix=None):
    verify_planner_source()
    if route.get('planner_bundle_sha256',PLANNER_BUNDLE_SHA256) != PLANNER_BUNDLE_SHA256:
        raise ValueError('route belongs to a different planner source snapshot')
    output, controller = route_outputs(output, route['player'], controller_prefix)
    check_output_paths((output, controller))
    if not re.fullmatch(r'[A-Za-z0-9_.+-]{1,95}', route['build_id']):
        raise ValueError('build-id must be an ASCII stamp of at most95 bytes')
    output.write_text(json.dumps(route, indent=2)+'\n', encoding='utf-8')
    # Streaming companion: no JSON allocator or large waypoint array on Wii.
    points = route['waypoints']
    with controller.open('w', encoding='ascii', newline='\n') as stream:
        stream.write('CWSOAK_ROUTE 1 {build_id} {seed} {player} {dimension} {seconds} {count}\n'.format(
            count=len(points), **route))
        for x, y, z in points:
            stream.write(f'{x} {y} {z}\n')
    return controller


WORLD_BYTES, WORLD_FILES, WORLD_RELATIVE = 8*1024*1024, 4096, 511
WORLD_DEPTH, WORLD_ENTRIES = 32, 8192


def world_component(name, leaf=False):
    """Same byte grammar as soak_world_identity.h; no path normalization."""
    try:
        encoded = name.encode('utf-8', errors='strict')
    except (UnicodeError, AttributeError) as error:
        raise ValueError('invalid UTF8 world name') from error
    if (not encoded or name in ('.', '..') or name[-1] in '. '
        or any(ord(c) < 32 or ord(c) == 127 or c in '/\\:<>"|?*' for c in name)
        or re.fullmatch(r'(?i:CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])', name.split('.')[0])):
        raise ValueError('unsafe world name')
    if leaf:
        if len(encoded) > 63:
            raise ValueError('world leaf exceeds63 UTF8bytes')
    elif len(encoded) > 255 or not re.fullmatch(r'[A-Za-z0-9_.-]+', name):
        raise ValueError('world payload component requires portableASCII, at most255bytes')
    return encoded


def world_relative(name):
    parts = name.split('/')
    if len(parts)-1 > WORLD_DEPTH or len(name.encode('utf-8')) > WORLD_RELATIVE:
        raise ValueError('world relative path exceeds511bytes/32directories')
    for part in parts:
        world_component(part)
    return name


def world_lstat(path):
    info = Path(path).lstat()
    if (stat.S_ISLNK(info.st_mode)
        or getattr(info, 'st_file_attributes', 0) & 0x400):
        raise ValueError('world identity refuses links/reparse points')
    if not (stat.S_ISDIR(info.st_mode) or stat.S_ISREG(info.st_mode)):
        raise ValueError('world identity requires regular files/directories')
    if stat.S_ISREG(info.st_mode) and info.st_nlink != 1:
        raise ValueError('world identity refuses hardlinks/unsupported link counts')
    return info


def world_ancestors(path):
    path = Path(path).absolute()
    for part in reversed((path, *path.parents)):
        world_lstat(part)
    return path


@contextlib.contextmanager
def world_read_file(path):
    """Open the final component without following it; never repair the save."""
    if os.name == 'nt':
        import ctypes
        from ctypes import wintypes
        import msvcrt
        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        create = kernel.CreateFileW
        create.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD,
                           ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
        create.restype = wintypes.HANDLE
        close = kernel.CloseHandle
        close.argtypes = [wintypes.HANDLE]
        close.restype = wintypes.BOOL
        handle = create(str(path), 0x80000000, 1, None, 3, 0x00200000, None)
        if handle == ctypes.c_void_p(-1).value:
            raise OSError(ctypes.get_last_error(), 'world no-follow open failed')
        try:
            descriptor = msvcrt.open_osfhandle(handle, os.O_RDONLY | os.O_BINARY)
        except BaseException:
            close(handle)
            raise
    else:
        if not hasattr(os, 'O_NOFOLLOW'):
            raise ValueError('filesystem lacks no-follow identity support')
        descriptor = os.open(path, os.O_RDONLY | os.O_NOFOLLOW)
    with os.fdopen(descriptor, 'rb') as stream:
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            raise ValueError('opened world payload is not a single-link regular file')
        yield stream


def world_file_record(path):
    before = world_lstat(path)
    if not stat.S_ISREG(before.st_mode):
        raise ValueError('expected world file')
    digest, size = hashlib.sha256(), 0
    with world_read_file(path) as stream:
        opened = os.fstat(stream.fileno())
        if (opened.st_dev, opened.st_ino) != (before.st_dev, before.st_ino):
            raise ValueError('world file identity changed before read')
        while data := stream.read(1024*1024):
            size += len(data)
            digest.update(data)
        after_open = os.fstat(stream.fileno())
    after = world_lstat(path)
    keys = lambda value: (value.st_dev, value.st_ino, value.st_size,
                          value.st_mtime_ns, value.st_ctime_ns, value.st_nlink)
    if keys(before) != keys(after) or keys(opened) != keys(after_open) or size != before.st_size:
        raise ValueError('world file changed during read')
    if not 0 <= size <= 2**64-1:
        raise ValueError('world payload size exceedsuint64')
    return dict(size=size, sha256=digest.hexdigest())


def world_file_records(directory):
    directory = world_ancestors(directory)
    if not stat.S_ISDIR(directory.lstat().st_mode):
        raise ValueError('world must be a directory')
    # Inspect exact selected-leaf spelling only, never list inaccessible outer parents.
    if directory.name not in {entry.name for entry in directory.parent.iterdir()}:
        raise ValueError('selected local world leaf case mismatch')
    files, stack, visited = {}, [(directory, '', 0)], 0
    while stack:
        parent, prefix, depth = stack.pop()
        world_lstat(parent)
        aliases = set()
        with os.scandir(parent) as entries:
            for entry in entries:
                visited += 1
                if visited > WORLD_ENTRIES:
                    raise ValueError('world tree exceeds8192entries')
                world_component(entry.name)
                folded = entry.name.lower()
                if folded in aliases:
                    raise ValueError('world tree has ASCII-case aliases')
                aliases.add(folded)
                relative = world_relative(prefix + entry.name)
                path = parent / entry.name
                info = world_lstat(path)
                if stat.S_ISDIR(info.st_mode):
                    if depth >= WORLD_DEPTH:
                        raise ValueError('world tree exceeds32directory levels')
                    stack.append((path, relative+'/', depth+1))
                else:
                    if len(files) >= WORLD_FILES:
                        raise ValueError('world tree exceeds4096files')
                    files[relative] = world_file_record(path)
    if 'level.dat' not in files:
        raise ValueError('world needs exact primary level.dat')
    return dict(sorted(files.items(), key=lambda item: item[0].lower()))


def write_world_provenance(directory, receipt, controller_prefix, seed, build_id,
                           repo, actors=1, selected_leaf=None):
    """Publish PREFIX.world only from an existing verified natural save receipt.

    receipt is the dict returned by write_start_save, make_portal_fixture or
    capture_saved, not an arbitrary directory blessing. Companion stays outside
    the save. The selected leaf names the exact staged/runtime directory.
    """
    verify_planner_source()
    if type(seed) is not int or not -(2**63) <= seed < 2**63:
        raise ValueError('world identity seed must be signed64')
    if (not isinstance(build_id, str) or not re.fullmatch(r'[A-Za-z0-9_.+-]{1,95}', build_id)
        or type(actors) is not int or actors not in (1, 2)):
        raise ValueError('invalid world build/actor count')
    if not isinstance(receipt, dict):
        raise ValueError('natural save receipt must be an object')
    directory = world_ancestors(directory)
    leaf = directory.name if selected_leaf is None else selected_leaf
    leaf_bytes = world_component(leaf, leaf=True)
    if leaf != directory.name:
        raise ValueError('selected world leaf must equal exact actual directory basename')
    source_before = generator_digest(repo)
    if (receipt.get('seal') != 'SHA256' or receipt.get('seed') != seed
        or receipt.get('build_id') != build_id
        or receipt.get('generator_source_sha256') != source_before):
        raise ValueError('natural save receipt seed/build/source mismatch')
    receipt_before = json.dumps(receipt, sort_keys=True)
    prefix = Path(controller_prefix)
    output = Path(str(prefix)+'.world')
    routes = [Path(str(prefix)+f'.p{actor}.route') for actor in range(actors)]
    check_output_paths((output,), routes)
    outside_trees((output, *routes), (directory,))
    world_ancestors(output.parent)
    if output.exists() or output.is_symlink():
        raise ValueError('world companion output must be new')
    files = world_file_records(directory)
    schema = receipt.get('schema')
    if schema == 'CWSOAK_START1':
        if (receipt.get('authored_chunks') != 0 or receipt.get('superflat') is not False
            or set(files) != {'level.dat'}
            or files['level.dat']['sha256'] != receipt.get('level_dat_sha256')):
            raise ValueError('fresh natural start receipt requires exact untouchedlevel.dat only')
    elif schema in ('CWSOAK_FIXTURE1', 'CWSOAK1'):
        if receipt.get('natural') is not True or receipt.get('save_payloads_persisted') is not True:
            raise ValueError('native receipt lacks verified natural persisted provenance')
        payloads = {name: record['sha256'] for name, record in files.items()
                    if name != 'CWSOAK_OWNED_CLONE'}
        if payloads != receipt.get('save_files'):
            raise ValueError('native receipt complete payload set/hash mismatch')
        if schema == 'CWSOAK1' and files != receipt.get('save_files_full'):
            raise ValueError('saved-capture receipt complete marker/payload records mismatch')
        marker = directory / 'CWSOAK_OWNED_CLONE'
        if 'CWSOAK_OWNED_CLONE' in files:
            with world_read_file(marker) as stream:
                marker_bytes = stream.read(256)
            if marker_bytes != f'CWSOAK_OWNED_CLONE 1 {seed} {source_before}\n'.encode('ascii'):
                raise ValueError('owned clone marker mismatch')
    else:
        raise ValueError('unsupported natural save provenance receipt')
    route_records = [world_file_record(route) for route in routes]
    for actor, route in enumerate(routes):
        # The existing strict runtime/PS route reader performs full geometry
        # admission; emission also binds the declared exact actor identities.
        with world_read_file(route) as stream:
            header = stream.readline(1024).split()
        expected = [b'CWSOAK_ROUTE', b'1', build_id.encode(), str(seed).encode(), str(actor).encode()]
        if len(header) != 8 or header[:5] != expected or header[5] not in (b'0', b'-1') or (actor == 0 and header[5] != b'0'):
            raise ValueError('world companion route identity mismatch')
    text = f'CWSOAK_WORLD 1 {build_id} {seed} {leaf_bytes.hex()} {actors} {len(files)}\n'
    text += ''.join(f'{actor} {record["sha256"]}\n' for actor, record in enumerate(route_records))
    text += ''.join(f'{name.encode("ascii").hex()} {record["size"]} {record["sha256"]}\n'
                    for name, record in files.items())
    encoded = text.encode('ascii')
    if len(encoded) > WORLD_BYTES:
        raise ValueError('world companion exceeds8MiB')
    descriptor, temporary = tempfile.mkstemp(prefix='.cw-world-', dir=output.parent)
    try:
        with os.fdopen(descriptor, 'wb') as stream:
            stream.write(encoded)
            stream.flush()
            os.fsync(stream.fileno())
        if (generator_digest(repo) != source_before or world_file_records(directory) != files
            or [world_file_record(route) for route in routes] != route_records
            or json.dumps(receipt, sort_keys=True) != receipt_before):
            raise ValueError('world inputs changed before atomic publication')
        verify_planner_source()
        if os.name == 'nt':
            os.rename(temporary, output)  # Windows rename refuses an existing destination.
        else:
            os.link(temporary, output)  # Atomic no-replace publication on POSIX.
            os.unlink(temporary)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)  # Only our own reserved temporary file.
    return output


def write_start_save(route, directory):
    """A new survival level.dat with a selected natural start, NO chunk data.
    The game still generates every block through its native Beta provider.
    Choosing the run's start is a soak fixture choice, never a worldgen edit.
    """
    if route['player'] != 0 or route['dimension'] != 0:
        raise ValueError('start save requires the Overworld host route')
    from tutorial_world.worldgen_lib import World
    directory = Path(directory)
    directory.mkdir()  # atomic refusal of any existing save; never overwrite
    x,y,z = route['start']
    world = World('Planned soak '+str(route['seed']), seed=route['seed'],
                  spawn=(x,y,z), player_pos=(x+0.5,y,z+0.5), generator=1)
    world.save(str(directory), light=False, overwrite=False)
    return dict(schema='CWSOAK_START1', seal='SHA256', seed=route['seed'], build_id=route['build_id'],
                generator_source_sha256=generator_digest(Path(__file__).resolve().parents[1]),
                level_dat_sha256=sha256(directory/'level.dat'),
                authored_chunks=0, superflat=False, start=route['start'])


def fixture_cli(arguments):
    parser = argparse.ArgumentParser(description='Prepare or clone a real saved portal fixture')
    parser.add_argument('action', choices=('create','clone','capture'))
    parser.add_argument('--seed', type=int, required=True)
    parser.add_argument('--build-id', required=True)
    parser.add_argument('--world', type=Path, required=True, help='new output for create; immutable original otherwise')
    parser.add_argument('--fixture-manifest', type=Path, required=True)
    parser.add_argument('--clone', type=Path)
    parser.add_argument('--helper', type=Path)
    parser.add_argument('--start', nargs=3, type=int)
    parser.add_argument('--rng-seed', type=int, default=1592593421)
    parser.add_argument('--dimension', type=int, choices=(0,-1))
    parser.add_argument('--chunk-bounds', nargs=4, type=int)
    parser.add_argument('--terrain', type=Path)
    parser.add_argument('--manifest', type=Path)
    parser.add_argument('--resident-budget', type=int, default=4096)
    parser.add_argument('--resource-baseline', type=Path)
    parser.add_argument('--previous-manifest', type=Path,
                        help='preceding sealed capture receipt for a subsequent dimension on the same clone')
    args = parser.parse_args(arguments)
    repo = Path(__file__).resolve().parents[1]
    if not re.fullmatch(r'[A-Za-z0-9_.+-]{1,95}', args.build_id):
        parser.error('invalid ASCII build stamp')
    try:
        if args.action == 'create':
            if not args.helper or not args.start:
                parser.error('create requires --helper and --start')
            make_portal_fixture(args.helper,args.seed,args.start,args.rng_seed,args.world,
                args.fixture_manifest,args.build_id,repo,args.resident_budget,args.resource_baseline)
        elif args.action == 'clone':
            if not args.clone:
                parser.error('clone requires --clone')
            clone_fixture(args.world,json.loads(args.fixture_manifest.read_text()),args.clone,
                          args.seed,args.build_id,repo)
        else:
            if not (args.helper and args.clone and args.chunk_bounds and args.terrain and args.manifest
                    and args.dimension is not None):
                parser.error('capture requires --helper, --clone, --dimension, --chunk-bounds, --terrain and --manifest')
            capture_saved(args.helper,args.world,args.fixture_manifest,args.clone,args.seed,
                args.build_id,args.dimension,args.chunk_bounds,args.terrain,args.manifest,repo,
                args.resident_budget,args.resource_baseline,args.previous_manifest)
    except (ValueError,OSError,KeyError) as error:
        parser.exit(1,'FAIL: '+str(error)+'\n')
    print(json.dumps(dict(status='PASS',action=args.action,ordinary_physics_replay=False)))


def world_cli(arguments):
    parser = argparse.ArgumentParser(description='Bind planned routes to an existing verified natural save receipt')
    parser.add_argument('--directory', type=Path, required=True)
    parser.add_argument('--receipt', type=Path, required=True)
    parser.add_argument('--controller-prefix', type=Path, required=True)
    parser.add_argument('--seed', type=int, required=True)
    parser.add_argument('--build-id', required=True)
    parser.add_argument('--actors', type=int, choices=(1,2), default=1)
    parser.add_argument('--selected-leaf')
    args = parser.parse_args(arguments)
    try:
        world_ancestors(args.receipt)
        if world_lstat(args.receipt).st_size > WORLD_BYTES:
            raise ValueError('natural receipt exceeds8MiB')
        with world_read_file(args.receipt) as stream:
            receipt = json.load(stream)
        path = write_world_provenance(args.directory, receipt, args.controller_prefix,
            args.seed, args.build_id, Path(__file__).resolve().parents[1],
            args.actors, args.selected_leaf)
    except (ValueError, OSError, KeyError) as error:
        parser.exit(1, 'FAIL: '+str(error)+'\n')
    print(json.dumps(dict(status='PASS', world_companion=str(path),
                         payloads_unchanged=True, ordinary_physics_replay=False)))


def main():
    if len(sys.argv) > 1 and sys.argv[1] == 'world':
        return world_cli(sys.argv[2:])
    if len(sys.argv) > 1 and sys.argv[1] == 'fixture':
        return fixture_cli(sys.argv[2:])
    if len(sys.argv) > 1 and sys.argv[1] == 'rank-survey':
        parser = argparse.ArgumentParser(description='Rank fixed-seed real climate corridors by diversity')
        parser.add_argument('survey', type=Path)
        parser.add_argument('--distance', type=int, default=4320)
        parser.add_argument('--width', type=int, default=160)
        parser.add_argument('--output', type=Path, required=True)
        args = parser.parse_args(sys.argv[2:])
        if args.distance <= 0 or args.width < 16:
            parser.error('positive distance and width>=16 required')
        try:
            check_output_paths((args.output,), (args.survey,))
        except ValueError as error:
            parser.error(str(error))
        ranked = rank_survey(json.loads(args.survey.read_text()),args.distance,args.width)
        args.output.write_text(json.dumps(ranked,indent=2)+'\n')
        print(json.dumps(dict(seed=ranked['seed'],candidates=len(ranked['candidates']))))
        return
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--terrain', type=Path, required=True)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--seed', type=int, required=True)
    parser.add_argument('--build-id', required=True)
    parser.add_argument('--start', nargs=3, type=int, required=True, metavar=('X', 'FEET_Y', 'Z'))
    parser.add_argument('--player', type=int, choices=(0, 1), default=0)
    parser.add_argument('--seconds', type=int, default=1800)
    parser.add_argument('--distance', type=int)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--controller-prefix', type=Path, help='shared host/guest companion prefix')
    parser.add_argument('--paired-route', type=Path, help='host JSON for a diverging S2 Overworld guest route')
    parser.add_argument('--save-fixture', type=Path, help='new native-generation survival start save (host Overworld only)')
    parser.add_argument('--helper', type=Path, help='generate capture before planning (new paths only)')
    parser.add_argument('--dimension', type=int, choices=(0, -1), default=0)
    parser.add_argument('--chunk-bounds', nargs=4, type=int, metavar=('X0', 'Z0', 'X1', 'Z1'))
    parser.add_argument('--scratch', type=Path)
    parser.add_argument('--resident-budget', type=int, default=4096,
                        help='offline helper only; >4096 requires measured resource baseline')
    parser.add_argument('--resource-baseline', type=Path)
    parser.add_argument('--search', choices=('astar','weighted','greedy','time'), default='astar',
                        help='time estimates primitive ticks with weighted1.25 search; every mode retains all proof gates')
    parser.add_argument('--node-budget', type=int, default=2000000)
    parser.add_argument('--surface-depth', type=int,
                        help='Overworld route envelope below highest non-tree support; default16,0 allows deep caves')
    args = parser.parse_args()
    if not re.fullmatch(r'[A-Za-z0-9_.+-]{1,95}', args.build_id):
        parser.error('build-id must be an ASCII stamp of at most95 bytes')
    if not 660 <= args.seconds <= 10800:
        parser.error('walking soak duration must be660..10800seconds')
    target = args.distance if args.distance is not None else math.ceil(args.seconds*MIN_BLOCKS_PER_SECOND*1.2)
    if target < args.seconds*MIN_BLOCKS_PER_SECOND:
        parser.error('route is too short for the predeclared2blocks/s proof floor')
    try:
        outputs = list(route_outputs(args.output, args.player, args.controller_prefix))
        if args.save_fixture:
            outputs.append(args.output.with_suffix('.start-save.json'))
        check_output_paths(outputs, (args.terrain, args.manifest) + ((args.paired_route,) if args.paired_route else ()))
        if args.helper:
            if not args.chunk_bounds or not args.scratch:
                parser.error('--helper requires --chunk-bounds and --scratch')
            capture(args.helper, args.seed, args.dimension, args.chunk_bounds,
                    args.terrain, args.manifest, args.scratch, Path(__file__).resolve().parents[1],
                    args.resident_budget, args.resource_baseline)
        manifest = json.loads(args.manifest.read_text(encoding='utf-8-sig'))
        terrain = Terrain(args.terrain,args.surface_depth)
        validate_manifest(terrain, manifest, Path(__file__).resolve().parents[1], args.terrain)
        route = plan(terrain, args.start, target, args.seed, args.build_id,
                     args.player, args.seconds, paired_route=(
                         json.loads(args.paired_route.read_text()) if args.paired_route else None),
                     search_strategy=args.search,node_budget=args.node_budget)
        validate_manifest(terrain, manifest, Path(__file__).resolve().parents[1], args.terrain)
        route['provenance'] = dict(terrain_sha256=sha256(args.terrain),
                                   manifest_sha256=sha256(args.manifest), capture=manifest,
                                   population_warning='Runtime load order can change decorations; every live step must recheck collision/hazards.')
        if args.paired_route:
            route['provenance']['paired_host_json_sha256'] = sha256(args.paired_route)
        companion = write_route(route, args.output, args.controller_prefix)
        if args.save_fixture:
            receipt = write_start_save(route,args.save_fixture)
            args.output.with_suffix('.start-save.json').write_text(json.dumps(receipt,indent=2)+'\n')
    except (ValueError, OSError, KeyError, subprocess.TimeoutExpired) as error:
        parser.exit(1, 'FAIL: '+str(error)+'\n')
    print(json.dumps(dict(status='PASS', route=str(args.output), controller=str(companion),
                          steps=len(route['waypoints'])-1, stats=route['stats'])))


if __name__ == '__main__':
    main()
