# Recorded shutdown tail

`zp_shutdown_tail.ndjson` contains the byte-exact last heartbeat, final MEM2
census, and successful completion from the ZP `split_play_8m` hardware tape.
Source: `C:/tmp/cavex-jobs/fix012-1104/wii/zp_sp/telemetry.ndjson`.
The full-source and selected-fixture hashes are recorded below.
The regression explicitly changes identity/profile fields to exercise the
previously duration-sealed profiles; no missing device event is invented.
This is offline collector proof, not fresh Wii or lifecycle timing acceptance.

Recorded byte-exact final heartbeat/census/profile_done from C:\tmp\cavex-jobs\fix012-1104\wii\zp_sp\telemetry.ndjson
Full source SHA256 46974887dda4f4088200b45195506e528976b505e8836d24e07e500222c03634
Fixture SHA256 f3ee6d43b602ded86d037ea2cfe9dc33eddad70ed025296d070cc3cb713112f4
Tests relabel profile/run/build explicitly to exercise duration profiles; event values/order otherwise preserved. This is collector replay evidence, not a fresh hardware PASS.
