"""Rebuild/replay frozen S1/S2/S3, require exact equivalence, bind a release stamp.

Run from the clean main checkout at the release stamp's commit. Requires the retained WALKERFIX job and UCRT64
toolchain. No device actions. Each native phase owns and releases its leases;
busy leases wait indefinitely. Failed attempts and old packages are retained.
"""
import argparse
import contextlib
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import secrets
import subprocess
import sys

from soak_rebind_proof import (FROZEN, JOB, REPO, check_motion, frozen_inputs, read,
                               require_current, sha, source_set)


def clean_commit(stamp, revision='HEAD'):
    """The replay helpers build REPO, so bind only that clean, pinned checkout."""
    dirty = subprocess.check_output(
        ['git', 'status', '--porcelain', '--untracked-files=all'], cwd=REPO, text=True)
    if dirty.strip():
        raise ValueError('dirty_tree: refusing soak binding; use a clean checkout at the intended commit\n' + dirty)
    head = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=REPO, text=True).strip()
    wanted = subprocess.check_output(['git', 'rev-parse', '--verify', revision+'^{commit}'],
                                     cwd=REPO, text=True).strip()
    if head != wanted or not stamp.startswith(head[:7]+'_'):
        raise ValueError('commit_stamp_mismatch: checkout/--commit must match the release stamp')
    return head


def shared_output():
    # Python 3.13+ on Windows gives mkdtemp(mode=0700) a protected owner-only
    # DACL. Renaming its current.json preserves that DACL at the shared JOB
    # pointer, denying the next operator (B4 WinError 5). Inherit JOB's ACL
    # for both the package and its eventual pointer. Never change an old ACL.
    out = JOB/('rebind-'+datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S-')+secrets.token_hex(8))
    out.mkdir(mode=0o777)
    return out


def write(path, value):
    with Path(path).open('x', encoding='utf-8') as stream:
        json.dump(value, stream, indent=2)
        stream.write('\n')


def phase(name, action):
    print('PHASE ' + name, flush=True)
    action()
    print('PASS ' + name, flush=True)


@contextlib.contextmanager
def clone_build():
    """Reuse clone/build-verify only for replay; never retain a third build."""
    build = REPO/'build-verify'
    if build.resolve() != build or build.is_symlink() or build.is_junction():
        raise ValueError('refusing linked clone build folder')
    # The first configure lease needs this parent even when running from the
    # selected checkout itself. Keep that checkout's canonical build on exit.
    build.mkdir(exist_ok=True)
    if REPO == Path(__file__).resolve().parents[1]:
        yield
        return
    try:
        yield
    finally:
        sys.path.insert(0, str(JOB))
        from r5_s1_prepare import leases
        with leases(remove_build=True):
            pass


def replay(out):
    sys.path.insert(0, str(JOB))
    import r5_native_prepare as builder
    import r5_native_equivalence as equivalence
    import r5_s3_handoff as handoff
    import r5_s3_native as native
    from r5_s1_prepare import leases

    # CMake generates soak_terrain_build.h at configure time. Refresh it under
    # its own lease so a source-only commit cannot leave an old helper identity.
    def configure():
        with leases(), (out/'configure.log').open('x') as log:
            subprocess.run([str(builder.bp.CMAKE), '--preset', 'verify'], cwd=REPO,
                           stdout=log, stderr=subprocess.STDOUT, check=True)
    phase('configure', configure)
    builder.PREP, builder.RUN = out/'native-prep', out/'native-build'
    phase('native build', lambda: builder.execute(builder.prepare()))
    equivalence.RUN, equivalence.OUT = builder.RUN, out/'s12-equivalence'
    original_argv = sys.argv
    try:
        sys.argv = ['r5_native_equivalence', '--execute']
        phase('S1/S2 exact replay', equivalence.main)
    finally:
        sys.argv = original_argv
    handoff.ROUTE = FROZEN/'s3-42/r5-s3-route07'
    handoff.SETUP = FROZEN/'s3-42/r5-s3-run01'
    handoff.RECONCILED = FROZEN/'s3-42/r5-s3-reconciliation01/result.json'
    handoff.PREP, handoff.RUN = out/'s3-handoff-prep', out/'s3-handoff'
    phase('S3 live handoff', lambda: handoff.execute(handoff.prepare()))
    native.ROUTE, native.HANDOFF = handoff.ROUTE, handoff.RUN
    native.SETUP = handoff.SETUP
    native.NATIVE04_PREP = out/'native-prep'
    native.PREP, native.BUILD, native.RUN = out/'s3-prep', out/'s3-build', out/'s3-native'
    phase('S3 full replay', lambda: native.execute(native.prepare()))


def bind(out, stamp):
    commands = []
    for name, profile in (('s1-42', 'far_walk_6m'), ('s2-42', 'split_anchor_6m'),
                          ('s3-42', 'split_dims_6m')):
        package = out/name
        script = 'soak_rebind_s3.py' if name == 's3-42' else 'soak_rebind_s12.py'
        cmd = [sys.executable, str(Path(__file__).resolve().parent/script), '--proof', str(out/'proof.json'),
               '--build-id', stamp, '--output', str(package)]
        if name == 's3-42':
            cmd += ['--execute']
        else:
            cmd += ['--route', name, '--manifest', str(JOB/'r5-frozen'/name/'manifest.json')]
        with (out/(name+'-bind.log')).open('x') as log:
            subprocess.run(cmd, cwd=REPO, stdout=log, stderr=subprocess.STDOUT, check=True)
        # Exercise the same read-only PowerShell companion admission used by
        # the release runner, including wrong stamp/name/route negative cases.
        reader = (JOB/'test_r5_current_binding.ps1').read_text()
        reader = reader.replace('walkerfix-r5-smoke', stamp)
        leaf = 'PlannedSoak42S3' if name == 's3-42' else 'PlannedSoak42'
        reader = reader.replace('PlannedSoak42', leaf)
        reader_path = out/(name+'-reader.ps1')
        reader_path.write_text(reader, encoding='utf-8')
        with (out/(name+'-readback.log')).open('x') as log:
            subprocess.run(['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass',
                            '-File', str(reader_path), '-Directory', str(package)],
                           cwd=REPO, stdout=log, stderr=subprocess.STDOUT, check=True)
        settings = ("-Set 'experimental.local_splitscreen=0'" if name == 's1-42' else
                    "-RequireResidency -Set 'experimental.local_splitscreen=1,game.difficulty=0,lod.high_detail_radius=2,lod.far_view_distance=6'")
        commands.append(f"# Stage exact save {package/leaf} after booking/backing up the rig.\n"
            f"powershell -NoProfile -ExecutionPolicy Bypass -File ./tools/run_staged_wii_hardware.ps1 "
            f"-WiiHost $wiiHost -DolPath $dol -ExpectedBuild '{stamp}' -AllowDirty -Profile {profile} "
            f"-SoakMinutes 30 -Seed 42 -SoakRoutePrefix '{package/'planned'}' -AutoloadName {leaf} {settings}\n"
            '# Restore/hash-check the card and release the rig after this profile.\n')
        print('PASS binding/readback ' + name, flush=True)
    (out/'runner-commands.ps1').write_text('\n'.join(commands), encoding='utf-8')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    global REPO
    parser.add_argument('--repo', type=Path, default=REPO,
                        help='clean checkout to build, hash and bind (default: this checkout)')
    parser.add_argument('--build-id', required=True, help='exact intended Wii release stamp')
    parser.add_argument('--commit', default='HEAD', help='commit checked out cleanly in the main checkout')
    args = parser.parse_args()
    REPO = args.repo.resolve(strict=True)
    if not re.fullmatch(r'[A-Za-z0-9_.+-]{1,95}', args.build_id):
        parser.error('exact ASCII release stamp required')
    head = clean_commit(args.build_id, args.commit)
    os.environ['CAVEWII_SOAK_REPO'] = str(REPO)
    os.environ['PATH'] = 'C:/msys64/ucrt64/bin;' + os.environ['PATH']
    out = shared_output()
    print('OUTPUT ' + str(out), flush=True)
    result = dict(status='FAIL', cause='interrupted before completion', directory=str(out),
                  build_id=args.build_id,
                  head=head)
    try:
        files, digest = source_set()
        frozen = frozen_inputs()
        # Tests/build recipes/observer scripts are also part of replay identity.
        inputs = [REPO/'CMakeLists.txt', REPO/'CMakePresets.json',
                  REPO/'tests/test_autopilot_death_recovery.c', REPO/'tests/test_soak_portal_setup.c',
                  JOB/'alternate25-prep/build_parser25.py', JOB/'test_r5_current_binding.ps1']
        inputs += list(JOB.glob('r5_*.py')) + list(Path(__file__).resolve().parent.glob('*rebind*.py'))
        input_hashes = {str(p): sha(p) for p in inputs}
        write(out/'inputs.json', dict(source_files=files, source_digest=digest,
                                     frozen_inputs=frozen, tooling=input_hashes))
        with clone_build():
            replay(out)
            if clean_commit(args.build_id, args.commit) != head:
                raise ValueError('checkout commit changed during replay')
            if source_set() != (files, digest) or any(sha(p) != h for p, h in input_hashes.items()):
                raise ValueError('source or replay tooling changed during run; retained attempt refuses')
            counts = check_motion(out)
            evidence = dict(input_hashes)
            for folder in ('native-prep', 'native-build', 's12-equivalence', 's3-handoff-prep',
                           's3-handoff', 's3-prep', 's3-build', 's3-native'):
                for path in (out/folder).iterdir():
                    if path.is_file():
                        evidence[str(path)] = sha(path)
            proof = dict(schema='CWSOAK_REBIND1', status='PASS', directory=str(out),
                         head=result['head'], source_files=files, source_digest=digest,
                         frozen_inputs=frozen, evidence=evidence, motion_counts=counts)
            write(out/'proof.json', proof)
            require_current(out/'proof.json')
            bind(out, args.build_id)
            require_current(out/'proof.json')
            if clean_commit(args.build_id, args.commit) != head:
                raise ValueError('checkout commit changed during binding')
        result.update(status='PASS', cause=None, source_digest=digest, motion_counts=counts,
                      proof_sha256=sha(out/'proof.json'), commands=str(out/'runner-commands.ps1'))
        # Only a fully successful batch can replace the convenience pointer.
        pointer = out/'current.json'
        write(pointer, result)
        os.replace(pointer, JOB/'rebind-current.json')
        print(json.dumps(result), flush=True)
    except BaseException as error:
        result['cause'] = str(error)
        raise
    finally:
        write(out/'result.json', result)


if __name__ == '__main__':
    main()
