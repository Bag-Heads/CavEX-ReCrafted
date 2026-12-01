"""Require named allocator violations; an arbitrary native crash is not proof."""
import subprocess
import sys

for mode in ("bad-free", "bad-realloc", "bad-mem2-free"):
    result = subprocess.run([sys.argv[1], mode], capture_output=True, text=True)
    assert result.returncode == 86 and "MEM2_OWNER_GUARD:" in result.stderr, (mode, result)
for mode in ("level-success", "level-fail", "light-spill", "codec-oom", "carve-leases"):
    result = subprocess.run([sys.argv[1], mode], capture_output=True, text=True)
    assert result.returncode == 0, (mode, result.stdout, result.stderr)
print("PASS: three allocator class controls; repeated level flush/failure/retry and light spill")
