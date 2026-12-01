# PRE-RED-3 FAST re-pin (2026-11-23; maintainer ruling 2026-10-11): 770a9f10e passes the
# old pins; FIRE-OVERLAY f185223ce adds ONE CRPC_LOCAL_PLAYER_FIRE (ordinal 65) client row per
# seed (the first publication of the host flag, off). Removing it and renumbering reproduces every old client byte;
# both server tapes and both render tapes unchanged. manifest.json prered3_fire_flag_repin.
# Previous ms2_12345_client.gz 93e2c5a9e16c6971298a6044e128080cf7addf991caf44a44b0fc29da3e88012
# Previous ms2_42_client.gz 34c987268f909cd4f5d5761f91a1f16b6c18e51a2531811cc78587fe9919e124
# SKYRED3 FAST re-pin (2026-11-08; maintainer ruling 2026-10-11): HEAD 8cfd45791
# reproduces old pins; complete candidate state/render walks identical 8/8.
# Local EmptyChunk delta drop moves client light at drain; render changes only 21
# dirty-generation fields. Both server tapes and seed42 render unchanged.
# Provenance/first differences: manifest.json skyred3_repin and idxcheck/skyred/RESULT-SKYRED3.md.
# Previous ms2_12345_client.gz f47101cd494efd3e66988dd1b8c1323022e5dc0fc303a895910e608615e311d2
# Previous ms2_12345_render.gz 1ec6964bacb71288a01281d24a7566d0a0c5c9d1fe35d0ebbe880b3e70d4eecb
# Previous ms2_42_client.gz 3edb42b895dcae14643db6e0766eb88a267abf5313203cfa465ea338c47738cb
# ci-1101/12 render FAST re-pin: P=354809385; accepted changes, old pins
# and first divergence in manifest.json ci_1101_12_render_repin.
# ci-1101/12 state FAST re-pin: P=354809385; accepted changes, old pins
# and first divergence in manifest.json ci_1101_12_state_repin.
# G9X-6 re-pin (maintainer ruling 3, 2026-10-14): Beta-published light republish
# (CRPC_CHUNK refresh of already-sent columns; server traces and seed-42 render
# byte-identical), evidence tmp/jobs/loop/G9X-6/RERECORD.md. G9X-6 hashes:
# ms2_12345_client.gz 664c35f577003a81697080217391d7e9c30db5749f76eb722f277c440467ea6c
# ms2_12345_render.gz 90ed95c15ec4389741ae38d33f2bc1fbb14a5b606db6380d790731a6911f3752
# ms2_42_client.gz 9ab89273df80881bd85c52bc574c29817ab3b0308f33c543a26974e0c3c12194
# Previous ms2_12345_client.gz 88bfe4d666987e06ee7bca4166e3cc9b296f9073d29b3d95833df755705f1fdb
# Previous ms2_12345_render.gz 7e127aa9a2e4a76415d811cdab85c71dd5c8258161c6fa115a562a0892e13d67
# Previous ms2_42_client.gz 98a01a06f8e1497c2574221f3f9bb4eed6d9a4bb0355bf34d2734344f9aa10f8
# L1 FAST re-pin (2026-10-12), prior compressed hashes retained:
# ms2_12345_client.gz 8bd1800b8dd2ed3453f02d39b3ad919889d18d9566ccf80a8f9e12110339f3a4
# ms2_12345_render.gz ea34467af55617ed4d2d1ca17160cbb32214cd9de30e827da7dbe5f22f904dba
# ms2_12345_server.gz 011aa0b893b11fbc5f30b98fbd833e6f68aeb8af36ec1966a0421f6f6858e83e
# ms2_42_client.gz a44cfd7e759e053aa0c76e2c74d97b4b8e0e8463f5e2941a5748718aba3185dd
# ms2_42_render.gz 07995fe37598101709dbe230ce272f4a590621c3c44712fadc162f613ef295f4
# ms2_42_server.gz a68911f12b9435ce252f9799b5499251e494ff20818a8d2e2a18d26162415ae4
# P reproduction + HEAD8/8: tests/golden/column_dedup/manifest.json l1_fast_repin.
# First differences inside generation setter/region changes: tick1 Sky and tick5 render.
# FINAL R6 FAST re-pin 2026-10-12: pre-R5 producer reproduces old pins;
# HEAD8/8 identical. First SERVER Sky differences tick107 (12345), tick5 (42),
# introduced by automatic load-time population (CFR ChunkProviderServer:67-95).
# Previous ms2_12345_client.gz b5a95d60c7c260c3403ebc1b0732f987ecc1cbcd72be5a9f053f16d33fec32ae
# Previous ms2_12345_server.gz a321db2cff63df72caa9775ae7e73e038c60cdd905834a8d04fae57795cf8d1b
# Previous ms2_42_client.gz c2f9ef73782f48efbf11d039658c472ef80b6e99da63af11ac3a29784c0e9e3d
# Previous ms2_42_server.gz f903a95d90b8f199b0fe5ff159ac9311e5ed21a5bba7b60ffca3c997ebe2ed1d
# Slice-2 coverage additions cannot replace or recapture the original walks.
# A second assertion beside their runtime byte comparison: literal slice-1
# SHA256s, independent of an editable capture manifest.
# Re-pinned 2026-09-27 (sixth time, lane C mob motion units S2 on 325a10e9,
# docs/intent/mob-motion-units.md; Astra rulings 2026-09-27) to the ms2 walks. The S1 tree
# 325a10e9 replays the bbdf6d6 walks exactly (test passes there); S2 moves them. First
# divergence, attributed: server stream seed 42 at server tick 17 (record 16) and seed
# 12345 at tick 575 (record 574) -- ONLY the block-id and metadata plane hashes move; the
# sky-light, block-light and heightmap planes and the resident chunk count are equal --
# i.e. a block changed by a mob-driven world callback (a mob walking or landing on a
# block: farmland trample / onEntityWalking, pressure plates) that now fires on a
# different tick because the mob's motion is Beta's (move-then-gravity, jump()
# (double)0.42F, knockBack at the hit, no engine auto-jump / ySize bank). The client
# streams follow that; the render streams keep identical sizes and mesh byte totals
# (23908016 / 27404872) with the moved cells' meshes changed. bbdf6d6 files removed
# (manifest.json keeps their hashes under previous_baseline).
# Previous pin, 2026-09-26 (fifth time, G4 assembly) to the bbdf6d6 walks: tree-heightmap
# 9afafd67 (trees read Beta's live getHeightValue, World.java:603-614) merged onto
# reed a3c02638 + growth-b 7e117359. Single-rule variants of the merged tree: tree
# reverted == 7e11735 exactly; reed + growth-b reverted == treehm's 9afafd6 exactly;
# mushroom draws reverted moves only seed-12345 state (first at server record 1151;
# the walk's only growth-b event is a brown mushroom spread at (40,63,252)).
# 7e11735 files removed (manifest.json keeps their hashes under previous_baseline).
# Previous pin, 2026-09-26 (fourth time, G4 assembly), to the 7e11735 walks: growth-b
# 7e117359 BlockMushroom.updateTick's two extra nextInt(3) [BlockMushroom.java:19-22]
# shifted the seed-12345 state walk at server tick 1644 (one brown mushroom spread
# at (34,26,296), the only growth-b event before the divergence; bisected + traced).
# Seed 42 and both render walks are byte-identical to a3c0263. a3c0263 files
# removed (manifest.json keeps their hashes under previous_baseline).
# Previous pin, 2026-09-26 (third time), to the a3c0263 walks: WORLDGEN/REED a3c02638
# (REED-SAND-DIAG-0926) ported BlockReed.canPlaceBlockAt [BlockReed.java:33-36]
# exactly -- natural sugar cane no longer generates on sand and the WorldGenReed
# spot gate is Material.water (8|9). Attributed cell by cell (old vs new
# worldgen over the three walk boxes, both seeds): every moved cell is a reed
# (83->0) or one of two spring cells shifted by the reed-occupancy height draws
# in the same chunk; render mesh bytes are identical, only the dedup generation
# numbering shifted. d2e471b files removed (manifest.json keeps their hashes
# under previous_baseline). Earlier history: 2026-09-25 d2e471b (GOLDEN-0925
# Beta corrections d8b3595d/aa8bfa1c/b0931e6e/d2e471b6), originally 624cfc2.
# FAST re-pin 2026-10-11 (maintainer ruling; integ-1011 V6 F2a/F3/F4-RNG, P=625ac64d4, 8/8):
# previous hashes 9e9e479f861c e481b603c996 fbb140e71861 d8833e7b1bb3 3bb85eefa816 3b149323b355.
# FAST re-pin 2026-11-02 (ci-1101/47, C:/tmp/cavex-jobs/ci-1101/DONE-47.md): 211def8d8 natural-spawn
# 3-D 24 exclusion (SpawnerAnimals.java:115) + ci-1101/39 scheduled-tick dedup/order (World.java:1161);
# seed-42 render unchanged. Previous hashes 13caf710ca5f 5137639b0482 e2afa463b2f3 f39fc4f83ba1 acf3f8efcb1e d06e0c0f345a.
# CLIENT re-pin 2026-11-07 (SPAWNER-R2, C:/tmp/cavex-jobs/fix012-1104/s4/RESULT-FIXREDS.md): only the two *_client
# streams change - cosmetic CRPC_SPAWNER rows inserted (seed12345 +14, seed42 +12) and the following sequence numbers
# shift; *_server and *_render goldens are byte-identical (world unchanged). Previous client hashes 65997e7f227d 5d01df19eb7b.
# FAST re-pin 2026-11-08 (PARITY C1, C:/tmp/cavex-jobs/fix012-1104/parity1/RESULT-FASTPIN.md, fast re-pin ruling 2026-10-11):
# entity-owned water-entry draws (Entity.java:168-190) shift seed-42 zombie 24 AI -> despawn t968 -> spawn draws -> two
# random-tick stores at t970; seed12345 server and both render streams unchanged. Previous hashes a84800d4e83b f254b088353d 19b5956b5a35.
# WORLD-BOTTOM-MIRROR re-pin 2026-11-12 (C58 6be2a5797 + C59): only the two *_render tapes change; every changed
# quad is a world-cube bottom face with texcoord v mirrored (Beta renderBottomFace v = 16z, was 16 - 16z), all
# headers/positions/light/other lists byte-identical (merge/c59_dedup_check.py; manifest.json c59_world_bottom_mirror_repin).
# Previous render hashes ae9b65c9ca3c acf3f8efcb1e.
set(_column_baseline_files
    ms2_12345_client.gz ms2_12345_render.gz ms2_12345_server.gz
    ms2_42_client.gz ms2_42_render.gz ms2_42_server.gz)
set(_column_baseline_hashes
    568989b279d9bda455bed882bcad8b926a8542576ec7b8e287d2616546e5c7d9
    99525c96f0042f16bc65428e6d82dec8e0de7aca2badf8ea9bbd35a8a85586ff
    a7e67d5a1a1c8f764bdd01277052c46bfd8ace381ac9bf569fdb265c7f5e0108
    ee8dd729d8e9903cd866173ff0a3d568b15f059a700330e5c34e0aeeb8faafdc
    1e3d5529d2be5d920918d7f2db951076daea9debe6da701e502a04556f34d50d
    e2f832b7418414cb922c1484d5b74bd943591a16acea0cbea47cb9b6a51e6619)
foreach(_i RANGE 0 5)
    list(GET _column_baseline_files ${_i} _file)
    list(GET _column_baseline_hashes ${_i} _expected)
    file(SHA256 "${CMAKE_CURRENT_LIST_DIR}/../tests/golden/column_dedup/${_file}" _actual)
    if(NOT _actual STREQUAL _expected)
        message(FATAL_ERROR "Original column walk golden changed: ${_file}")
    endif()
endforeach()
