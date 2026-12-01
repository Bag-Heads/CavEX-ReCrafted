"""Fail-closed current-source equivalence against immutable R5 route evidence."""
import hashlib
import json
import os
from pathlib import Path
import sys

REPO = Path(__file__).resolve().parents[1]
JOB = Path('C:/tmp/cavex-jobs/fix012-1104/walkerfix')
FROZEN = JOB / 'r5-frozen'
MANIFESTS = {
    's1-42': 'bc12d81ad86f0c43888d3e9c172ba7fd0ecc13883850e96f6c9ae289198f9f92',
    's2-42': '1ec9e4c8f60841d1cb465669557f4c0cb21de8f4f43dbe769017592a74625f8b',
    's3-42': '7f9410b2b84dd5a35b8f990ee9d7465c4923b7b8a85a6ab13e72ecabfb49c2ef',
}


def sha(path):
    digest = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(block)
    return digest.hexdigest()


def read(path):
    return json.loads(Path(path).read_text(encoding='utf-8'))


def source_set():
    sys.path.insert(0, str(JOB / 'alternate25-prep'))
    import build_parser25
    return build_parser25.source_set(Path(os.environ.get('CAVEWII_SOAK_REPO', str(REPO))))


def frozen_inputs():
    hashes = {}
    for name, digest in MANIFESTS.items():
        manifest = FROZEN / name / 'manifest.json'
        if sha(manifest) != digest:
            raise ValueError('immutable manifest changed: ' + name)
        hashes[str(manifest)] = digest
        data = read(manifest)
        base = FROZEN / name if name == 's3-42' else FROZEN
        files = data['files'] if name == 's3-42' else data['routes'][name]['files']
        for relative, expected in files.items():
            path = (base / relative).resolve(strict=True)
            if not path.is_relative_to(base.resolve()) or sha(path) != expected:
                raise ValueError('immutable frozen input changed: ' + relative)
            hashes[str(path)] = expected
    return hashes


def events(path):
    rows = []
    for line in Path(path).read_text(encoding='utf-8', errors='strict').splitlines():
        if line.startswith('{'):
            row = json.loads(line)
            if not isinstance(row, dict) or 'event' not in row:
                raise ValueError('unrecognized native JSON record')
            rows.append(row)
    return rows


def compare(expected, actual):
    """No numeric tolerances or excluded fields; retain the first divergence."""
    for index in range(max(len(expected), len(actual))):
        old = expected[index] if index < len(expected) else None
        new = actual[index] if index < len(actual) else None
        if old != new:
            raise ValueError(json.dumps(dict(first_divergence=index, expected=old, actual=new)))
    if not expected:
        raise ValueError('empty reference evidence')
    return len(expected)


def check_motion(directory):
    directory = Path(directory)
    counts = {}
    for actor, name in enumerate(('s1-42', 's2-42')):
        # Historical R4 window policy is intentionally excluded, as in the
        # existing reviewed R5 comparator. All motion/health/stall fields stay.
        old = [e for e in events(FROZEN/name/'native.log')
               if e['event'] != 'generated_walk_window']
        new = [e for e in events(directory/'s12-equivalence'/f'actor{actor}.log')
               if e['event'] != 'generated_walk_window']
        counts[name] = compare(old, new)
    for actor in (0, 1):
        counts[f's3-actor{actor}'] = compare(
            events(FROZEN/'s3-42/r5-s3-native-run07'/f'actor{actor}.log'),
            events(directory/'s3-native'/f'actor{actor}.log'))
    old = events(FROZEN/'s3-42/r5-s3-handoff-run14/native.log')
    new = events(directory/'s3-handoff/native.log')
    counts['s3-handoff'] = compare(old, new)
    return counts


def require_current(path):
    proof = read(path)
    if proof.get('schema') != 'CWSOAK_REBIND1' or proof.get('status') != 'PASS':
        raise ValueError('successful fresh rebind proof required')
    files, digest = source_set()
    if proof['source_files'] != files or proof['source_digest'] != digest:
        raise ValueError('current source lacks matching equivalence; run rebind_soak_routes.py')
    if proof['frozen_inputs'] != frozen_inputs():
        raise ValueError('frozen input inventory changed')
    for name, expected in proof['evidence'].items():
        if sha(name) != expected:
            raise ValueError('rebind evidence changed: ' + name)
    if proof['motion_counts'] != check_motion(proof['directory']):
        raise ValueError('rebind comparison changed')
    if source_set() != (files, digest):
        raise ValueError('source changed during proof validation')
    return proof
