# Dashboard mode

In dashboard mode SlyTherm does not run the furnace. A thermostat that Home
Assistant already knows runs it. The SlyTherm boards become wall panels for
the house: they show the thermostat truthfully, let people change its target,
and keep doing what they were always best at, which is reading several rooms
at once.

Epic: [#233](https://github.com/SlyWombat/SlyTherm/issues/233). Designs:
[#234](https://github.com/SlyWombat/SlyTherm/issues/234) (bridge, hub, Home
screen) and [#235](https://github.com/SlyWombat/SlyTherm/issues/235) (Rooms
screen).

**State (2026-12-24):** the bridge blueprint, the hub firmware and the screens
are in `main` and build. The blueprint is tested end to end against a real
Home Assistant in a container; the hub's logic is host-tested. Nothing has run
on a wall yet, so treat the timing numbers below as first guesses.

## The pieces

```
room sensors ──(Home Assistant, MQTT)──┐
                                       ▼
thermostat ◄──► Home Assistant ◄──► bridge blueprint ◄──MQTT──► hub ◄──MQTT──► Remotes
 (any climate entity)               slytherm/bridge/*          (controller board)   (wall panels)
```

- **Bridge blueprint** (`ha/blueprints/slytherm_thermostat_bridge.yaml`): one
  Home Assistant automation. It publishes the thermostat's state and applies
  the changes people make on the panels. Setup is in `ha/README.md`.
- **Hub** (`[env:dashboard_s3]`, `src/main_dashboard.cpp`, logic in
  `lib/DashboardHub`): the controller board. It fuses the room sensors,
  mirrors the thermostat, answers the Remotes, and has a screen of its own.
- **Remotes**: the same Remote firmware as in CT-485 mode. A Remote learns
  which mode it is in from the hub's message and changes its screens to suit.

No board holds a Home Assistant token. Everything goes over the MQTT broker
the house already uses.

## What the hub never does

- It never drives equipment. No CT-485, RS-485 or relay code is linked into
  the image.
- It never publishes a `climate` entity. Two thermostats for one furnace is
  the thing this mode exists to prevent. It publishes sensors only.
- It never decides the setpoint. The thermostat owns it; a tap is a request.

## A tap, start to finish

1. A person taps + on any panel. That panel shows the new number at once, in
   amber, with "Setting 21.0°...".
2. The hub waits 1.5 s for more taps, then sends one command to the bridge.
3. The bridge clamps it to the limits set in the blueprint and calls the
   thermostat.
4. When the thermostat's own state shows the new target, every panel turns the
   number white again.
5. If that has not happened after 90 s, every panel goes back to the
   thermostat's real target and shows "Thermostat did not take the change".
   On the reference house's cloud-polled thermostat the confirmation took
   about 5 s (measured 2026-12-24), so 90 s leaves a wide margin.

While Home Assistant is silent (no bridge message for 150 s) or the thermostat
is unavailable, the + and − buttons are dimmed and taps are refused. The room
temperatures keep working.

## Screens

- **Home**: house temperature, the thermostat's one target (two cards only if
  the thermostat is in a two-setpoint mode), what it is doing, and a status
  line: heat source, rate period and price, and how old the thermostat's last
  report is (amber past 15 minutes).
- **Rooms** (the Sensors tab): one row per room with its temperature and how
  far it is from the target. Blue is more than a degree below, orange more
  than a degree above. A room with no current reading says so and for how
  long. The title line gives the spread and the coldest and warmest room. The
  switch on each row still chooses whether that room counts toward the house
  temperature. The colours inform; nothing is controlled from them. The
  board's own sensor is listed as "This panel": it is a backup, used only
  when no room is reporting.
- **System**: what the thermostat reports, and a 12-hour graph of the house
  temperature, the target and the outside temperature. The house and the
  target share the left scale; the outside temperature has its own scale on
  the right, so a cold day does not flatten the house line. The numbers
  beside the graph are each scale's top and bottom. The graph is filled by
  the SlyLog graph publisher (`slylog/graph_publisher.py`) when there is
  one, and from the panel's own five-minute samples when there is not.
- **Hidden**: Presets, holds, vacation, Fan, Smart setpoints, emergency heat
  and the RS-485 tools. They belong to a furnace controller. The mode sheet
  offers only the modes the thermostat lists.

## MQTT

Bridge (Home Assistant ⇄ hub):

| Topic | Direction | Retained | Payload |
| --- | --- | --- | --- |
| `slytherm/bridge/state` | HA → hub | yes | JSON, on every thermostat change and once a minute |
| `slytherm/bridge/cmd` | hub → HA | no | `{"type":"setpoint","targetC":20.5}`, `{"type":"setpoint","lowC":19,"highC":24}`, `{"type":"mode","mode":"heat"}` |

`slytherm/bridge/state` fields: `v` (1), `ts`, `ok`, `mode`, `modes`,
`action`, `targetC`, `lowC`, `highC`, `currentC`, `rh`, `minC`, `maxC`,
`reported`, `heatSource`, `tariff`, `price`, `outdoorC`. `null` means absent.
`minC` and `maxC` are the limits a panel may set: the tighter of the
blueprint's limits and the thermostat's own. `reported` is when the
integration last heard from the thermostat. It is only sent when the
blueprint is given a "last heard from" entity, because a `climate` entity's
own timestamps only move when a value changes.
The once-a-minute message is also the heartbeat. There is no acknowledgement
of a command: the confirmation is the thermostat's state coming back.

Hub → panels: `slytherm/remote/state` (retained) is the same message a CT-485
Controller sends, with these fields added:

| Field | Meaning |
| --- | --- |
| `"be":"ha"` | marker: the fields below are present |
| `single` | one target (`true`) or a low/high pair |
| `tgt` | the thermostat has a target at all |
| `pend` | a request is on its way |
| `link` | `ok`, `ha_down`, `therm_down` or `none` (never seen) |
| `thermAgeS` | age of the thermostat's last report, in seconds; omitted when unknown |
| `modes` | bit mask: 1 off, 2 heat, 4 cool, 8 heat_cool |
| `minC`, `maxC` | the limits a target is clamped to |
| `note` | text to show after a refused change |
| `heatSource`, `tariff`, `price` | status line, as given to the bridge |

With one target, `heatC`/`coolC` still carry a legal pair so that a Remote on
older firmware shows something sensible: the side that matches the mode is the
target.

Panels → hub: `slytherm/remote/<id>/intent`. Dashboard mode adds
`{"id":N,"type":"target","targetC":21.5}`; `mode` intents are unchanged.
Presets, holds and vacation intents are ignored.

Hub → Home Assistant (discovery, all sensors): house temperature, room
spread, coldest room, warmest room, thermostat link, and per room: age,
participating, calibration offset. `slytherm/state/rooms` (retained) carries
`{"n":4,"spread":2.7,"coldest":"bedroom","coldestC":17.7,"warmest":"living","warmestC":20.4,"targetC":20.0}`.

## Installing the hub

The hub has its own update target, `dash-s3`, so the update catalog can never
hand it a furnace image or the reverse. The first install is over USB:

```
pio run -e dashboard_s3 -t upload
```

On a board that ran the CT-485 Controller firmware, the hub reads the Wi-Fi
network, room choices, calibration offsets and screen lock the Controller
saved, and the broker address if one was saved on the board. Otherwise it
finds the broker by mDNS, or you enter it under Settings, Networking. A blank
board starts the on-glass Wi-Fi setup. The image carries no passwords.

**The cutover.** The first time the hub connects, it removes the old
Controller's entities from Home Assistant: the `climate` entity and the
furnace, fan, hold, energy and compressor entities. The per-room sensor
entities stay. Anything in Home Assistant that used the old `climate` entity
must be moved to the real thermostat first.

Do not run a hub and a CT-485 Controller on the same broker. Both would answer
the panels.

## Checks

- `pio test -e native -f test_dashboard_hub -f test_thermostat_mirror -f test_rooms_view -f test_trend_scale`
- `tools/ha_bridge_e2e.sh` runs the blueprint in a throwaway Home Assistant
  with a test thermostat and checks ten behaviours, including the clamps.

## Not built yet

- Acting on a cold or warm room (phase 4: warn first, then control, starting
  in shadow).
- Fahrenheit.
