"""File a fetched sender trace under its recorded run without replacing evidence."""
import argparse
import hashlib
import json
from pathlib import Path
import re


def file_trace(trace, runs_root, current_out):
    digest = 'unavailable'
    try:
        data = trace.read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        token = re.search(rb'(?:^|\s)run=([^\s]+)', data)
        if token is None:
            raise ValueError('no run= token')
        run_id = token.group(1).decode('utf-8')
        matches = []
        for directory in runs_root.iterdir():
            if not directory.is_dir() or directory.is_symlink():
                continue
            matched = False
            for name in ('PASS.json', 'FAIL.json'):
                try:
                    result = json.loads((directory / name).read_text(encoding='utf-8-sig'))
                except FileNotFoundError:
                    continue
                if not isinstance(result, dict):
                    raise ValueError(f'invalid result object: {str(directory / name)!r}')
                matched |= result.get('run_id') == run_id
            if matched:
                matches.append(directory)
        if len(matches) != 1:
            raise ValueError(f'run={run_id!r} matches={len(matches)}; expected one')
        if matches[0].resolve() == current_out.resolve():
            raise ValueError(f'run={run_id!r} matches current-out')

        # Exclusive creation also protects evidence if collectors race. A suffix
        # collision is a warning, never permission to replace either existing file.
        stem = ('failed_boot_tel_trace' if (matches[0] / 'FAIL.json').exists()
                else 'pass_boot_tel_trace')
        names = (f'{stem}.txt', f'{stem}.{digest[:8]}.txt')
        for name in names:
            destination = matches[0] / name
            try:
                with destination.open('xb') as output:
                    output.write(data)
            except FileExistsError:
                if destination.read_bytes() == data:
                    return f'noop path={str(destination)!r} sha256={digest}'
                continue
            return f'copied path={str(destination)!r} sha256={digest}'
        raise ValueError('both destination names contain different bytes; preserved both')
    except (OSError, ValueError) as error:
        return f'warning: {str(error)!r} sha256={digest}'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--trace', type=Path, required=True)
    parser.add_argument('--runs-root', type=Path, required=True)
    parser.add_argument('--current-out', type=Path, required=True)
    args = parser.parse_args()
    print(file_trace(args.trace, args.runs_root, args.current_out))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
