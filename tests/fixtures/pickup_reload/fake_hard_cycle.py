"""Test stand-in for tools/wii_power_ble.py pickup_hard_cycle (never touches a plug).
argv: <receipt fixture .json | none> <exit code> ... --receipt PATH --run-id ID"""
import json
import sys

src, code = sys.argv[1], int(sys.argv[2])
out = sys.argv[sys.argv.index("--receipt") + 1]
if src != "none":
    receipt = json.load(open(src, encoding="utf-8"))
    receipt["run_id"] = sys.argv[sys.argv.index("--run-id") + 1]
    json.dump(receipt, open(out, "w", encoding="utf-8"))
open(out + ".ran", "a").write("cut\n")
raise SystemExit(code)
