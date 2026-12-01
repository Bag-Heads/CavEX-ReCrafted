"""Create the disposable NPJ near-spawn save from CaveWii's PC worldgen.

Build dump_chunk under the shared lock first (see new_player_journey.md).
No Mojang files, network, card or console access. Existing outputs are refused.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from new_player_fixtures import inventory, safe
from tutorial_world import worldgen_lib as wl

SEED = 12345
REPO = Path(__file__).resolve().parents[1]


def parse_chunk(text, cx, cz):
    """Accept exactly the full canonical dump_chunk capture, including air."""
    chunk = wl.Chunk(cx, cz)
    count = 0
    for line in text.splitlines():
        if line.startswith("#"):
            continue
        key, value = line.split("\t")
        x, rem = divmod(count, 16 * 128)
        z, y = divmod(rem, 128)
        if count >= wl.CHUNK_BLOCKS or key != f"{cx},{cz},{x},{y},{z}":
            raise ValueError("incomplete/out-of-order PC worldgen capture")
        bid, meta = map(int, value.split(":"))
        if not 0 <= bid <= 255 or not 0 <= meta <= 15:
            raise ValueError("invalid PC worldgen cell")
        chunk.blocks[count], chunk.meta[count] = bid, meta
        count += 1
    if count != wl.CHUNK_BLOCKS:
        raise ValueError("incomplete PC worldgen capture")
    return chunk


def make_fixture(output, capture):
    output, capture = safe(output), safe(capture)
    if output.exists():
        raise FileExistsError("fixture output already exists: " + str(output))
    if not capture.is_file():
        raise ValueError("build the PC dump_chunk target first: " + str(capture))
    world = wl.World("NPJ near spawn", seed=SEED)
    for cx in range(-1, 2):
        for cz in range(-1, 2):
            result = subprocess.run([str(capture), str(SEED), str(cx), str(cz)],
                                    check=True, capture_output=True, text=True)
            world.chunks[cx, cz] = parse_chunk(result.stdout, cx, cz)
    # Pick a dry grass/sand column near the centre; do not alter terrain.
    choices = []
    for x in range(16):
        for z in range(16):
            y = next((y for y in range(125, -1, -1) if world.get(x, y, z)[0]), -1)
            if (y >= 0 and world.get(x, y, z)[0] in (2, 12)
                    and world.get(x, y+1, z)[0] == world.get(x, y+2, z)[0] == 0):
                choices.append((abs(x-8)+abs(z-8), x, y+1, z))
    if not choices:
        raise ValueError("fixed-seed centre chunk has no safe dry spawn")
    _, x, y, z = min(choices)
    world.spawn = (x, y, z)
    world.player_pos = (x+0.5, float(y), z+0.5)
    output.parent.mkdir(parents=True, exist_ok=True)
    # Publish only after all captures and serialization succeed.
    with TemporaryDirectory(prefix="npj-world-", dir=output.parent) as tmp:
        staged = Path(tmp) / "world"
        world.save(str(staged), overwrite=False)
        hashes = inventory(staged)
        staged.rename(output)
    return dict(status="PASS", seed=SEED, spawn=list(world.spawn), chunks=9,
                terrain="PC worldgen_generate_chunk (before decoration)",
                output=str(output), hashes=hashes)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--output", type=Path, default=Path("C:/tmp/fixtures/near-spawn-world"))
    p.add_argument("--dump-chunk", type=Path, default=REPO / "build-verify" /
                   ("dump_chunk.exe" if os.name == "nt" else "dump_chunk"))
    a = p.parse_args()
    print(json.dumps(make_fixture(a.output, a.dump_chunk), indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
