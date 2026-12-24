# 17 — CT-485 Field Report (July to December 2026)

> **Status: frozen on 2026-12-24.** The reference house moved to a conventional
> 24 V thermostat on 2026-12-15 and the SlyTherm controller is no longer wired to
> the furnace. The CT-485 thermostat mode stays in the repo and keeps building,
> but nobody here can test it against a real bus any more. Last firmware that
> ran on the bus: **v1.4.8**. New work goes into dashboard mode (#233).

This is the record of what five months on a real communicating furnace proved,
what it corrected in the earlier docs, and what is still wrong or untested in
the code. Read it before trusting [`02-protocol-climatetalk.md`](02-protocol-climatetalk.md)
or [`05-firmware-plan.md`](05-firmware-plan.md) on any point where they differ.

## 1. What ran, and for how long

**Equipment.** Dettson Chinook C105-MV modulating gas furnace (identifies on the
bus as `DETTSON 105K V3`, software 60037901), its OEM R02P032 communicating
thermostat, and a conventional 24 V outdoor unit driven from the furnace's
`Y1`/`Y2` relays. There was no heat-pump interface board, so the bus only ever
had two nodes: thermostat and furnace.

| Period | Who commanded the furnace | What SlyTherm did |
| --- | --- | --- |
| 2026-07-08 to 07-12 | OEM thermostat | First listen on the real bus; offsets and framing confirmed |
| 2026-07-12 to 08-09 | **SlyTherm** (OEM thermostat removed) | Drove cooling as node 1; last transmitted frame 2026-08-09 18:39 |
| 2026-08-09 to 12-15 | OEM thermostat | Listen-only observer (`bus_mode listen`, #191), about 74,000 frames a day logged |
| 2026-12-15 12:03 | nobody on CT-485 | OEM thermostat removed; the bus went silent |

So the transmit path has four weeks of real cooling behind it. **SlyTherm never
ran a heating season on the real furnace.** Every heating night on record
(October to December) was the OEM thermostat, with SlyTherm listening.

## 2. Getting accepted on the bus

Go-live took five releases in one day, and each fix only showed up on the real
bus. In order:

1. Turn on transmit (`ACTUATOR_CT485`, `SLYTHERM_CT485_TX_ENABLE`, offset variant A).
2. **Claim node 1 outright** (`assumeAddressed`). The coordinator will not
   re-address an occupied slot, so the join state machine otherwise cycles
   between slot-wait and discovery forever.
3. **Keep the address through routine Node Discovery.** The first version
   dropped it on every discovery broadcast and the address flapped.
4. **Send demands to the coordinator (`0xFF`)**, not to broadcast.
5. **Use subnet V1 (`0x02`) for node 1.** Claiming the address skips the Set
   Address exchange where a node learns its subnet. With the wrong subnet the
   token polling still works, because it is address-based, but the coordinator
   silently drops every demand. This was the fix that made the compressor start.

After that the coordinator answered each demand with a `0x83` reply. That reply
is the **echo of the request** and is the reliable sign a demand was accepted
(#162 has the detail on why its first payload byte is not an ACK code).

## 3. Protocol findings

### Confirmed

- **9600 8N1.** Frames are a 10-byte header, payload, and a 2-byte Fletcher
  checksum (seed `0xAA`, mod 255).
- **Frame by declared length** (`header[9] + 12`), not by idle gaps. The one
  exception is long replies (see User Menu below), which arrive in bursts with
  gaps inside a single frame.
- **The bus is never idle.** The coordinator polls continuously with R2R
  (`0x00`) frames carrying a 17-byte network body (device ID plus a session
  id). Healthy rate was about 51 good frames a minute in autumn, 18 to 20 in
  July.
- **Demand layout is variant A**: payload `<command> 00 <timer> <percent × 2>`.
  The demand byte is percent times two (`0xC8` = 100 %, `0x3C` = 30 %).
- **The OEM thermostat writes refresh timer `0x60`** on every heat, cool, fan
  and humidity frame. `docs/05` said `0x10`; the code constant
  (`kDemandRefreshTimerByte`) was already `0x60`.
- **Command codes seen on the wire:** `0x64` heat demand, `0x65` cool demand,
  `0x66` fan demand, `0x63` humidification demand, `0x62` dehumidification
  demand, and `0x61` subsystem busy. `0x61` always travels furnace to
  thermostat.
- **Faults are pushed, not polled.** The furnace sends Set Diagnostics (`0x05`)
  unprompted: a 4-byte prefix `02 <codeA> <codeB> <len>` then ASCII text, and
  `02 00 00 00` as the all-clear about 90 s later. Seen: `HPC OPEN`,
  `LPC OPEN`, `REVERSED PLTY`. Get Diagnostics (`0x06`) never appeared in the
  whole archive.
- **User Menu pages** (`0x41` request, `0xC1` reply, #221). Request payload
  `01 <page> 00 00 00 F0`; pages are 0 menu list, 1 Status 1, 2 Status 2,
  3 two-week history, 4 life history, 5 fault history, 6 unit info, 7 setup.
  Replies are text pages up to 239 payload bytes, sent in three bursts 30 to
  140 ms apart, so the framer needs a longer gap allowance (250 ms) for frames
  still short of their declared length. This is the only place the furnace
  reports gas valve position, flame, inducer speed and airflow.

### Corrections to what the docs and code assumed

| Assumption | What the wire showed | Issue | In the code? |
| --- | --- | --- | --- |
| The coordinator's node type is `0xA6` | It is **`0xA5`** on every one of 44,452 coordinator frames | #205 | Yes, since 2026-12-24; a replay test checks it against a capture |
| The source address identifies who sent a frame | It does not. The OEM thermostat transmits from `0xFF` and is only node 1 as a destination. **Use the source node type.** | #205 | Control path unaffected; analysis tools must key on node type |
| `sendParamHi` is the Set Control command code | Only when `sendMethod` is `0x01`. Under `0x02` the command is `payload[0]`. | #209 | Yes, since 2026-12-24 (PR #215); host-tested, never run on a bus |
| A `0x03` frame carries a demand | 94.5 % of received `0x03` frames carry the 17-byte network body instead. That body appears under **every** message type. Gate on the dataflow bit. | #204 | Header logging shipped in v1.4.6; the decode gate was merged 2026-12-24 (PR #216), host-tested only. Only the sniffer's summary decoder was affected, never the control path |
| Two rival demand layouts (A and B) | A is right. B's byte does not exist in an 88,655-frame sample. | #203 | Variant B is still in the tree, unused |
| The furnace is the coordinator | True until 2026-08-27. After a network re-form **the OEM thermostat became the coordinator** at `0xFF` and the furnace became node 2. | #210 | The transmit path was built and proven only in the first arrangement |
| The message-type table was complete | `0x10`, `0x14` and `0x7D` are real and appear only during a network re-form. `0x10` and `0x7D` carry the furnace's 131-byte identification block. | #202 | Not named in `MsgType` |

### Two addressing arrangements

| | Coordinator at `0xFF` | Thermostat | Furnace | Demand frames |
| --- | --- | --- | --- | --- |
| A (install to 2026-08-27) | furnace | node `01` | is `0xFF` | `01 > FF` |
| B (2026-08-27 onward) | OEM thermostat | is `0xFF` | node `02` | `FF > 02` |

The proof is in the Set Address (`0x7A`) frames, which carry the target's device
ID: in A the coordinator assigns address 1 to the thermostat's ID, in B it
assigns address 2 to the furnace's. SlyTherm joined as node 1 under a furnace
coordinator. Taking over a bus that has settled into arrangement B was never
attempted.

### Reading bus health

- A **rotation of the session id** at the tail of the R2R body is the one
  reliable sign of a network re-form. It does not change when a capture client
  reconnects.
- A furnace power dip shows up as an identification exchange (`0x7D`/`0xFD`)
  plus a session-id rotation, with no missing frames and no checksum errors.
- Frame logging only runs while a capture client is attached, so a hole in a
  capture is not bus silence. The cumulative counters are the ground truth.

## 4. What the equipment does

Measured from the OEM thermostat's own commands, so this is the baseline any
replacement is judged against.

- **Cooling is on or off.** 287 cycles over two weeks in August were only ever
  30 % or 0 %, at any outdoor temperature. The OEM never left the compressor
  off for less than 11.6 minutes (#196).
- **Heat modulates.** A long call starts at 100 % and steps down about 5 points
  every one to two minutes as the room closes on the setpoint. Short
  maintenance cycles ran 60 % then 55 %, sometimes 40 %, for six to eight
  minutes every 30 to 50 minutes. Heat demands are refreshed about once a
  minute.
- **The furnace says nothing about its own state in normal traffic.** Its
  replies are echoes and its identity block. Stage, flame and airflow are only
  in the User Menu pages.
- **Every heat call was gas.** All heat used command `0x64`; the backup, aux
  and defrost codes never appeared. With a 24 V outdoor unit and no interface
  board, the thermostat sees a furnace-only system and the reversing valve is
  never energised. Heat-pump heating on this equipment is a wiring question,
  not a protocol one.
- **Fan circulate at 25 % never moved the blower** (#184). The demand was
  accepted but sits below the blower's lowest engage threshold.
  [`16-fan-channel-defects-2026-08.md`](16-fan-channel-defects-2026-08.md) has
  the detail.
- **A protection lockout of the outdoor unit produced no fault on the bus**
  (#189). The fault push is real but it is not a complete safety net.

## 5. Left open in the frozen code

Anyone picking this up should know these before transmitting.

- **The commissioning safety matrix was never signed off** (#23). The fault
  cases in [`04-safety.md`](04-safety.md) were not all exercised on the real
  equipment.
- **Heating control is unproven in the field.** The modulating gas path and the
  dual-fuel logic are host-tested only.
- **A rejected demand is not acted on** (#162). The `0x83` echo is treated as
  delivery, which is right. A rejection arrives as a separate dataflow frame
  that the thermostat code does not route, and none was ever captured to
  confirm its layout. The two-master stop in the safety design is therefore
  inert on the live bus.
- **Arrangement B is untested for transmit** (see above).
- The decoder corrections in the table above that say "No".
- **Furnace status polling** (#228) is implemented and off by default. It never
  ran against the furnace.
- **Learned recovery rates** (#188) persist across reboots in code; no field
  data ever proved it.
- Updating the furnace's menu settings (`0x42`) is blocked in the transmit
  queue on purpose (#229). The write format was never captured.

Issues that need a live CT-485 bus to finish are closed under the
[`needs-ct485-rig`](https://github.com/SlyWombat/SlyTherm/issues?q=label%3Aneeds-ct485-rig)
label so they stay findable.

## 6. If you have a communicating furnace

1. Read [`04-safety.md`](04-safety.md) first. Keep the OEM thermostat and a
   known way back to it.
2. Look at the real traffic first. [`captures/curated/`](../captures/curated/README.md) holds
   ten short captures from this furnace, with tests that replay them through
   both decoders.
3. Start listen-only. The stack boots silent and stays silent unless transmit
   is compiled in and switched on. `tools/ct485cap.py` captures and
   `tools/ct485_decode.py` decodes.
4. Work out which arrangement your bus is in, and which device is the
   coordinator, from the Set Address frames before planning any takeover.
5. Check your equipment's node types and demand behaviour against sections 3
   and 4. Other ClimateTalk furnaces will differ.
