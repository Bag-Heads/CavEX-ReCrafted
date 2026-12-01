"""Offline save-copy provenance; opaque payload fixtures, no native helper/world."""
import copy
import hashlib
import json
import os
import subprocess
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import plan_soak_route as planner


class SaveProvenanceTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='cw_save_provenance_')
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.original = self.root / 'original'
        self.original.mkdir()
        # Hash/copy treats these bytes as opaque. Production NBT/TE semantics
        # are exercised by the separate native fixture tests, never claimed here.
        self.payloads = {
            'level.dat': b'primary metadata\x00\xff',
            'level.dat_old': b'previous metadata',
            'region/r.-1.0.mcr': b'Overworld chunks and chest/furnace TE payloads\x00',
            'DIM-1/region/r.0.-2.mcr': b'Nether chunks and spawner TE payloads\xff',
            'data/map_7.dat': b'map dimension/center/pixels',
            'players/guest.dat': b'guest position/inventory',
            'stats/stats.json': b'{"played":123}',
        }
        for name, data in self.payloads.items():
            path = self.original / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        (self.original / 'empty-kept-directory').mkdir()
        self.repo = self.root / 'source-repo'
        (self.repo / 'source/worldgen').mkdir(parents=True)
        (self.repo / 'source/worldgen/unit.c').write_text('/* source identity fixture */\n')
        (self.repo / 'tools').mkdir()
        (self.repo / 'tools/soak_terrain.c').write_text('/* helper source identity */\n')
        self.source_hash = planner.generator_digest(self.repo)
        self.manifest = dict(schema='CWSOAK_FIXTURE1', seal='SHA256', seed=12345,
                             build_id='proof_11.05', generator_source_sha256=self.source_hash,
                             save_files=self.expected_hashes())
        self.destination = self.root / 'clone'

    def expected_hashes(self):
        return {name: hashlib.sha256(data).hexdigest() for name, data in self.payloads.items()}

    @staticmethod
    def snapshot(root):
        result = {}
        for path in sorted(Path(root).rglob('*')):
            name = path.relative_to(root).as_posix()
            if path.is_symlink() or path.is_junction():
                result[name] = ('link', str(path.resolve()))
            elif path.is_file():
                result[name] = ('bytes', path.read_bytes())
            elif path.is_dir():
                result[name] = ('directory',)
        return result

    def clone(self, manifest=None, destination=None, source=None):
        return planner.clone_fixture(source or self.original,
            self.manifest if manifest is None else manifest,
            self.destination if destination is None else destination,
            12345, 'proof_11.05', self.repo)

    def assert_refused_before_creation(self, manifest=None, destination=None, source=None):
        destination = self.destination if destination is None else destination
        before = self.snapshot(self.original)
        with self.assertRaises(ValueError):
            self.clone(manifest=manifest, destination=destination, source=source)
        self.assertEqual(self.snapshot(self.original), before)
        self.assertFalse(Path(destination).exists())

    def link(self, path, target):
        try:
            path.symlink_to(target, target_is_directory=target.is_dir())
        except OSError as error:
            # Directory junctions require no Windows symlink privilege and
            # exercise the same refusal requirement on developer machines.
            if os.name == 'nt' and target.is_dir():
                try:
                    import _winapi
                    _winapi.CreateJunction(str(target), str(path))
                    return
                except (OSError, AttributeError):
                    pass
            self.skipTest('OS cannot create owned link fixture: '+str(error))

    def test_hashes_cover_both_dimensions_and_all_payload_classes(self):
        self.assertEqual(planner.save_hashes(self.original), self.expected_hashes())

    def test_exact_copy_marker_and_original_unchanged(self):
        before = self.snapshot(self.original)
        self.assertEqual(self.clone(), self.expected_hashes())
        self.assertEqual(planner.save_hashes(self.destination), self.expected_hashes())
        self.assertEqual((self.destination / 'CWSOAK_OWNED_CLONE').read_bytes(),
            f'CWSOAK_OWNED_CLONE 1 12345 {self.source_hash}\n'.encode('ascii'))
        clone_snapshot = self.snapshot(self.destination)
        clone_snapshot.pop('CWSOAK_OWNED_CLONE')
        self.assertEqual(clone_snapshot, before)
        self.assertEqual(self.snapshot(self.original), before)

    def test_wrong_seed_build_source_or_seal_refuses_before_copy(self):
        for field, value in [('seed',42), ('build_id','other_build'),
                             ('generator_source_sha256','0'*64), ('seal','UNSEALED')]:
            with self.subTest(field=field):
                manifest = copy.deepcopy(self.manifest)
                manifest[field] = value
                self.assert_refused_before_creation(manifest)

    def test_changed_source_repository_refuses_before_copy(self):
        (self.repo / 'source/worldgen/unit.c').write_text('/* changed source */\n')
        self.assert_refused_before_creation()

    def test_changed_payloads_in_each_dimension_and_te_refuse(self):
        for name in self.payloads:
            with self.subTest(payload=name):
                path = self.original / name
                before = path.read_bytes()
                path.write_bytes(before+b' changed')
                self.assert_refused_before_creation()
                path.write_bytes(before)

    def test_added_and_removed_payloads_refuse(self):
        added = self.original / 'DIM-1/unexpected-tile-entities.dat'
        added.write_bytes(b'new persisted payload')
        self.assert_refused_before_creation()
        added.unlink()
        removed = self.original / 'players/guest.dat'
        removed.unlink()
        self.assert_refused_before_creation()

    def test_missing_primary_refuses_without_using_old(self):
        (self.original / 'level.dat').unlink()
        self.assert_refused_before_creation()
        self.assertTrue((self.original / 'level.dat_old').is_file())
        self.assertFalse((self.original / 'level.dat').exists())

    def test_existing_destination_and_original_are_preserved(self):
        self.destination.mkdir()
        (self.destination / 'sentinel').write_bytes(b'existing destination')
        before, original_before = self.snapshot(self.destination), self.snapshot(self.original)
        with self.assertRaises(ValueError):
            self.clone()
        self.assertEqual(self.snapshot(self.destination), before)
        self.assertEqual(self.snapshot(self.original), original_before)

    def test_destination_inside_source_refuses(self):
        self.assert_refused_before_creation(destination=self.original/'nested-clone')

    def test_source_itself_or_existing_ancestor_refuses(self):
        before = self.snapshot(self.original)
        for destination in (self.original, self.root):
            with self.subTest(destination=destination), self.assertRaises(ValueError):
                self.clone(destination=destination)
        self.assertEqual(self.snapshot(self.original), before)

    def test_file_link_inside_source_refuses(self):
        self.link(self.original/'linked-primary', self.original/'level.dat')
        self.assert_refused_before_creation()

    def test_directory_link_inside_source_refuses(self):
        self.link(self.original/'linked-region', self.original/'region')
        self.assert_refused_before_creation()

    def test_root_directory_link_refuses_before_copy(self):
        alias = self.root/'original-alias'
        self.link(alias, self.original)
        self.assert_refused_before_creation(source=alias)

    def test_destination_parent_link_refuses_before_copy(self):
        target = self.root/'destination-parent'
        target.mkdir()
        alias = self.root/'destination-parent-alias'
        self.link(alias, target)
        self.assert_refused_before_creation(destination=alias/'new-clone')

    def test_nested_marker_filename_is_sealed_payload(self):
        nested = self.original/'data/CWSOAK_OWNED_CLONE'
        nested.write_bytes(b'a payload name is not a root ownership exemption')
        self.assertIn('data/CWSOAK_OWNED_CLONE', planner.save_hashes(self.original))

    def test_source_ownership_marker_refuses_before_copy(self):
        (self.original/'CWSOAK_OWNED_CLONE').write_bytes(b'previous owner marker')
        self.assert_refused_before_creation()

    def test_capture_saved_outputs_inside_original_refuse_before_helper(self):
        # No subprocess/native provider runs: crossing this mock boundary is
        # itself a failed admission, even if a post-write hash check would fail.
        self.clone()
        manifest_path = self.root/'fixture.json'
        manifest_path.write_text(json.dumps(self.manifest))
        before = self.snapshot(self.original)
        with mock.patch.object(planner, 'run_helper', side_effect=RuntimeError('native must not run')) as run:
            try:
                planner.capture_saved(self.repo/'tools/soak_terrain.c', self.original,
                    manifest_path, self.destination, 12345, 'proof_11.05', 0,
                    (0,0,0,0), self.original/'forbidden.bin', self.root/'capture.json', self.repo)
            except (ValueError, RuntimeError):
                pass
            run.assert_not_called()
        self.assertEqual(self.snapshot(self.original), before)

    def test_capture_saved_unsealed_original_refuses_before_helper(self):
        self.clone()
        manifest = copy.deepcopy(self.manifest)
        manifest['seal'] = 'UNSEALED'
        manifest_path = self.root/'unsealed-fixture.json'
        manifest_path.write_text(json.dumps(manifest))
        before = self.snapshot(self.original)
        with mock.patch.object(planner, 'run_helper', side_effect=RuntimeError('native must not run')) as run:
            try:
                planner.capture_saved(self.repo/'tools/soak_terrain.c', self.original,
                    manifest_path, self.destination, 12345, 'proof_11.05', 0,
                    (0,0,0,0), self.root/'capture.bin', self.root/'capture.json', self.repo)
            except (ValueError, RuntimeError):
                pass
            run.assert_not_called()
        self.assertEqual(self.snapshot(self.original), before)

    def test_make_fixture_manifest_nested_in_save_refuses_before_helper(self):
        directory = self.root/'new-fixture'
        with mock.patch.object(planner, 'run_helper', side_effect=RuntimeError('native must not run')) as run:
            try:
                planner.make_portal_fixture(self.repo/'tools/soak_terrain.c',
                    12345, (0,64,0), 1, directory, directory/'fixture.json',
                    'proof_11.05', self.repo)
            except (ValueError, RuntimeError):
                pass
            run.assert_not_called()
        self.assertFalse(directory.exists())


class SavedCaptureChainTests(unittest.TestCase):
    setUp = SaveProvenanceTests.setUp
    expected_hashes = SaveProvenanceTests.expected_hashes
    snapshot = staticmethod(SaveProvenanceTests.snapshot)

    def prepare(self):
        self.manifest.update(natural=True, save_payloads_persisted=True)
        self.fixture_receipt = self.root/'fixture.json'
        self.fixture_receipt.write_text(json.dumps(self.manifest))
        planner.clone_fixture(self.original,self.manifest,self.destination,
                              12345,'proof_11.05',self.repo)

    def capture(self, previous_manifest=None, label='capture', dimension=0):
        keywords = {} if previous_manifest is None else {'previous_manifest':previous_manifest}
        return planner.capture_saved(self.repo/'tools/soak_terrain.c',self.original,
            self.fixture_receipt,self.destination,12345,'proof_11.05',dimension,(0,0,0,0),
            self.root/(label+'.bin'),self.root/(label+'.json'),self.repo,**keywords)

    def assert_refused_before_native(self, previous_manifest=None):
        original = self.snapshot(self.original)
        clone = self.snapshot(self.destination)
        receipt = self.fixture_receipt.read_bytes()
        with mock.patch.object(planner,'run_helper',side_effect=RuntimeError('native boundary reached')) as run:
            try:
                self.capture(previous_manifest)
            except (ValueError,RuntimeError):
                pass
            run.assert_not_called()
        self.assertEqual(self.snapshot(self.original),original)
        self.assertEqual(self.snapshot(self.destination),clone)
        self.assertEqual(self.fixture_receipt.read_bytes(),receipt)
        self.assertFalse((self.root/'capture.json').exists())

    def test_edited_first_clone_refuses_before_native(self):
        self.prepare()
        (self.destination/'region/r.-1.0.mcr').write_bytes(b'edited old-flat chunk payload')
        self.assert_refused_before_native()

    def test_first_clone_all_payload_classes_extra_missing_marker_refuse(self):
        self.prepare()
        for name,value in self.payloads.items():
            path=self.destination/name
            path.write_bytes(bytes(byte ^ 1 for byte in value))
            self.assert_refused_before_native()
            path.write_bytes(value)
            path.unlink()
            self.assert_refused_before_native()
            path.write_bytes(value)
        extra=self.destination/'extra.dat'
        extra.write_bytes(b'extra edited payload')
        self.assert_refused_before_native()
        extra.unlink()
        marker=self.destination/'CWSOAK_OWNED_CLONE'
        marker.write_bytes(b'wrong clone marker')
        self.assert_refused_before_native()

    def fake_native(self,command,resource_path,*_):
        # This unit proves wrapper admission/sealing only. Native worldgen,
        # terrain export and save roundtrip are deliberately not simulated.
        dimension=int(command[6])
        (self.destination/'data'/f'generated{dimension}.dat').write_bytes(b'controlled native boundary output')
        Path(command[-2]).write_bytes(b'opaque unit terrain export')
        Path(command[-1]).write_text(json.dumps(dict(schema='CWSOAK1',
            seed=12345,dimension=dimension,generator_source_sha256=self.source_hash,
            save_payloads_persisted=True,resident_high_water=1)))
        Path(resource_path).write_text('{}')
        return dict(exit=0,cause=None)

    def admit_mock_capture(self,previous=None,label='capture',dimension=0):
        with mock.patch.object(planner,'run_helper',side_effect=self.fake_native), \
             mock.patch.object(planner,'Terrain',return_value=object()), \
             mock.patch.object(planner,'validate_manifest'):
            return self.capture(previous,label,dimension)

    def test_ow_then_nether_require_exact_preceding_seal(self):
        self.prepare()
        original=self.snapshot(self.original)
        _,first=self.admit_mock_capture()
        prior=self.root/'capture.json'
        prior_bytes=prior.read_bytes()
        self.assertEqual(first['save_files_full'],planner.world_file_records(self.destination))
        self.assertIn('CWSOAK_OWNED_CLONE',first['save_files_full'])
        with mock.patch.object(planner,'run_helper') as run:
            with self.assertRaises(ValueError):
                self.capture(label='without-prior',dimension=-1)
            run.assert_not_called()
        _,second=self.admit_mock_capture(prior,'nether',-1)
        self.assertEqual(second['previous_manifest_sha256'],planner.sha256(prior))
        self.assertEqual(second['input_save_files_full'],first['save_files_full'])
        self.assertEqual(second['save_files_full'],planner.world_file_records(self.destination))
        self.assertEqual(prior.read_bytes(),prior_bytes)
        self.assertEqual(self.snapshot(self.original),original)

    def test_previous_seal_cannot_launder_mutation_or_wrong_identity(self):
        self.prepare()
        _,first=self.admit_mock_capture()
        prior=self.root/'capture.json'
        frozen=prior.read_bytes()
        for field,value in (('schema','CWSOAK_FIXTURE1'),('seal','UNSEALED'),('natural',False),
                            ('save_payloads_persisted',False),('seed',42),('build_id','wrong'),
                            ('generator_source_sha256','f'*64),('original_manifest_sha256','f'*64),
                            ('save_files_full',{}),('save_files',{})):
            changed=copy.deepcopy(first);changed[field]=value
            prior.write_text(json.dumps(changed))
            with mock.patch.object(planner,'run_helper') as run:
                with self.assertRaises(ValueError):
                    self.capture(prior,'next',-1)
                run.assert_not_called()
        prior.write_bytes(frozen)
        for name,value in self.payloads.items():
            payload=self.destination/name
            payload.write_bytes(bytes(byte ^ 1 for byte in value))
            with mock.patch.object(planner,'run_helper') as run:
                with self.assertRaises(ValueError):
                    self.capture(prior,'next',-1)
                run.assert_not_called()
            payload.write_bytes(value)
        extra=self.destination/'extra.dat';extra.write_bytes(b'extra')
        with mock.patch.object(planner,'run_helper') as run:
            with self.assertRaises(ValueError):
                self.capture(prior,'next',-1)
            run.assert_not_called()
        self.assertEqual(prior.read_bytes(),frozen)

    def test_partial_native_failure_does_not_reseal_or_admit_old_prior(self):
        self.prepare()
        def failed(*_):
            (self.destination/'level.dat_old').write_bytes(b'partial native mutation')
            raise ValueError('controlled native failure')
        with mock.patch.object(planner,'run_helper',side_effect=failed):
            with self.assertRaises(ValueError):self.capture()
        self.assertFalse((self.root/'capture.json').exists())
        self.assert_refused_before_native()

    def test_saved_capture_world_companion_requires_complete_marker_record(self):
        self.prepare()
        _,receipt=self.admit_mock_capture()
        prefix=self.root/'planned'
        Path(str(prefix)+'.p0.route').write_text(
            'CWSOAK_ROUTE 1 proof_11.05 12345 0 0 1800 2\n0 64 0\n1 64 0\n')
        world=planner.write_world_provenance(self.destination,receipt,prefix,
            12345,'proof_11.05',self.repo)
        world.unlink()
        for field in ('save_files_full','CWSOAK_OWNED_CLONE'):
            changed=copy.deepcopy(receipt)
            if field=='save_files_full':changed.pop(field)
            else:changed['save_files_full'].pop(field)
            with self.assertRaises(ValueError):
                planner.write_world_provenance(self.destination,changed,prefix,
                    12345,'proof_11.05',self.repo)
        self.assertFalse(world.exists())


class WorldCompanionTests(unittest.TestCase):
    setUp = SaveProvenanceTests.setUp
    expected_hashes = SaveProvenanceTests.expected_hashes
    snapshot = staticmethod(SaveProvenanceTests.snapshot)

    def prepare(self, actors=1):
        self.prefix = self.root/'planned'
        for actor in range(actors):
            Path(str(self.prefix)+f'.p{actor}.route').write_text(
                f'CWSOAK_ROUTE 1 proof_11.05 12345 {actor} 0 1800 2\n0 64 0\n1 64 0\n')
        self.manifest.update(natural=True, save_payloads_persisted=True)
        return self.manifest

    def emit(self, receipt=None, **kwargs):
        return planner.write_world_provenance(self.original,
            self.manifest if receipt is None else receipt, self.prefix, 12345,
            'proof_11.05', self.repo, **kwargs)

    def refused(self, receipt=None, **kwargs):
        before = self.snapshot(self.original)
        with self.assertRaises((ValueError, OSError)):
            self.emit(receipt, **kwargs)
        self.assertEqual(self.snapshot(self.original), before)
        self.assertFalse(Path(str(self.prefix)+'.world').exists())

    def test_native_complete_records_actor_binding_and_no_overwrite(self):
        self.prepare(2)
        before = self.snapshot(self.original)
        path = self.emit(actors=2)
        tokens = path.read_text().split()
        self.assertEqual(tokens[:7], ['CWSOAK_WORLD','1','proof_11.05','12345',
            self.original.name.encode().hex(),'2',str(len(self.payloads))])
        self.assertEqual(tokens[7:11], ['0',planner.sha256(Path(str(self.prefix)+'.p0.route')),
            '1',planner.sha256(Path(str(self.prefix)+'.p1.route'))])
        rows = [tokens[i:i+3] for i in range(11,len(tokens),3)]
        names = [bytes.fromhex(row[0]).decode() for row in rows]
        self.assertEqual(names, sorted(self.payloads,key=str.lower))
        for name, row in zip(names, rows):
            self.assertEqual(int(row[1]), len(self.payloads[name]))
            self.assertEqual(row[2], self.expected_hashes()[name])
        self.assertEqual(self.snapshot(self.original), before)
        frozen = path.read_bytes()
        with self.assertRaises(ValueError):
            self.emit(actors=2)
        self.assertEqual(path.read_bytes(), frozen)

    def test_only_verified_receipts_and_current_source_seed_build(self):
        self.prepare()
        self.refused(selected_leaf='a different selected directory')
        for key, value in (('schema','arbitrary'),('seal','UNSEALED'),('seed',42),
                           ('build_id','wrong'),('natural',False),
                           ('save_payloads_persisted',False),('generator_source_sha256','f'*64)):
            receipt = copy.deepcopy(self.manifest)
            receipt[key] = value
            self.refused(receipt)

    def test_python_unicode_actual_leaf_roundtrip(self):
        self.prepare()
        renamed = self.root/'Snow \N{SNOWMAN}'
        self.original.rename(renamed)
        self.original = renamed
        text = self.emit().read_text()
        self.assertEqual(bytes.fromhex(text.split()[4]).decode(),self.original.name)

    def test_same_size_mutation_missing_extra_backup_nether_guest_refuse(self):
        self.prepare()
        for name, value in self.payloads.items():
            path = self.original/name
            path.write_bytes(bytes(byte ^ 1 for byte in value))
            self.refused()
            path.write_bytes(value)
        extra = self.original/'extra.dat'
        extra.write_bytes(b'old same-seed flat chunk')
        self.refused()
        extra.unlink()
        primary = self.original/'level.dat'
        primary.unlink()
        self.refused()

    def test_validated_clone_marker_is_included_not_excluded(self):
        self.prepare()
        marker = self.original/'CWSOAK_OWNED_CLONE'
        marker.write_text(f'CWSOAK_OWNED_CLONE 1 12345 {self.source_hash}\n',newline='\n')
        text = self.emit().read_text()
        self.assertIn('CWSOAK_OWNED_CLONE'.encode().hex(),text)
        Path(str(self.prefix)+'.world').unlink()
        marker.write_text('wrong marker\n')
        self.refused()

    def test_fresh_empty_receipt_exact_file_set(self):
        self.prefix = self.root/'fresh-route'
        Path(str(self.prefix)+'.p0.route').write_text(
            'CWSOAK_ROUTE 1 proof_11.05 12345 0 0 1800 2\n0 64 0\n1 64 0\n')
        fresh = self.root/'fresh'
        route = dict(seed=12345,build_id='proof_11.05',player=0,dimension=0,start=(0,64,0))
        receipt = planner.write_start_save(route,fresh)
        repo = Path(planner.__file__).resolve().parents[1]
        output = planner.write_world_provenance(fresh,receipt,self.prefix,12345,'proof_11.05',repo)
        self.assertIn('6c6576656c2e646174',output.read_text())
        output.unlink()
        receipt_path = self.root/'fresh-receipt.json'
        receipt_path.write_text(json.dumps(receipt))
        run = subprocess.run([sys.executable,str(planner.__file__),'world',
            '--directory',str(fresh),'--receipt',str(receipt_path),
            '--controller-prefix',str(self.prefix),'--seed','12345',
            '--build-id','proof_11.05'],capture_output=True,text=True,timeout=30)
        self.assertEqual(run.returncode,0,run.stdout+run.stderr)
        self.assertTrue(output.exists())
        output.unlink()
        old_flat = fresh/'region'/'r.0.0.mcr'
        old_flat.write_bytes(b'same seed, debug-flat old save')
        before = self.snapshot(fresh)
        with self.assertRaises(ValueError):
            planner.write_world_provenance(fresh,receipt,self.prefix,12345,'proof_11.05',repo)
        self.assertEqual(self.snapshot(fresh),before)
        self.assertFalse(output.exists())

    def test_hardlinks_symlinks_and_parent_junctions_refuse(self):
        self.prepare()
        target = self.root/'outside.dat'
        target.write_bytes(b'outside')
        link = self.original/'link.dat'
        os.link(target,link)
        self.refused()
        link.unlink()
        try:
            link.symlink_to(target)
        except OSError:
            if os.name != 'nt':
                raise
            junction = self.root/'junction'
            created = subprocess.run(['cmd','/c','mklink','/J',str(junction),str(self.original)],
                capture_output=True,text=True)
            self.assertEqual(created.returncode,0,created.stdout+created.stderr)
            try:
                with self.assertRaises(ValueError):
                    planner.world_file_records(junction)
            finally:
                junction.rmdir()
        else:
            self.refused()
            link.unlink()

    def test_portable_names_case_aliases_and_bounds(self):
        self.prepare()
        for bad in ('..','a.','CON.txt','NUL','a:b','a/b','caf\N{LATIN SMALL LETTER E WITH ACUTE}','a'*256):
            with self.assertRaises(ValueError):
                planner.world_component(bad)
        for bad in ('a'*64,'..','COM1.txt','a/b','a ','\ud800'):
            with self.assertRaises(ValueError):
                planner.world_component(bad,leaf=True)
        self.assertEqual(len(planner.world_component('a'*63,leaf=True)),63)
        planner.world_relative('a'*255+'/'+ 'b'*255)
        planner.world_relative('/'.join(['a']*32+['file']))
        for bad in ('a'*255+'/'+ 'b'*256, '/'.join(['a']*33+['file'])):
            with self.assertRaises(ValueError):
                planner.world_relative(bad)
        with mock.patch.object(planner,'WORLD_FILES',1):
            self.refused()
        with mock.patch.object(planner,'WORLD_ENTRIES',1):
            self.refused()
        with mock.patch.object(planner,'WORLD_BYTES',10):
            self.refused()
        with mock.patch.object(planner,'WORLD_DEPTH',0):
            self.refused()
        if os.name != 'nt':
            (self.original/'LEVEL.DAT').write_bytes(b'case alias')
            self.refused()

    def test_atomic_publish_rechecks_mutation_and_leaves_no_temporary(self):
        self.prepare()
        original = planner.world_file_records
        calls = 0
        def mutated(directory):
            nonlocal calls
            calls += 1
            if calls == 2:
                (self.original/'extra.dat').write_bytes(b'concurrent edit')
            return original(directory)
        with mock.patch.object(planner,'world_file_records',side_effect=mutated):
            with self.assertRaises(ValueError):
                self.emit()
        self.assertFalse(Path(str(self.prefix)+'.world').exists())
        self.assertFalse(list(self.root.glob('.cw-world-*')))


if __name__ == '__main__':
    unittest.main()
