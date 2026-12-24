"""graph_publisher — publish the System-tab trend graph series to MQTT (#156).

A SEPARATE process from the collector (which by design never publishes). Every
STEP_S it downsamples the last 12 h from TimescaleDB into N=144 five-minute
buckets and publishes a RETAINED `slytherm/graph/system` with three series, in
INT DECI-DEGREES (temp x 10) so the device drops them straight into its LVGL
ring buffers. 32767 (= LV_CHART_POINT_NONE, INT16_MAX) marks a bucket with no
data, so the device leaves a gap there. (Until 2026-12-24 this sent -32768,
which the device drew as a temperature: one gap emptied the whole graph.) Values are aligned to a fixed grid ending at the newest whole bucket:

  {"step_s":300,"n":144,"end":<unix of last bucket>,
   "oat":[...], "set":[...], "room":[...]}

  oat  = outside temperature        (outdoor_temps.temp_c)
  set  = the target in play         (hvac_state: heat sp in heat, cool sp in cool,
                                     the nearer of the two in auto, nothing when off)
  room = house temperature          (hvac_state.fused_temp: the rooms' weighted
                                     average, as the panels show it)

Both `set` and `room` come from `hvac_state`, which the collector fills from the
retained `slytherm/remote/state`. A CT-485 Controller and a dashboard-mode hub
both publish that topic, so the graph works in either mode. (Until 2026-12-24
they came from `shadow_demands`, which only a CT-485 Controller fills: on a hub
the two lines stopped at the cutover.)
"""
import json
import logging
import time

import paho.mqtt.client as mqtt
import psycopg

from . import config

log = logging.getLogger("graph_publisher")

TOPIC = "slytherm/graph/system"
N = 144            # chart points (matches firmware kGraphPts)
STEP_S = 300       # 5-minute buckets -> 12 h window
NONE = 32767       # LV_CHART_POINT_NONE on the device (INT16_MAX in LVGL 8)

# (bucket_ts, value) -> {bucket_index (epoch//STEP_S): value}
_Q_OAT = ("select time_bucket('5 minutes', ts) b, avg(temp_c) "
          "from outdoor_temps where ts > now() - interval '12 hours' group by b")
_Q_ROOM = ("select time_bucket('5 minutes', ts) b, avg(fused_temp) "
           "from hvac_state where ts > now() - interval '12 hours' "
           "and coalesce((extra->>'fusedTempValid')::boolean, true) group by b")
# `tgt` is only sent by a dashboard-mode hub: false while its thermostat has no
# target to show. `heat_cool` is Home Assistant's name for auto.
_Q_SET = ("select time_bucket('5 minutes', ts) b, avg(case "
          "when not coalesce((extra->>'tgt')::boolean, true) then null "
          "when mode in ('heat', 'emergency_heat') then heat_sp "
          "when mode = 'cool' then cool_sp "
          "when mode in ('auto', 'heat_cool') then "
          "(case when abs(fused_temp - heat_sp) <= abs(cool_sp - fused_temp) "
          "then heat_sp else cool_sp end) end) "
          "from hvac_state where ts > now() - interval '12 hours' group by b")


def _bucketed(conn, sql):
    out = {}
    with conn.cursor() as cur:
        cur.execute(sql)
        for b, v in cur.fetchall():
            if v is not None:
                out[int(b.timestamp()) // STEP_S] = float(v)
    return out


def _series(m, base):
    return [int(round(m[base + i] * 10)) if (base + i) in m else NONE for i in range(N)]


def run():
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(name)s %(levelname)s %(message)s")
    conn = psycopg.connect(autocommit=True)  # PG* env vars, same as the collector
    cli = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="slylog-graph-pub")
    cli.connect(config.BROKER, config.BROKER_PORT, keepalive=60)
    cli.loop_start()
    log.info("graph_publisher up: broker=%s topic=%s", config.BROKER, TOPIC)
    while True:
        try:
            base = (int(time.time()) // STEP_S) - (N - 1)
            oat = _bucketed(conn, _Q_OAT)
            room = _bucketed(conn, _Q_ROOM)
            setp = _bucketed(conn, _Q_SET)
            payload = json.dumps(
                {"step_s": STEP_S, "n": N, "end": (base + N - 1) * STEP_S,
                 "oat": _series(oat, base), "set": _series(setp, base), "room": _series(room, base)},
                separators=(",", ":"))
            cli.publish(TOPIC, payload, qos=0, retain=True)
            log.info("published: oat=%d room=%d set=%d buckets, %d bytes",
                     len(oat), len(room), len(setp), len(payload))
        except Exception as e:  # noqa: BLE001 — keep the loop alive across DB/broker blips
            log.warning("publish failed: %s", e)
            try:
                if conn.closed:
                    conn = psycopg.connect(autocommit=True)
            except Exception:
                pass
        time.sleep(STEP_S)


if __name__ == "__main__":
    run()
