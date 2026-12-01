# pickup_reload_3m collector tapes

No real-Wii run of this profile exists yet (PICKUP-WII-ROW, hardware-unconfirmed). Row format: source/network/server_local.c `server_local_pickup_row`; contract: tools/pickup_reload_evidence.py (`v` = wt, sp, inv, gnd, he, mod, lst, ew, pw, us; rows 32 ticks apart; mod bit 0 = modified, bit 1 = save pending publication).

- `pc_cut_pass.ndjson`: rows the committed device hook printed on the PC (`test_checkpoint_order autosave_pickup_row`: fresh-shaped world, autosave every 200 ticks; `lvl`/`run_id` normalised, nothing else edited).
- the rest: SYNTHETIC, hand-built for tests/test_pickup_reload_collector.py:
  - `cut_pass.ndjson`: cut leg, fixed build: record written at 655 (row 672: mod 2 = publication pending), durable at row 704 with the stack on the ground, picked up at 800, pickup chunk written entity-only at 1811 (row 1824 pending, row 1856 durable) -> cut condition at wt 1856
  - `cut_no_sweep.ndjson`: cut leg, PICKUP-CHUNK absent: after the pickup the clean chunk is never written (pw stays 0) until the device finishes
  - `cut_vacuous.ndjson`: cut leg, no hold: picked up before the chunk was ever saved with the stack on the ground
  - `cut_pending_pickup.ndjson`: cut leg, round-1 hold (R143 P1): picked up at the row where the record is written but its publication is still pending (mod 2); the disk need not hold the stack yet
  - `cut_dirty.ndjson`: cut leg, a block change dirtied the pickup chunk after the pickup (mod bit 0)
  - `reload_pass.ndjson`: reload leg after the cut: inventory 37, ground 0 over 608 ticks
  - `reload_dup.ndjson`: reload leg, DUP: the saved chunk still held the stack (first row 37 + 37), the standing player collects it again -> 74
  - `reload_loss.ndjson`: reload leg, LOSS: neither inventory nor ground holds the stack
  - `reload_rollback.ndjson`: reload leg, level.dat rolled back to before the drop: the device spawned the stack again (sp != 0)
  - `reload_wrong_world.ndjson`: reload leg loaded another world folder
- `receipt_ok.json`: SYNTHETIC Shelly receipt in the format `tools/wii_power_ble.py pickup_hard_cycle --receipt` writes (11 status samples OFF / 0 W over 10.04 s, then ON); `fake_hard_cycle.py` is the tests' stand-in for that helper (copies a receipt, touches no plug).

Pickup receipts include completed/error gates, raw status, request/response bounds and OFF/ON/Bot transition timestamps. ON-overlapping requests cannot prove OFF. All fixtures remain synthetic.
