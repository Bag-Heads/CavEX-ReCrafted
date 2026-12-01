"""Resolve native MEMTRACE callsites into allocation-owner growth curves.

Usage: python tools/mem1_curve.py executable trace.csv [--addr2line PATH]
The native wrapper sees executable malloc/calloc/realloc/free calls only;
DLL-private allocations and the GX backend are outside this census.
"""
import argparse
from collections import defaultdict
import json
import subprocess
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable")
    parser.add_argument("trace")
    parser.add_argument("--addr2line", default="addr2line")
    parser.add_argument("--runtime-base", type=lambda value: int(value, 0),
                        help="module base for older traces without MEMBASE")
    args = parser.parse_args()
    rows = []
    samples = set()
    runtime_base = args.runtime_base
    with open(args.trace, encoding="utf-8-sig") as source:
        for line in source:
            if line.startswith("MEMBASE,"):
                base = int(line.strip().split(",")[1], 16)
                if runtime_base is not None and runtime_base != base:
                    parser.error("mixed executable module bases")
                runtime_base = base
            if line.startswith("MEMSAMPLE,"):
                samples.add(int(line.strip().split(",")[1]))
            if line.startswith("MEMTRACE,"):
                _, chunk, address, size, count = line.strip().split(",")
                rows.append((int(chunk), int(address, 16), int(size), int(count)))
                samples.add(int(chunk))
    if not rows:
        parser.error("no MEMTRACE samples")
    header = Path(args.executable).read_bytes()[:4096]
    image_base = 0
    if header[:2] == b"MZ":
        if runtime_base is None:
            parser.error("PE trace needs MEMBASE or --runtime-base")
        pe = int.from_bytes(header[60:64], "little") + 24
        wide = int.from_bytes(header[pe:pe + 2], "little") == 0x20b
        offset, size = (24, 8) if wide else (28, 4)
        image_base = int.from_bytes(header[pe + offset:pe + offset + size], "little")
    rows = [(chunk, address - (runtime_base or 0) + image_base, size, count)
            for chunk, address, size, count in rows]
    addresses = sorted({row[1] for row in rows})
    # -a separates addresses, -i retains the outer caller of inlined M-lib
    # allocators. Subtract one: return PC may name the next source line.
    command = [args.addr2line, "-afi", "-e", args.executable]
    result = subprocess.run(command, input="\n".join(hex(a - 1) for a in addresses),
                            text=True, capture_output=True, check=True)
    sites = {}
    current = None
    for line in result.stdout.splitlines():
        if line.startswith("0x"):
            current = int(line, 16) + 1
            sites[current] = []
        elif current is not None:
            sites[current].append(line)
    curves = defaultdict(lambda: defaultdict(int))
    details = defaultdict(dict)
    for chunk, address, size, count in rows:
        frames = sites.get(address, ["unresolved"])
        location = frames[-1].replace("\\", "/")
        owner = location.split("/source/")[-1].rsplit(":", 1)[0]
        curves[chunk][owner] += size
        details[chunk][hex(address)] = dict(bytes=size, count=count, frames=frames)
    owners = {owner for row in curves.values() for owner in row}
    for chunk in samples:
        for owner in owners:
            curves[chunk].setdefault(owner, 0)
    print(json.dumps(dict(curves=dict(sorted(curves.items())), sites=dict(details)), indent=2))


if __name__ == "__main__":
    main()
