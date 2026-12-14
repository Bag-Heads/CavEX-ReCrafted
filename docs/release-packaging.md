# Release packaging notes (for developers)

Players do not need this page. The zip is built by `tools/make_release.sh` (the only packager) and checked by `tests/test_make_release.py`. That test checks the zip's contents; it does not prove anything on a real Wii.

`provenance.json` in the zip records the commit, the `boot.dol` sha256/md5, its build stamp (`dol.embedded_build_ids`), the gate results and the real-Wii run that certified it.

## The F3 overlay (for proof shots)
The release settings keep the F3 overlay off and have no button for it. For a
proof shot, set `"debug": { "overlay": "on" }` in
`apps/cavex-recrafted/config.json`, and put the shipped file back afterwards.
Never edit `config_wii.json` for this: the packager refuses a fallback config
with the overlay forced on, or with any capture-rig setting (`debug.autopilot`,
`debug.auto_screenshot`).

## What the packager refuses
`tools/make_release.sh` writes no zip, and exits non-zero, if:
- the `.dol` is not the release build output (`-stock`, `-dev`, `-ci`,
  `-REFUSED-*` and renamed copies are refused), or its build stamp ends in
  `-dev` (a dev build renamed to the release name);
- the `.elf` fails the KERNEL_HEAP (256 KB sidecar), TLS or test-marker gate;
- there is no real-Wii `PASS.json`, or it is not a PASS, is stability-only,
  is not a six-minute walk profile, was run with other LOD settings, or names
  a different build than the `.dol` (a stale or mismatched proof) -- unless
  `--allow-uncertified` is given, which stamps the zip `UNCERTIFIED`;
- the packaged commit lacks `LICENSE`, `icon.png`, `config_wii.json`, the
  Isabella II licence and About files, or the `packs/isabella-ii/` README and
  licence;
- `config_wii.json` is not a JSON object with a controller map, or carries
  capture-rig or forced-overlay debug settings;
- the packaged commit lacks `tools/tutorial_world/build_tutorial.py` or
  `tests/test_tutorial_build.py`, that test fails, or the build fails or
  writes no world.
