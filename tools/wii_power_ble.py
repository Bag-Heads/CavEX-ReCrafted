#!/usr/bin/env python3
"""Remote Wii power control -- SwitchBot Bot over LOCAL Bluetooth (no hub).

The Bot is mounted on the Wii's POWER button (press mode). The button is
handled at the hardware level, so a press works even when the software is
fully wedged (e.g. after watchdog_inject). One press toggles on<->off.

A Shelly Plug (Gen4, local RPC over HTTP) sits on the Wii's mains as the
doomsday layer: cutting mains recovers from states even the power button
cannot. After mains restore the Wii wakes in STANDBY, so hard_cycle ends
with a Bot press to actually turn it on. The plug's initial_state is
pinned to "on" so a Shelly reboot can never strand the outlet dead.

Usage:
    python tools/wii_power_ble.py press           # single toggle press (Bot)
    python tools/wii_power_ble.py cycle [gap_s]   # press, wait, press (off->on)
    python tools/wii_power_ble.py shelly_on|shelly_off|shelly_status
    python tools/wii_power_ble.py hard_cycle      # mains off -> on -> Bot press
    python tools/wii_power_ble.py pickup_hard_cycle --receipt out.json --run-id ID
        # pickup-only certification and a timestamped RECEIPT of what the plug itself reported:
        # every Switch.GetStatus sample (output, apower) while the mains were
        # off (>= 10 s) and the first one after they were restored. The
        # pickup_reload_3m collector certifies its power cut from this file
        # only (tools/pickup_reload_evidence.py validate_receipt).

BLE protocol: official OpenWonderLabs/SwitchBotAPI-BLE spec.
"""
import asyncio
import json
import os
import sys
import time
import math
import threading
import urllib.request

from bleak import BleakClient, BleakScanner

SHELLY_IP = os.environ.get("SHELLY_IP", "192.0.2.70")  # shellyplugusg4-acebe6f77e3c (DHCP; rediscover if it moves)

BOT_MAC = "EC:2E:C1:06:27:2B"  # SwitchBot "Bot 2B" (cloud deviceId EC2EC106272B)
PRESS_CHAR = "cba20002-224d-11e6-9fb8-0002a5d5c51b"
CMD_PRESS = bytes([0x57, 0x01, 0x00])


async def find_bot():
    dev = await BleakScanner.find_device_by_address(BOT_MAC, timeout=15.0)
    if dev is None:
        devs = await BleakScanner.discover(timeout=10.0)
        cands = [d for d in devs if d.name and "WoHand" in d.name]
        if not cands:
            raise SystemExit("FAIL: Bot not found over BLE (in range? battery?)")
        dev = cands[0]
    return dev


async def press_once():
    dev = await find_bot()
    print(f"found: {dev.name} {dev.address}")
    async with BleakClient(dev, timeout=20.0) as client:
        await client.write_gatt_char(PRESS_CHAR, CMD_PRESS, response=True)
    print("PRESS sent")


def shelly(rpc):
    with urllib.request.urlopen(f"http://{SHELLY_IP}/rpc/{rpc}", timeout=6) as r:
        return json.load(r)


PICKUP_OFF_S = 12  # fixed hold: observation never extends recovery
PICKUP_SETTLE_S = 5
PICKUP_WORKER_JOIN_S = 0.25
PICKUP_RPC_TIMEOUT_S = 6.0
PICKUP_BOT_TIMEOUT_S = 60.0


def _pickup_call(call, timeout, label):
    """An absolute deadline, including response reads and BLE cleanup.
    A late daemon result cannot certify an operation that timed out, and
    cannot hold up asyncio.run's shutdown by resisting cancellation.
    """
    done = threading.Event()
    result, errors = [], []

    def request():
        try:
            result.append(call())
        except BaseException as exc:
            errors.append(exc)
        finally:
            done.set()

    threading.Thread(target=request, daemon=True).start()
    if not done.wait(timeout):
        raise TimeoutError("%s absolute deadline exceeded" % label)
    if errors:
        raise errors[0]
    return result[0]


def _pickup_rpc(rpc):
    reply = _pickup_call(lambda: shelly(rpc), PICKUP_RPC_TIMEOUT_S, "Shelly " + rpc)
    if rpc.startswith("Switch.Set") and (
            type(reply) is not dict or type(reply.get("was_on")) is not bool
            or "error" in reply or "code" in reply):
        raise ValueError("Shelly Set refused or malformed: %r" % reply)
    return reply


async def pickup_hard_cycle(receipt_path, run_id):
    """Observe the plug independently of the OFF/ON/Bot recovery sequence.

    Only this pickup-specific command produces certification evidence. Status
    requests run on a daemon worker (shelly's HTTP timeout is six seconds), so
    neither a hung read nor worker shutdown can postpone ON or the Bot press.
    A stuck worker fails certification and cannot keep this process alive.
    """
    from pickup_reload_evidence import validate_receipt

    receipt = {"schema": 1, "action": "pickup_hard_cycle", "run_id": run_id,
               "shelly": SHELLY_IP, "samples": [], "errors": [], "completed": False}
    stop = threading.Event()
    worker = None
    samples, errors = receipt["samples"], receipt["errors"]

    def failed(where, exc):
        errors.append("%s: %s: %s" % (where, type(exc).__name__, exc))

    def observe():
        try:
            while not stop.is_set():
                sample = {"request_t": time.monotonic()}
                try:
                    st = _pickup_rpc("Switch.GetStatus?id=0")
                    sample.update(t=time.monotonic(), wall=time.time(), raw=st)
                    if (type(st) is not dict or type(st.get("output")) is not bool
                            or type(st.get("apower")) not in (int, float)
                            or not math.isfinite(st["apower"])):
                        raise ValueError("status requires boolean output and finite apower")
                    sample.update(output=st["output"], apower=st["apower"])
                except Exception as exc:
                    sample.update(t=time.monotonic(), wall=time.time(), error=str(exc))
                    failed("status", exc)
                samples.append(sample)
                if stop.wait(1.0):
                    break
        except BaseException as exc:
            failed("poll_worker", exc)

    try:
        receipt["off_request_t"] = time.monotonic()
        try:
            print(_pickup_rpc("Switch.Set?id=0&on=false"), "-> mains CUT")
            receipt["off_set_t"] = time.monotonic()
            worker = threading.Thread(target=observe, daemon=True)
            worker.start()
            await asyncio.sleep(PICKUP_OFF_S)
        except BaseException as exc:
            failed("off/hold", exc)
    finally:
        # Recovery is unconditional once OFF has been attempted. In particular,
        # no status read, join, validation, or file publication precedes it.
        try:
            receipt["on_request_t"] = time.monotonic()
            try:
                print(_pickup_rpc("Switch.Set?id=0&on=true"), "-> mains restored (Wii in standby)")
                receipt["on_set_t"] = time.monotonic()
            except BaseException as exc:
                failed("on command (mains restoration unconfirmed)", exc)
        finally:
            try:
                await asyncio.sleep(PICKUP_SETTLE_S)
            except BaseException as exc:
                failed("post-on settle", exc)
            finally:
                receipt["press_attempt_t"] = time.monotonic()
                try:
                    _pickup_call(lambda: asyncio.run(press_once()), PICKUP_BOT_TIMEOUT_S, "Bot press")
                    receipt["press_done_t"] = time.monotonic()
                except BaseException as exc:
                    failed("Bot press", exc)

    stop.set()
    if worker is not None and worker.ident is not None:
        worker.join(PICKUP_WORKER_JOIN_S)
        if worker.is_alive():
            receipt["errors"].append("poll_worker shutdown deadline exceeded")
    # A timed-out daemon may still return; publish a detached, fail-closed
    # snapshot, never a mutable or partial certification artifact.
    receipt["samples"] = list(samples)
    receipt["errors"] = list(errors)
    receipt["completed"] = True
    problem = validate_receipt(receipt, run_id)
    if problem:
        receipt["errors"].append(problem)
    try:
        with open(receipt_path, "w", encoding="utf-8") as f:
            json.dump(receipt, f, indent=1, allow_nan=False)
    except Exception as exc:
        receipt["errors"].append("receipt publication: %s: %s" % (type(exc).__name__, exc))
    if receipt["errors"]:
        raise SystemExit("FAIL: " + "; ".join(receipt["errors"]))
    print("pickup_hard_cycle complete -- recovery attempted and receipt valid")
    return receipt


def _flag(name):
    return sys.argv[sys.argv.index(name) + 1] if name in sys.argv[2:-1] else ""


async def main():
    action = sys.argv[1] if len(sys.argv) > 1 else "press"
    if action == "press":
        await press_once()
    elif action == "shelly_on":
        print(shelly("Switch.Set?id=0&on=true"), "-> outlet on")
    elif action == "shelly_off":
        print(shelly("Switch.Set?id=0&on=false"), "-> outlet off")
    elif action == "shelly_status":
        st = shelly("Switch.GetStatus?id=0")
        # This console's measured draws: ~13.5W running, ~7.6W standby
        # (WiiConnect24 standby keeps the radio warm -- NOT <1W like plain off).
        w = st["apower"]
        guess = "RUNNING" if w > 11 else ("STANDBY" if w > 3 else "no console / mains cut")
        print(f"outlet={'ON' if st['output'] else 'OFF'} power={w}W voltage={st['voltage']}V -> {guess}")
    elif action == "pickup_hard_cycle":
        path, run_id = _flag("--receipt"), _flag("--run-id")
        if not path or not run_id:
            raise SystemExit("FAIL: pickup_hard_cycle requires --receipt PATH --run-id ID")
        await pickup_hard_cycle(path, run_id)
    elif action == "hard_cycle":
        print(shelly("Switch.Set?id=0&on=false"), "-> mains CUT")
        await asyncio.sleep(10)
        print(shelly("Switch.Set?id=0&on=true"), "-> mains restored (Wii in standby)")
        await asyncio.sleep(5)
        await press_once()
        print("hard_cycle complete -- Wii should be booting")
    elif action == "cycle":
        gap = float(sys.argv[2]) if len(sys.argv) > 2 else 8.0
        await press_once()
        print(f"waiting {gap:.0f}s ...")
        await asyncio.sleep(gap)
        await press_once()
    else:
        raise SystemExit(f"unknown action: {action}")


if __name__ == "__main__":
    asyncio.run(main())
