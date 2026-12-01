"""Route graph safety/provenance regressions; native captures are separate proof."""
import importlib.util
import json
import gzip
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import plan_soak_route as planner


class Fixture:
    dimension = 0
    seed = 12345

    def __init__(self):
        self.blocks = {}
        self.columns = {}
        self.chunks = {}

    def block(self, x, y, z):
        if not (-20 <= x <= 20 and -20 <= z <= 20 and 0 <= y < 128):
            return 255
        return self.blocks.get((x, y, z), 1 if y < 64 else 0)

    def biome(self, x, z):
        return 9

    stands = planner.Terrain.stands
    step_ok = planner.Terrain.step_ok
    neighbors = planner.Terrain.neighbors


class RouteTests(unittest.TestCase):
    def test_changed_planner_snapshot_refuses_before_search_or_publication(self):
        with mock.patch.object(planner,'planner_digest',return_value='changed'):
            with self.assertRaisesRegex(ValueError,'source changed'):
                planner.plan(Fixture(),(0,64,0),5,12345,'build',require_variety=False)
        route=planner.plan(Fixture(),(0,64,0),5,12345,'build',require_variety=False)
        route['planner_bundle_sha256']='stale'
        with tempfile.TemporaryDirectory() as directory:
            output=Path(directory)/'route.json'
            with self.assertRaisesRegex(ValueError,'different planner'):
                planner.write_route(route,output)
            self.assertFalse(output.exists())

    def test_exterior_mode_is_immutable_and_not_applied_to_nether(self):
        with tempfile.TemporaryDirectory() as directory:
            path=Path(directory)/'capture.bin'
            for dimension,expected in ((0,16),(-1,0)):
                path.write_bytes(planner.HEADER.pack(planner.MAGIC,12345,dimension,0,0,0,0,1)
                                 + struct.pack('<ii',0,0)+bytes(33024))
                terrain=planner.Terrain(path)
                self.assertEqual(terrain.surface_depth,expected)
                with self.assertRaises(AttributeError):
                    terrain.surface_depth=1
            with self.assertRaisesRegex(ValueError,'Nether routes'):
                planner.Terrain(path,surface_depth=16)

    def test_steady_outward_route(self):
        terrain = Fixture()
        path = planner.search(terrain, (0, 64, 0), (0, 1), 16)
        self.assertEqual(path[-1], (0, 64, 16))
        self.assertTrue(planner.validate(terrain, path, terrain.seed))

    def test_tree_obstacle_steered_around(self):
        terrain = Fixture()
        for y in range(64, 70):
            terrain.blocks[0, y, 3] = 17
        path = planner.search(terrain, (0, 64, 0), (0, 1), 10)
        self.assertNotIn((0, 64, 3), path)
        self.assertTrue(any(x != 0 for x, _, _ in path))
        planner.validate(terrain, path, terrain.seed)

    def test_seed_mismatch_refused(self):
        with self.assertRaisesRegex(ValueError, 'seed'):
            planner.validate(Fixture(), [(0, 64, 0)], 42)
        with self.assertRaisesRegex(ValueError, 'seed'):
            planner.plan(Fixture(), (0, 64, 0), 10, 42, 'build')

    def test_greedy_detour_shortening_keeps_checked_edges_and_endpoints(self):
        terrain = Fixture()
        for y in range(64,70):
            terrain.blocks[0,y,3] = 17
        path = ([(x,64,0) for x in range(0,-11,-1)]
                + [(-10,64,z) for z in range(1,11)]
                + [(x,64,10) for x in range(-9,1)])
        planner.validate(terrain,path,12345)
        result = planner.shorten_path(terrain,path)
        self.assertEqual(result[0],path[0])
        self.assertEqual(result[-1],path[-1])
        self.assertLess(len(result),len(path))
        self.assertNotIn((0,64,3),result)
        planner.validate(terrain,result,12345)

    def test_paired_s2_routes_require_divergence_and_matching_identity(self):
        host = dict(schema='cavewii-soak-route-v1',seed=12345,build_id='build',
                    player=0,dimension=0,seconds=660,
                    waypoints=[(0,64,z) for z in range(1585)])
        guest = [(x,64,0) for x in range(1585)]
        host_trace = [[second*1000,0.5,0.5+2.4*second] for second in range(661)]
        guest_trace = [[second*1000,0.5+2.4*second,0.5] for second in range(661)]
        host['static_body_replay'] = dict(walk_trace=host_trace)
        result = planner.validate_pair_schedule(host,guest,12345,'build',660,1,0,guest_trace)
        self.assertGreaterEqual(result['min_separation_blocks'],256)
        with self.assertRaisesRegex(ValueError,'separation'):
            planner.validate_pair_schedule(host,host['waypoints'],12345,'build',660,1,0,host_trace)
        with self.assertRaisesRegex(ValueError,'identity'):
            planner.validate_pair_schedule(host,guest,42,'build',660,1,0)
        with self.assertRaisesRegex(ValueError,'identity'):
            planner.validate_pair_schedule(host,guest,12345,'build',660,1,-1)

    def test_radial_deadlines_do_not_grant_free_detour_motion(self):
        path = [(0,64,0),(0,64,1),(1,64,1),(0,64,1),(0,64,2)]
        deadlines = planner.radial_deadlines(path,660)
        self.assertEqual(deadlines[0],0)
        self.assertEqual(deadlines[-1],660000)
        self.assertEqual(deadlines[2],deadlines[3])
        with self.assertRaisesRegex(ValueError,'actual body trace'):
            planner.validate_schedule(path,660)
        with self.assertRaisesRegex(ValueError,'outward radius'):
            planner.radial_deadlines([(0,64,0),(0,64,0)],660)

    def test_exterior_envelope_refuses_deep_cave_without_editing_blocks(self):
        terrain = Fixture()
        for y in (10,11,12):
            terrain.blocks[0,y,0] = 0
        self.assertIn(10,terrain.stands(0,0))
        original = dict(terrain.blocks)
        terrain.columns.clear()
        terrain.surface_depth = 16
        self.assertNotIn(10,terrain.stands(0,0))
        self.assertIn(64,terrain.stands(0,0))
        self.assertEqual(original,terrain.blocks)

    def test_thick_overhang_may_be_refused_by_explicit_exterior_scope(self):
        terrain = Fixture()
        for y in range(70,91):
            terrain.blocks[0,y,0] = 1
        self.assertIn(64,terrain.stands(0,0))
        terrain.columns.clear()
        terrain.surface_depth = 16
        self.assertNotIn(64,terrain.stands(0,0))
        self.assertIn(91,terrain.stands(0,0))

    def test_jump_is_one_block_not_auto_step(self):
        terrain = Fixture()
        terrain.blocks[0, 64, 1] = 1
        self.assertTrue(terrain.step_ok((0, 64, 0), (0, 65, 1)))
        terrain.blocks[0, 66, 0] = 1
        self.assertFalse(terrain.step_ok((0, 64, 0), (0, 65, 1)))

    def test_two_block_ascent_and_four_block_drop_rejected(self):
        terrain = Fixture()
        self.assertFalse(terrain.step_ok((0, 64, 0), (0, 66, 1)))
        self.assertFalse(terrain.step_ok((0, 64, 0), (0, 60, 1)))

    def test_diagonal_corner_cut_rejected(self):
        self.assertFalse(Fixture().step_ok((0, 64, 0), (1, 64, 1)))

    def test_lava_fire_cactus_and_deep_water_rejected(self):
        for block in (8, 9, 10, 11, 51, 81):
            terrain = Fixture()
            terrain.blocks[0, 64, 1] = block
            self.assertNotIn(64, terrain.stands(0, 1))

    def test_cactus_neighbor_rejected(self):
        terrain = Fixture()
        terrain.blocks[1, 64, 1] = 81
        self.assertNotIn(64, terrain.stands(0, 1))

    def test_flat_fixture_cannot_claim_stress_variety(self):
        terrain = Fixture()
        for strategy in ('astar', 'time'):
            with self.subTest(strategy=strategy), self.assertRaisesRegex(ValueError, 'biomes'):
                planner.plan(terrain, (0, 64, 0), 5, 12345, 'build', seconds=2,
                             search_strategy=strategy)

    def test_time_mode_refuses_full_route_collision_beyond_timed_trace(self):
        original = planner.simulate_walk
        def collision_after_timed_window(terrain, path, seconds=None):
            if seconds is None:
                raise ValueError('complete-route body collision')
            return original(terrain, path, seconds)
        # Isolate body admission from biome variety on this tiny unit fixture.
        with mock.patch.object(planner, 'variety_error', return_value=None), \
             mock.patch.object(planner, 'simulate_walk', side_effect=collision_after_timed_window):
            with self.assertRaisesRegex(ValueError, 'complete-route body collision'):
                planner.plan(Fixture(), (0,64,0), 5, 12345, 'build', seconds=2,
                             search_strategy='time')

    def test_feature_evidence_uses_actual_blocks(self):
        terrain = Fixture()
        terrain.blocks[2, 64, 0] = 17
        terrain.blocks[-2, 63, 0] = 9
        terrain.blocks[0, 64, 2] = 78
        terrain.blocks[0, 70, 0] = 1
        stats = planner.segment_stats(terrain, [(0, 64, 0)])
        for key in ('forest', 'shore', 'snow', 'cave_or_overhang'):
            self.assertGreater(stats['features'][key], 0)
            self.assertIn(key, stats['witnesses'])

    def test_controller_header_binds_seed_build_actor_dimension_duration(self):
        route = planner.plan(Fixture(), (0, 64, 0), 5, 12345, 'abc_11.05',
                             require_variety=False)
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / 'route.json'
            controller = planner.write_route(route, output)
            self.assertEqual(controller.read_text().splitlines()[0],
                             'CWSOAK_ROUTE 1 abc_11.05 12345 0 0 1800 6')
            self.assertEqual(json.loads(output.read_text())['seed'], 12345)

    def test_truncated_and_wrong_magic_capture_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / 'capture.bin'
            output.write_bytes(b'short')
            with self.assertRaisesRegex(ValueError, 'truncated'):
                planner.Terrain(output)
            output.write_bytes(planner.HEADER.pack(b'BADMAGIC', 42, 0, 0, 0, 0, 0, 1))
            with self.assertRaisesRegex(ValueError, 'unsupported'):
                planner.Terrain(output)

    def test_capture_payload_is_bound_to_manifest(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / 'terrain.bin'
            ids = bytearray(32768)
            for x in range(16):
                for z in range(16):
                    for y in range(64):
                        ids[(x*16+z)*128+y] = 1
            binary.write_bytes(planner.HEADER.pack(planner.MAGIC, 12345, 0, 0, 0, 0, 0, 1)
                               + struct.pack('<ii', 0, 0)+ids+bytes([9])*256)
            repo = Path(__file__).resolve().parents[1]
            manifest = dict(schema='CWSOAK1', seed=12345, dimension=0,
                            bounds=[0, 0, 0, 0], chunks=1, halo=1,
                            load_order='x-major,z-minor',
                            population='server_world_load_chunk automatic 2x2 quadrants',
                            light_drain=True, simulation_ticks=0,
                            tile_entity_tables_initialized=True,
                            generator_source_sha256=planner.generator_digest(repo),
                            terrain_sha256=planner.sha256(binary))
            terrain = planner.Terrain(binary)
            planner.validate_manifest(terrain, manifest, repo, binary)
            manifest['seed'] = 42
            with self.assertRaisesRegex(ValueError, 'identity'):
                planner.validate_manifest(terrain, manifest, repo, binary)
            manifest['seed'] = 12345
            changed = bytearray(binary.read_bytes())
            changed[planner.HEADER.size+8+64] = 81
            binary.write_bytes(changed)
            with self.assertRaisesRegex(ValueError, 'sealed'):
                planner.validate_manifest(planner.Terrain(binary), manifest, repo, binary)

    def test_capture_alias_refused_without_invoking_helper(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / 'same'
            with self.assertRaisesRegex(ValueError, 'distinct'):
                planner.capture('missing-helper', 12345, 0, (0, 0, 0, 0),
                                output, output, Path(tmp)/'scratch', Path.cwd())

    def test_route_outputs_refuse_input_and_companion_aliases(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp)/'terrain.bin'
            output.write_bytes(b'original terrain')
            with self.assertRaisesRegex(ValueError, 'distinct'):
                planner.check_output_paths((output,), (output,))
            route = dict(player=0)
            with self.assertRaisesRegex(ValueError, 'distinct'):
                planner.write_route(route, Path(tmp)/'same.p0.route', Path(tmp)/'same')
            self.assertEqual(output.read_bytes(), b'original terrain')

    def test_route_build_stamp_fits_native_reader_before_any_write(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp)/'route.json'
            for build in ('', 'white space', 'x'*96, 'nonascii\u00e9'):
                with self.assertRaisesRegex(ValueError, 'ASCII stamp'):
                    planner.write_route(dict(player=0,build_id=build),output)
                self.assertFalse(output.exists())

    def test_static_body_replay_catches_low_ceiling_independently(self):
        terrain = Fixture()
        terrain.blocks[0, 64, 1] = 1
        terrain.blocks[0, 66, 0] = 1
        with self.assertRaisesRegex(ValueError, 'blocked'):
            planner.simulate_walk(terrain, [(0, 64, 0), (0, 65, 1)])

    def test_static_body_replay_accepts_one_block_jump(self):
        terrain = Fixture()
        terrain.blocks[0, 64, 1] = 1
        self.assertEqual(planner.simulate_walk(terrain, [(0, 64, 0), (0, 65, 1)])['status'], 'PASS')

    def test_existing_portal_egress_has_no_collision(self):
        terrain = Fixture()
        terrain.blocks[0,64,0] = terrain.blocks[0,65,0] = 90
        path = [(0,64,0),(0,64,1),(0,64,2)]
        self.assertTrue(planner.validate(terrain,path,12345))
        self.assertEqual(planner.simulate_walk(terrain,path)['status'],'PASS')

    def test_planned_stall_and_sideways_detour_refused_before_run(self):
        path = [(0, 64, z) for z in range(100)]
        path += [(x, 64, 99) for x in range(1, 100)]
        path += [(x, 64, 99) for x in range(98, -1, -1)]
        with self.assertRaisesRegex(ValueError, 'radial|outward'):
            planner.validate_schedule(path, 660)

    def test_start_fixture_generates_native_terrain_and_never_overwrites_save(self):
        from tutorial_world.worldgen_lib import decode_root, child
        route = planner.plan(Fixture(), (0,64,0), 5, 12345, 'abc_11.05',
                             require_variety=False)
        with tempfile.TemporaryDirectory() as tmp:
            directory=Path(tmp)/'start'
            receipt=planner.write_start_save(route,directory)
            self.assertEqual(receipt['authored_chunks'],0)
            self.assertEqual(list((directory/'region').iterdir()),[])
            _,root=decode_root(gzip.decompress((directory/'level.dat').read_bytes()))
            data=child(root,'Data')
            self.assertEqual(child(data,'RandomSeed').value,12345)
            self.assertEqual(child(data,'CaveWiiGenerator').value,1)
            pos=child(child(data,'Player'),'Pos')
            self.assertEqual([node.value for node in pos.value],[0.5,65.62,0.5])
            before=planner.sha256(directory/'level.dat')
            with self.assertRaises(FileExistsError):
                planner.write_start_save(route,directory)
            self.assertEqual(planner.sha256(directory/'level.dat'),before)

    def test_planner_deliberately_detours_to_missing_cave_witness(self):
        class LongFixture(Fixture):
            def block(self,x,y,z):
                if not (-80 <= x <= 80 and -80 <= z <= 256 and 0 <= y < 128):
                    return 255
                return self.blocks.get((x,y,z),1 if y < 64 else 0)

            def biome(self,x,z):
                return (4,8,7,9)[min(max(z//48,0),3)]

        terrain=LongFixture()
        terrain.blocks[2,64,10]=17
        terrain.blocks[2,63,80]=9
        terrain.blocks[0,64,120]=78
        terrain.blocks[0,63,60]=12
        terrain.blocks[16,70,64]=1
        path=[(0,64,z) for z in range(193)]
        self.assertNotIn('cave_or_overhang',planner.segment_stats(terrain,path)['features'])
        result,detours=planner.add_variety_detours(terrain,path)
        self.assertTrue(detours)
        self.assertIn('cave_or_overhang',planner.segment_stats(terrain,result)['features'])
        planner.validate(terrain,result,12345)


if __name__ == '__main__':
    unittest.main()
