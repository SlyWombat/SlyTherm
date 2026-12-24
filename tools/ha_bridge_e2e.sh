#!/bin/bash
# End-to-end check of ha/blueprints/slytherm_thermostat_bridge.yaml (#234).
#
# Starts a throwaway Home Assistant and a throwaway MQTT broker on their own
# Docker network, makes one automation from the blueprint against a
# generic_thermostat, then sends commands on slytherm/bridge/cmd and checks
# what comes back on slytherm/bridge/state. Everything is removed on exit.
# It does not touch a real Home Assistant or a real broker.
#
# Needs: docker. Run from the repo root:
#   tools/ha_bridge_e2e.sh
#   HA_IMAGE=ghcr.io/home-assistant/home-assistant:2026.12.2 tools/ha_bridge_e2e.sh
set -u
HERE=$(cd "$(dirname "$0")/.." && pwd)
IMG=${HA_IMAGE:-ghcr.io/home-assistant/home-assistant:stable}
NET=sbt-net
D=$(mktemp -d)
FAILS=0
cleanup() {
  docker rm -f sbt-ha sbt-mqtt >/dev/null 2>&1
  docker network rm $NET >/dev/null 2>&1
}
wipe() {  # Home Assistant writes its files as root: remove them from a container
  docker run --rm --network none -v "$D":/d --entrypoint rm $IMG -rf /d/e2e >/dev/null 2>&1
  rmdir "$D" 2>/dev/null
}
trap 'cleanup; wipe' EXIT
cleanup
mkdir -p $D/e2e/blueprints/automation/slytherm $D/e2e/.storage
cp "$HERE/ha/blueprints/slytherm_thermostat_bridge.yaml" $D/e2e/blueprints/automation/slytherm/
cat > $D/e2e/configuration.yaml <<'YAML'
homeassistant:
  name: bridge-e2e
  unit_system: metric
  time_zone: America/Toronto
logger:
  default: warning
input_boolean:
  heater:
  heat_source:
    initial: true
  heard:
input_number:
  room:
    min: 0
    max: 40
    step: 0.1
    initial: 20.4
template:
  - sensor:
      - name: room
        state: "{{ states('input_number.room') }}"
        device_class: temperature
        unit_of_measurement: "°C"
      - name: tariff
        state: "Mid-Peak"
      - name: price
        state: "0.146"
        unit_of_measurement: "$/kWh"
      - name: outdoor
        state: "9.4"
        device_class: temperature
        unit_of_measurement: "°C"
climate:
  - platform: generic_thermostat
    name: test
    heater: input_boolean.heater
    target_sensor: sensor.room
    min_temp: 5
    max_temp: 30
    target_temp: 20
    initial_hvac_mode: heat
automation:
  - id: bridge
    alias: bridge
    use_blueprint:
      path: slytherm/slytherm_thermostat_bridge.yaml
      input:
        thermostat: climate.test
        heat_source_entity: input_boolean.heat_source
        tariff_entity: sensor.tariff
        price_entity: sensor.price
        outdoor_entity: sensor.outdoor
        heard_entity: input_boolean.heard
YAML
cat > $D/e2e/.storage/core.config_entries <<'JSON'
{"version":1,"minor_version":1,"key":"core.config_entries","data":{"entries":[
{"entry_id":"0123456789abcdef0123456789abcdef","version":1,"domain":"mqtt","title":"sbt-mqtt",
 "data":{"broker":"sbt-mqtt","port":1883},"options":{},"pref_disable_new_entities":false,
 "pref_disable_polling":false,"source":"user","unique_id":null,"disabled_by":null}]}}
JSON
docker network create $NET >/dev/null
docker run -d --rm --name sbt-mqtt --network $NET eclipse-mosquitto:2 mosquitto -c /mosquitto-no-auth.conf >/dev/null
docker run -d --rm --name sbt-ha --network $NET -v $D/e2e:/config $IMG >/dev/null
sub() { docker exec sbt-mqtt mosquitto_sub -t slytherm/bridge/state -C 1 -W "$1" 2>/dev/null; }
pub() { docker exec sbt-mqtt mosquitto_pub -t slytherm/bridge/cmd -m "$1"; }
# wait until a state with a given substring shows up (retained, so poll)
want() { # label, substring, seconds
  for i in $(seq 1 "$3"); do
    m=$(sub 2)
    case "$m" in *"$2"*) echo "PASS $1: $m"; return 0;; esac
    sleep 1
  done
  echo "FAIL $1: wanted [$2], last [$m]"; FAILS=$((FAILS+1)); return 1
}
want "first state after start" '"ok":true' 150 || { docker logs sbt-ha 2>&1 | tail -30; exit 1; }
sleep 15   # Home Assistant subscribes a few seconds after it starts
want "limits are the panel's, not the thermostat's" '"minC":10.0,"maxC":28.0,' 10
want "last heard comes from the chosen entity" '"reported":1' 10
pub '{"type":"setpoint","targetC":21.5}';            want "setpoint 21.5" '"targetC":21.5,' 20
pub '{"type":"setpoint","targetC":40}';              want "clamped to ceiling 28" '"targetC":28.0,' 20
pub '{"type":"setpoint","targetC":1}';               want "clamped to floor 10" '"targetC":10.0,' 20
pub '{"type":"setpoint","targetC":"warm"}'; pub 'not json at all'; pub '{"type":"mode","mode":"dry"}'
sleep 3;                                             want "garbage ignored, still 10 and heat" '"mode":"heat"' 10
pub '{"type":"mode","mode":"off"}';                  want "mode off" '"mode":"off"' 20
pub '{"type":"mode","mode":"heat"}';                 want "mode heat" '"mode":"heat"' 20
docker exec sbt-mqtt mosquitto_pub -t slytherm/bridge/cmd -m '{"type":"setpoint","targetC":20}'; want "back to 20" '"targetC":20.0,' 20
echo "--- last state as published:"; sub 3
echo "--- warnings/errors in the Home Assistant log:"
docker logs sbt-ha 2>&1 | grep -i -E "error|warning|exception" | grep -v -i "ffmpeg\|turbojpeg\|bluetooth\|go2rtc\|safe mode" | cut -c1-260 | tail -15
echo "--- $FAILS failed"
[ "$FAILS" -eq 0 ]
