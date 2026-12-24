# Curated real-furnace captures

Ten short cuts from five months of CT-485 traffic on a real Dettson Chinook
C105-MV with its OEM R02P032 thermostat (July to December 2026). The CT-485
mode is frozen and there is no furnace left to test against, so these files are
the ground truth that remains. [`docs/17-ct485-field-report.md`](../../docs/17-ct485-field-report.md)
says what they showed.

Two tests replay every file and pin the field report's claims to the bytes:

- `tools/test_capture_replay.py` through the PC decoder (`python3 -m pytest tools/ -q`)
- `test/test_capture_replay/` through the firmware decoder (`pio test -e native -f test_capture_replay`)

## Line format

The lines are the controller's own log, copied verbatim.

```
<local time> [ct485]    <ms> SS>DD tTT lN snXX smXX spXX ntXX pkXX <first 16 payload bytes>
<local time> [ct485+]   <ms> <n> <next 24 payload bytes>
<local time> [ct485-tx] <ms> ...                a frame SlyTherm itself sent
```

`SS>DD` is source and destination address, `tTT` the message type, `lN` the
payload length. `sn sm sp nt pk` are subnet, send method, send parameter (hi),
source node type and packet number. **Lines captured before 2026-09-04 do not
have those five fields**; they were never logged and cannot be recovered.
Frames were checksum-validated on the device before logging, so the two
checksum bytes are not in the log. `ms` is the controller's uptime clock.
Lines starting with `#` are comments.

Device IDs you will see in the 17-byte network bodies: the furnace is
`A5 0E DC 92 89 48 B8 31` (node type `02`), the OEM thermostat is
`0C 01 62 8A 71 E9` (node type `01`).

## The files

"Arrangement A" means the furnace is the coordinator at `FF` and the thermostat
is node `01`. "Arrangement B" means the OEM thermostat is the coordinator at
`FF` and the furnace is node `02`. The bus moved from A to B on 2026-08-27.

| File | What it shows |
| --- | --- |
| `idle-polling-furnace-coordinator-2026-07-09.log` | 20 s of steady state in arrangement A, nothing filtered. No header fields. |
| `fault-push-hpc-lpc-2026-07-09.log` | The furnace pushes `HPC OPEN` then `LPC OPEN` on Set Diagnostics (`t05`), each followed by the all-clear `02 00 00 00`. |
| `slytherm-go-live-2026-07-12.log` | SlyTherm as node 01. Twenty-five cool demands get no reply while it sent on the wrong subnet; after the fix the first demand is echoed within a second, and every one after it. |
| `slytherm-transmit-2026-08-08.log` | Thirty minutes of SlyTherm's own demands and the coordinator's echoes. Also holds the zero-fan-demand storm that v1.4.4 fixed. |
| `fault-push-and-reform-2026-08-22.log` | `REVERSED PLTY` (it uses the other code byte) with a network re-form around it: Get Configuration, Get Status and the unnamed types `14` and `7D`. |
| `coordinator-handover-2026-08-27.log` | The re-form in which the coordinator role moves to the OEM thermostat. One Set Address (`t7A`) assigns address 2 to the furnace; demands flip from `01>FF` to `FF>02`. Holds types `10`, `14`, `7D` and the 131-byte `DETTSON 105K V3` identification block. |
| `idle-polling-oem-coordinator-2026-10-17.log` | 30 s of steady state in arrangement B, nothing filtered, full headers. Coordinator frames carry node type `A5`; every poll has the dataflow bit (`pkA0`). |
| `heat-call-oem-2026-10-17.log` | A 44-minute OEM heat call: 100 % for a quarter hour, then down in five-point steps to 40 %, then off. Also `HUM_DEMAND` under send method `02`. |
| `cool-call-oem-2026-10-18.log` | An OEM cooling call (30 % then off), the furnace's `SUBSYSTEM_BUSY` reply, and the network bodies that ride under `t03`/`t83` and must not be read as demands. |
| `furnace-menu-pages-2026-10-18.log` | Get User Menu requests and replies for the menu list, Status 1 and Status 2 (the long text pages). |

## What was left out

Polling frames and Node Discovery broadcasts are dropped from most files to
keep them short; the two `idle-polling` files show what that traffic looks
like. Nothing else was edited. The full archive is not in this repository.
