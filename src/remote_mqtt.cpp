#include "remote_mqtt.h"

#include <Arduino.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <PubSubClient.h>

#include "ota_client.h"  // #111: no-op inlines unless -DSLYTHERM_OTA
#include <WiFi.h>

#include <cstring>
#include <ctime>
#include <vector>

#include "DettsonConfig.h"  // #190 broker-ladder constants (kMqttFallback*)
#include "HaMqtt.h"        // parsePresetRosterJson (pure, shared with the Controller)
#include "RemoteLink.h"    // #102 codec: echo/status parsers + intent builders
#include "boot_guard.h"   // #123: boot/crash telemetry payload
#include "mqtt_cfg.h"
#include "wifi_prov.h"   // #121: wifi_prov owns the radio
#ifdef SLYTHERM_CAM
#include "remote_camera.h"   // #150: MQTT privacy switch for the camera
#include "remote_capture.h"  // #181: audit-capture receiver URL cmd
#endif

// #156: ui_main.cpp, MQTT-task safe (parses ints into a buffer, never touches
// LVGL). Forward-declared so this module needn't pull in the LVGL-heavy ui_shared.h.
namespace slytherm_ui { void ingestGraphSeries(const char* json); }

namespace remote_mqtt {
namespace {

// #113: injected by tools/version_flag.py; fallback keeps ad-hoc builds compiling.
#ifndef SLYTHERM_FW_VERSION
#define SLYTHERM_FW_VERSION "0.0.0-dev"
#endif

namespace rl = remote_link;
namespace hm = dettson::hamqtt;
using namespace dettson;
using namespace dettson::ui;

WiFiClient gNet;
PubSubClient gMqtt(gNet);
Preferences gPrefs;

UiModel* gModel = nullptr;
SemaphoreHandle_t gModelMux = nullptr;
inline void L() { if (gModelMux) xSemaphoreTake(gModelMux, portMAX_DELAY); }
inline void U() { if (gModelMux) xSemaphoreGive(gModelMux); }

char gId[16] = {};        // last 3 MAC bytes, hex -- e.g. "d2d30c"
char gClientId[32] = {};  // "slytherm-remote-d2d30c"
char gAvailTopic[48] = {};
char gIntentTopic[48] = {};
// #111 OTA surface, per-Remote (a shared cmd topic would update every
// Remote on the broker at once): slytherm/remote/<id>/cmd/ota_check|
// ota_apply -> requests; .../state/ota -> live client status.
char gOtaCheckTopic[56] = {};
char gOtaApplyTopic[56] = {};
char gOtaStateTopic[56] = {};
#ifdef SLYTHERM_CAM
char gCamTopic[56] = {};  // #150: slytherm/remote/<id>/cmd/camera ("0" = off)
#endif
char gOtaStateCache[192] = {};  // diff suppression ("" -> republish)

// Topic literals (the Remote build doesn't compile the Controller's src/;
// these mirror hm::topic — one product namespace, docs/11).
constexpr const char* kRemoteState = "slytherm/remote/state";
constexpr const char* kControllerStatus = "slytherm/controller/status";
constexpr const char* kAvailability = "slytherm/availability";
constexpr const char* kPresetRoster = "slytherm/config/presets";
constexpr const char* kOutdoorTemp = "slytherm/state/outdoor_temp";

uint32_t gLastDiscoverMs = 0;
uint32_t gLastConnectTryMs = 0;
// #190 broker ladder: rung 0 = configured/primary, rung 1 = the kdocker
// standby (bridged for slytherm/# incl. retained). Same fail-count advance +
// TCP-probe failback as the Controller; see DettsonConfig kMqttFallback*.
uint8_t  gBrokerRung = 0, gRungFails = 0;
uint32_t gFallbackSinceMs = 0;
// #109: broker retry backoff — 5s -> 60s while failing, reset on success.
constexpr uint32_t kConnMinMs = 5000;
constexpr uint32_t kConnMaxMs = 60000;
uint32_t gConnRetryMs = kConnMinMs;
uint32_t gAttempts = 0;

// #102: NVS-persisted monotonic intent id. The Controller's dedupe table
// keeps our last id across OUR reboots (it only resets when the Controller
// reboots) — an id restarting at 1 would mute every intent until it caught
// up, so the counter must survive reflash/reboot.
uint32_t gIntentId = 0;

// #103: suppression window — don't reconcile to an echo within this window
// of a locally-published intent (a retained echo in flight still carries
// the PRE-edit state and would yank the value mid-adjust).
constexpr uint32_t kEchoSuppressMs = 2000;
uint32_t gLastIntentMs = 0;
// #174: QoS0 intents are silently lost if the Controller is mid-reboot when we
// publish. Track the last one and re-send it (same id -> the Controller dedupes)
// until a controller echo confirms delivery or the retry budget is spent.
constexpr uint32_t kIntentRetryMs   = 3000;
constexpr uint8_t  kIntentMaxRetries = 4;
std::string gOutstandingJson;
uint32_t    gOutstandingSentMs = 0;
uint8_t     gOutstandingRetries = 0;
volatile bool gEchoSinceIntent = false;  // set by onMessage on any controller echo

bool gControllerOnline = false;
char gControllerCid[16] = {};

// #128: fan state cached from the Controller's retained state/fan_* topics.
// Defaults mirror the Controller's compile-time defaults until the retained
// truth arrives (seconds after connect). The Fan sheet's getters read these;
// its edits are published straight back to the fan cmd topics.
uint8_t gFanMode = 0;         // 0=auto,1=on,2=circulate
uint32_t gFanCircMin = 15;    // circulate minutes-per-hour
uint8_t gFanCircPct = 25;     // circulate speed % (Low)
bool gSmartRec = false;       // #183 smart setpoints (retained state cache)

// ---- #117: live sensor rows, assembled from the Controller's retained
// topics (roster gives order+names; per-sensor topics fill the cells). ----
constexpr const char* kFusionTopic = "slytherm/state/fusion";
struct RowSrc {
  bool used = false;
  char id[24] = {};
  char name[24] = {};
  uint32_t maxAgeS = 900;
  bool hasTemp = false;
  float tempC = 0.0f;
  uint32_t ageS = 0xFFFFFFFFu;
  bool participating = false;
  bool occupied = false;
  uint32_t lastSeenEpoch = 0;
  bool dominant = false;
  // Optimistic-toggle bookkeeping: pendingPart marks a locally-flipped
  // participation choice awaiting the Controller's confirming echo; pendingWant
  // is that desired state. A confirming echo (==pendingWant) clears pendingPart;
  // a disagreeing echo while pending is STALE and ignored (never reverts the
  // flip). Un-confirmed intents are re-sent on reconnect (flaky-link recovery).
  bool pendingPart = false;
  bool pendingWant = false;
  bool needsPublish = false;  // #165: UI task flagged a change; loop task (owns gMqtt) publishes it
};
RowSrc gRows[kMaxSensorRows] = {};
uint8_t gRowCount = 0;
bool gRowsDirty = false;      // rebuild + push into the model on the next loop
bool gFusionOccupied = false;

// #165: gRows[] is written by onMessage (loop task, inside gMqtt.loop()) AND by
// the UI-task setters (toggleSensorParticipation etc.). Guard every access with
// this dedicated mutex — kept separate from gModelMux so the row snapshot never
// nests with the model lock. Fan-setter intents from the UI task ride the same
// hand-off: the UI task records the wanted command here, the loop task (the only
// one allowed to touch the non-thread-safe PubSubClient) publishes it.
SemaphoreHandle_t gRowsMux = nullptr;
inline void RL() { if (gRowsMux) xSemaphoreTake(gRowsMux, portMAX_DELAY); }
inline void RU() { if (gRowsMux) xSemaphoreGive(gRowsMux); }

bool     gPendingFanMode = false; uint8_t  gPendingFanModeVal = 0;
bool     gPendingFanCirc = false; uint32_t gPendingFanCircMin = 0; uint8_t gPendingFanCircPct = 0;
bool     gPendingSmartRec = false; bool    gPendingSmartRecVal = false;  // #183

RowSrc* rowById(const char* id) {
  for (uint8_t i = 0; i < gRowCount; ++i)
    if (strncmp(gRows[i].id, id, sizeof(gRows[i].id)) == 0) return &gRows[i];
  return nullptr;
}

// Push the assembled rows + presence into the UiModel (1 Hz max via gRowsDirty).
void publishRowsToModel() {
  SensorRow rows[kMaxSensorRows] = {};
  uint8_t n = 0;
  const uint32_t nowEpoch = static_cast<uint32_t>(time(nullptr));
  const bool clockOk = nowEpoch > 1600000000u;  // pre-NTP: ages unknown
  // Presence line: freshest last_seen across rows (mirrors the Controller).
  bool anyReporting = false, present = false;
  uint32_t bestAge = 0xFFFFFFFFu;
  char bestRoom[24] = "";
  RL();  // #165: snapshot gRows under the lock; rows[] copies out, so nothing dangles
  for (uint8_t i = 0; i < gRowCount && n < kMaxSensorRows; ++i) {
    const RowSrc& r = gRows[i];
    if (!r.used) continue;
    SensorRow& o = rows[n++];
    strlcpy(o.name, r.name, sizeof(o.name));
    o.tempC = r.tempC;
    o.occupied = r.occupied;
    o.ageS = r.ageS == 0xFFFFFFFFu ? 0 : r.ageS;
    o.participating = r.participating;
    o.healthy = r.hasTemp && r.ageS != 0xFFFFFFFFu && r.ageS < r.maxAgeS;
    o.dominant = r.dominant;
    uint32_t occAge = 0xFFFFFFFFu;
    if (r.occupied) occAge = 0;
    else if (clockOk && r.lastSeenEpoch > 0 && nowEpoch >= r.lastSeenEpoch)
      occAge = nowEpoch - r.lastSeenEpoch;
    o.lastOccAgeS = occAge;
    if (r.lastSeenEpoch > 0 || r.occupied) anyReporting = true;
    if (r.occupied) present = true;
    if (occAge < bestAge) { bestAge = occAge; strlcpy(bestRoom, r.name, sizeof(bestRoom)); }
  }
  RU();
  L();
  gModel->setSensorRows(rows, n);
  gModel->setPresence(anyReporting, present || (bestAge < 3u * 3600u), anyReporting,
                      bestRoom, bestAge);
  U();
}

void applyEcho(const rl::ControllerEcho& e) {
  L();
  gModel->setSetpoints(e.heatC, e.coolC);
  UserMode m = UserMode::kOff;
  if (e.emHeat) m = UserMode::kEmergencyHeat;
  else if (e.mode == rl::Mode::kHeat) m = UserMode::kHeat;
  else if (e.mode == rl::Mode::kCool) m = UserMode::kCool;
  else if (e.mode == rl::Mode::kHeatCool) m = UserMode::kAuto;
  gModel->setUserMode(m);
  HoldType h = HoldType::kNone;
  switch (e.hold) {
    case rl::Hold::kUntilNextPreset: h = HoldType::kUntilNextPreset; break;
    case rl::Hold::kTwoHours: h = HoldType::kTwoHours; break;
    case rl::Hold::kFourHours: h = HoldType::kFourHours; break;
    case rl::Hold::kIndefinite: h = HoldType::kIndefinite; break;
    default: break;
  }
  gModel->setHoldStatus(h, e.holdRemainS);
  gModel->setActivePreset(e.activePreset.c_str());
  gModel->setFusedTemp(e.fusedTempC, e.fusedTempValid);
  // #116: action + equipment (wire strings from state/action|active_equipment).
  HvacAction a = HvacAction::kIdle;
  if (e.action == "heating") a = HvacAction::kHeating;
  else if (e.action == "cooling") a = HvacAction::kCooling;
  else if (e.action == "fan") a = HvacAction::kFanOnly;
  else if (e.action == "defrosting") a = HvacAction::kDefrosting;
  gModel->setHvacAction(a);
  uint8_t eq = kEquipNone;
  if (e.equipment == "gas_heat") eq = kEquipGas;
  else if (e.equipment == "hp_heat") eq = kEquipHpHeat;
  else if (e.equipment == "cool") eq = kEquipHpCool;
  else if (e.equipment == "defrost") eq = kEquipGas | kEquipHpHeat;  // tempering
  gModel->setActiveEquipment(eq);
  // #116: alarm summary — only touch the (dirtying) alarm list on change.
  static std::string sAlarmCache;
  std::string alarmSig;
  alarmSig.reserve(96);
  alarmSig += static_cast<char>('0' + (e.alarmN % 10));
  alarmSig += '|'; alarmSig += e.alarm1; alarmSig += '|'; alarmSig += e.alarm2;
  if (alarmSig != sAlarmCache) {
    sAlarmCache = alarmSig;
    gModel->clearAlarms();
    if (e.alarmN > 0 && !e.alarm1.empty()) gModel->pushAlarm(e.alarm1.c_str(), 0);
    if (e.alarmN > 1 && !e.alarm2.empty()) gModel->pushAlarm(e.alarm2.c_str(), 0);
    // More active than we carry texts for: a truthful overflow marker.
    if (e.alarmN > 2) gModel->pushAlarm("(more alarms on the Controller)", 0);
  }
  // #118: vacation banner round-trip.
  gModel->setVacation(e.vacationActive, e.vacBanner.c_str());
  // #234: the hub is in front of a thermostat it does not own. Its echo says
  // so, and the panel becomes a truthful view of that thermostat. An echo
  // without the marker is a CT-485 Controller's: back to the default view.
  if (e.dash.present) {
    DisplayState::ThermostatView t;
    t.backed = true;
    t.single = e.dash.single;
    t.hasTarget = e.dash.hasTarget;
    t.pending = e.dash.pending;
    switch (e.dash.link) {
      case rl::ThermLink::kOk: t.link = DisplayState::ThermLink::kOk; break;
      case rl::ThermLink::kHaDown: t.link = DisplayState::ThermLink::kHaDown; break;
      case rl::ThermLink::kThermDown: t.link = DisplayState::ThermLink::kThermDown; break;
      default: t.link = DisplayState::ThermLink::kNone; break;
    }
    t.ageS = e.dash.thermAgeS;
    t.modesMask = e.dash.modesMask;   // same bit layout on the wire and in the model
    t.minC = e.dash.minC;
    t.maxC = e.dash.maxC;
    strlcpy(t.note, e.dash.note.c_str(), sizeof(t.note));
    strlcpy(t.heatSource, e.dash.heatSource.c_str(), sizeof(t.heatSource));
    strlcpy(t.tariff, e.dash.tariff.c_str(), sizeof(t.tariff));
    t.hasPrice = e.dash.hasPrice;
    t.price = e.dash.price;
    gModel->setThermostat(t);
  } else if (gModel->state().therm.backed) {
    gModel->setThermostat(DisplayState::ThermostatView{});
  }
  U();
}

void applyRoster(const char* json) {
  std::vector<hm::PresetEntry> roster;
  if (!hm::parsePresetRosterJson(json, roster)) return;
  DisplayState::PresetView pv[kMaxPresets] = {};
  uint8_t n = 0;
  for (const auto& p : roster) {
    if (n >= kMaxPresets) break;
    strlcpy(pv[n].name, p.name.c_str(), sizeof(pv[n].name));
    pv[n].heatC = p.heatC;
    pv[n].coolC = p.coolC;
    ++n;
  }
  L();
  gModel->setPresets(pv, n);
  U();
  Serial.printf("[link] preset roster: %u presets\n", n);
}

void onMessage(char* topic, uint8_t* payload, unsigned int len) {
  // NUL-terminate a bounded copy (PubSubClient payloads aren't terminated).
  // #156: sized for the ~1.8 KiB slytherm/graph/system series (a smaller buf
  // silently drops it — the message never reaches the dispatch below).
  static char buf[2560];
  if (len >= sizeof(buf) || gModel == nullptr) return;
  memcpy(buf, payload, len);
  buf[len] = '\0';

  if (strcmp(topic, kRemoteState) == 0) {
    gEchoSinceIntent = true;  // #174: a controller echo means our last intent landed
    if (gLastIntentMs != 0 && millis() - gLastIntentMs < kEchoSuppressMs) return;  // #103
    rl::ControllerEcho e;
    if (rl::parseRemoteStateJson(buf, e)) applyEcho(e);
    else Serial.println("[link] BAD remote/state payload (rejected whole)");
  } else if (strcmp(topic, kAvailability) == 0) {
    gControllerOnline = (strcmp(buf, "online") == 0);
    Serial.printf("[link] controller availability: %s\n", buf);
  } else if (strcmp(topic, kControllerStatus) == 0) {
    rl::ControllerStatus cs;
    if (rl::parseControllerStatusJson(buf, cs) && strcmp(gControllerCid, cs.cid.c_str()) != 0) {
      strlcpy(gControllerCid, cs.cid.c_str(), sizeof(gControllerCid));
      Serial.printf("[link] bound controller cid=%s version=%s\n", gControllerCid, cs.version.c_str());
    }
  } else if (strcmp(topic, kPresetRoster) == 0) {
    applyRoster(buf);
  } else if (strcmp(topic, gOtaCheckTopic) == 0) {
    ota::requestCheck();   // payload ignored; no-op mid-phase (#111)
  } else if (strcmp(topic, gOtaApplyTopic) == 0) {
    // #182: payload "force" clears the crash-loop guard ("manual retry only")
    ota::requestApply(strcmp(buf, "force") == 0);
#ifdef SLYTHERM_CAM
  } else if (strcmp(topic, gCamTopic) == 0) {
    // #150 privacy switch: "0" disables (no frame leaves the device), anything
    // else re-enables. Default at boot is enabled (pilot device). Does NOT
    // gate the #181 audit capture (owner decision — see remote_capture.h).
    remote_camera::setEnabled(strcmp(buf, "0") != 0);
  } else if (strcmp(topic, "slytherm/cmd/capture_url") == 0) {
    // #181: audit-capture receiver URL ("" -> compiled default, "off" -> disable).
    remote_capture::setUrl(buf);
#endif
  } else if (strcmp(topic, "slytherm/cmd/ota_mirror") == 0) {
    // #129: fleet-wide LAN OTA mirror ("" or "clear" -> GitHub direct).
    ota::setMirror(strcmp(buf, "clear") == 0 ? "" : buf);
  } else if (strcmp(topic, hm::topic::kCmdLockClear) == 0) {
    // #45: forgotten-PIN recovery now releases THIS remote's screen lock too,
    // not just the Controller's. clearUserPin() unlocks + wipes the PIN; the
    // periodic lock-persist (main_remote #120) writes the cleared blob to NVS.
    // Payload must be EXACTLY "clear_user_pin" (empty tombstone is ignored).
    if (hm::parseLockClearCommand(buf).ok) {
      L(); gModel->clearUserPin(); U();
      Serial.println("[lock] user PIN cleared via slytherm/cmd/lock_clear");
    }
  } else if (strcmp(topic, "slytherm/config/sensors") == 0) {  // #117 roster
    std::vector<hm::SensorRosterEntry> roster;
    if (!hm::parseSensorRosterJson(buf, roster)) return;
    RowSrc fresh[kMaxSensorRows] = {};
    uint8_t n = 0;
    RL();  // #165: rowById + the whole-array memcpy vs a UI-task toggle
    for (const auto& e : roster) {
      if (n >= kMaxSensorRows) break;
      RowSrc& r = fresh[n];
      r.used = true;
      strlcpy(r.id, e.id.c_str(), sizeof(r.id));
      strlcpy(r.name, e.name.empty() ? e.id.c_str() : e.name.c_str(), sizeof(r.name));
      if (e.hasMaxAge && e.maxAgeS > 0) r.maxAgeS = e.maxAgeS;
      if (RowSrc* prev = rowById(r.id)) {  // keep live cells across roster refreshes
        r.hasTemp = prev->hasTemp; r.tempC = prev->tempC; r.ageS = prev->ageS;
        r.participating = prev->participating; r.occupied = prev->occupied;
        r.lastSeenEpoch = prev->lastSeenEpoch; r.dominant = prev->dominant;
        r.pendingPart = prev->pendingPart; r.pendingWant = prev->pendingWant;
        r.needsPublish = prev->needsPublish;  // #165: don't drop an unsent flip on a roster refresh
      }
      ++n;
    }
    memcpy(gRows, fresh, sizeof(gRows));
    gRowCount = n;
    gRowsDirty = true;
    RU();
    Serial.printf("[link] sensor roster: %u rooms\n", n);
  } else if (strcmp(topic, kFusionTopic) == 0) {  // #117 occupancy + dominant
    rl::FusionView f;
    if (!rl::parseFusionJson(buf, f)) return;
    gFusionOccupied = f.occupied;
    RL();
    for (uint8_t i = 0; i < gRowCount; ++i)
      gRows[i].dominant = !f.dominant.empty() &&
                          strncmp(gRows[i].id, f.dominant.c_str(), sizeof(gRows[i].id)) == 0;
    gRowsDirty = true;
    RU();
  } else if (strncmp(topic, "slytherm/state/sensor/", 22) == 0) {  // #117 age|participating
    char id[24];
    const char* rest = topic + 22;
    const char* slash = strchr(rest, '/');
    if (!slash) return;
    size_t n = static_cast<size_t>(slash - rest);
    if (n == 0 || n >= sizeof(id)) return;
    memcpy(id, rest, n); id[n] = '\0';
    RL();  // #165: gRows row read/write vs a UI-task toggle
    RowSrc* r = rowById(id);
    if (r == nullptr) { RU(); return; }
    if (strcmp(slash, "/age") == 0) {
      char* end = nullptr;
      const unsigned long v = strtoul(buf, &end, 10);
      if (end != buf) { r->ageS = static_cast<uint32_t>(v); gRowsDirty = true; }
    } else if (strcmp(slash, "/participating") == 0) {
      const bool echoOn = strcmp(buf, "ON") == 0;
      // Reconcile the optimistic flip: while an intent is pending, an echo that
      // disagrees with what we asked for is STALE (a pre-change or in-flight
      // echo) and must not revert the flip. An agreeing echo confirms it.
      if (r->pendingPart && echoOn != r->pendingWant) {
        // stale — ignore (keep the optimistic value)
      } else {
        r->participating = echoOn;
        r->pendingPart = false;  // confirmed by the Controller
      }
      gRowsDirty = true;
    }
    RU();
  } else if (strncmp(topic, "slytherm/sensors/", 17) == 0) {  // #117 state|presence
    char id[24];
    const char* rest = topic + 17;
    const char* slash = strchr(rest, '/');
    if (!slash) return;
    size_t n = static_cast<size_t>(slash - rest);
    if (n == 0 || n >= sizeof(id)) return;
    memcpy(id, rest, n); id[n] = '\0';
    RL();  // #165: gRows row read/write vs a UI-task toggle
    RowSrc* r = rowById(id);
    if (r == nullptr) { RU(); return; }
    if (strcmp(slash, "/state") == 0) {
      hm::SensorReading sr;
      if (hm::parseSensorJson(buf, sr) && sr.hasTemp) {
        r->hasTemp = true; r->tempC = sr.tempC; r->ageS = 0;
        if (sr.hasOcc) r->occupied = sr.occupied;
        gRowsDirty = true;
      }
    } else if (strcmp(slash, "/presence") == 0) {
      rl::PresenceView pv;
      if (rl::parsePresenceJson(buf, pv)) {
        r->occupied = pv.occupied;
        if (pv.lastSeenEpoch > 0) r->lastSeenEpoch = pv.lastSeenEpoch;
        gRowsDirty = true;
      }
    }
    RU();
  } else if (strcmp(topic, kOutdoorTemp) == 0) {
    // Controller-published outdoor temp (plain float): feeds the top-bar
    // "Outside" readout and lets the #92 splash gate on the live link.
    char* end = nullptr;
    const float v = strtof(buf, &end);
    if (end != buf) {
      L();
      gModel->setOutdoor(v, true, OutdoorSource::kHaWeather);
      U();
    }
  } else if (strcmp(topic, hm::topic::kStateFanMode) == 0) {
    // #128: cache the Controller's retained fan state for the panel Fan sheet.
    auto p = hm::parseFanMode(buf);
    if (p.ok) gFanMode = static_cast<uint8_t>(p.value);
  } else if (strcmp(topic, hm::topic::kStateSmartRecovery) == 0) {
    // #183: cache the Controller's retained smart-setpoints state (Mode sheet).
    gSmartRec = (strcmp(buf, "ON") == 0);
  } else if (strcmp(topic, hm::topic::kStateFanCirculateMin) == 0) {
    char* end = nullptr;
    const unsigned long v = strtoul(buf, &end, 10);
    if (end != buf) gFanCircMin = static_cast<uint32_t>(v);
  } else if (strcmp(topic, hm::topic::kStateFanCirculatePct) == 0) {
    char* end = nullptr;
    const unsigned long v = strtoul(buf, &end, 10);
    if (end != buf) gFanCircPct = static_cast<uint8_t>(v);
  } else if (strcmp(topic, hm::topic::kStateGraph) == 0) {
    slytherm_ui::ingestGraphSeries(buf);   // #156: SlyLog trend series -> System-tab chart
  }
}

void deriveIds() {
  uint8_t mac[6];
  WiFi.macAddress(mac);
  snprintf(gId, sizeof(gId), "%02x%02x%02x", mac[3], mac[4], mac[5]);
  snprintf(gClientId, sizeof(gClientId), "slytherm-remote-%s", gId);
  snprintf(gAvailTopic, sizeof(gAvailTopic), "slytherm/remote/%s/status", gId);
  snprintf(gIntentTopic, sizeof(gIntentTopic), "slytherm/remote/%s/intent", gId);
  snprintf(gOtaCheckTopic, sizeof(gOtaCheckTopic), "slytherm/remote/%s/cmd/ota_check", gId);
  snprintf(gOtaApplyTopic, sizeof(gOtaApplyTopic), "slytherm/remote/%s/cmd/ota_apply", gId);
  snprintf(gOtaStateTopic, sizeof(gOtaStateTopic), "slytherm/remote/%s/state/ota", gId);
#ifdef SLYTHERM_CAM
  snprintf(gCamTopic, sizeof(gCamTopic), "slytherm/remote/%s/cmd/camera", gId);
#endif
}

void discoverBroker(uint32_t nowMs) {
  if (mqtt_cfg::hostSet() || nowMs - gLastDiscoverMs < 15000) return;
  gLastDiscoverMs = nowMs;
  static bool sMdnsUp = false;
  if (!sMdnsUp) sMdnsUp = MDNS.begin(gClientId);
  IPAddress ip;
  uint16_t pt = 0;
  int n = MDNS.queryService("mqtt", "tcp");
  if (n > 0) {
    ip = MDNS.address(0);
    pt = MDNS.port(0);
  } else {
    n = MDNS.queryService("home-assistant", "tcp");
    if (n > 0) {
      ip = MDNS.address(0);
      pt = 1883;
    }
  }
  if (n <= 0) {
    IPAddress hip = MDNS.queryHost("homeassistant");
    if (hip != IPAddress(0, 0, 0, 0)) {
      ip = hip;
      pt = 1883;
      n = 1;
    }
  }
  if (n > 0 && ip != IPAddress(0, 0, 0, 0)) {
    char host[24];
    snprintf(host, sizeof(host), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
    Serial.printf("[mqtt] mDNS discovered broker %s:%u\n", host, pt ? pt : 1883);
    mqtt_cfg::save(host, pt ? pt : 1883, "", "");
  }
}

void tryConnect(uint32_t nowMs) {
  if (!mqtt_cfg::hostSet() || gMqtt.connected() || nowMs - gLastConnectTryMs < gConnRetryMs) return;
  gLastConnectTryMs = nowMs;
  ++gAttempts;

  char host[64] = {}, user[48] = {}, pass[64] = {};
  uint16_t port = 1883;
  mqtt_cfg::current(host, sizeof(host), &port, user, sizeof(user), pass, sizeof(pass));
  if (gBrokerRung == 1) {  // #190: standby rung
    strlcpy(host, dettson::kMqttFallbackHost, sizeof(host));
    port = dettson::kMqttFallbackPort;
  }
  gMqtt.setServer(host, port);

  Serial.printf("[mqtt] connecting to %s:%u as \"%s\" (rung %u)...\n", host, port,
                gClientId, gBrokerRung);
  const char* muser = user[0] ? user : nullptr;
  const char* mpass = pass[0] ? pass : nullptr;
  if (gMqtt.connect(gClientId, muser, mpass, gAvailTopic, 0, true, "offline")) {
    gMqtt.publish(gAvailTopic, "online", true);
    gMqtt.subscribe(kRemoteState);       // retained echo -> instant restore (#102)
    gMqtt.subscribe(kControllerStatus);  // cid bind
    gMqtt.subscribe(kAvailability);      // Controller liveness (LWT-backed)
    gMqtt.subscribe(kPresetRoster);      // live preset roster
    gMqtt.subscribe(kOutdoorTemp);       // top-bar Outside readout
    gMqtt.subscribe(hm::topic::kStateFanMode);          // #128 fan state (retained)
    gMqtt.subscribe(hm::topic::kStateFanCirculateMin);
    gMqtt.subscribe(hm::topic::kStateFanCirculatePct);
    gMqtt.subscribe(hm::topic::kStateSmartRecovery);    // #183 smart setpoints (retained)
    gMqtt.subscribe("slytherm/config/sensors");          // #117 roster
    gMqtt.subscribe(kFusionTopic);                        // #117 occupancy/dominant
    gMqtt.subscribe("slytherm/state/sensor/+/age");       // #117 staleness
    gMqtt.subscribe("slytherm/state/sensor/+/participating");
    gMqtt.subscribe("slytherm/sensors/+/state");          // #117 per-room temp
    gMqtt.subscribe("slytherm/sensors/+/presence");       // #117 presence
    gMqtt.subscribe(gOtaCheckTopic);     // #111 OTA drive (per-Remote)
    gMqtt.subscribe(gOtaApplyTopic);
#ifdef SLYTHERM_CAM
    gMqtt.subscribe(gCamTopic);          // #150 camera privacy switch
    gMqtt.subscribe("slytherm/cmd/capture_url");  // #181 audit-capture receiver
#endif
    gMqtt.subscribe("slytherm/cmd/ota_mirror");  // #129 fleet-wide mirror set
    gMqtt.subscribe(hm::topic::kCmdLockClear);   // #45: forgotten-PIN recovery reaches remotes too
    gMqtt.subscribe(hm::topic::kStateGraph);     // #156: SlyLog-published System-tab trend series
    // Re-arm any un-confirmed participation intents for the loop-task pump: an
    // optimistic OFF pressed while the (flaky camera) link was down must not be
    // silently lost. The Controller re-applies idempotently and re-echoes truth.
    RL();
    for (uint8_t i = 0; i < gRowCount; ++i)
      if (gRows[i].pendingPart) gRows[i].needsPublish = true;
    RU();
    { char t[48];  // #123/#145: retained boot/crash telemetry (republish=false
      // marks the boot announce; reconnect echoes carry republish=true)
      snprintf(t, sizeof(t), "slytherm/remote/%s/boot", gId);
      gMqtt.publish(t, boot_guard::statusJson(millis() / 1000u).c_str(), true); }
    gOtaStateCache[0] = 0;               // republish OTA status after (re)connect
    // #111: broker connectivity = the post-OTA self-test (the Controller is
    // deliberately NOT required — OTA must work on a Remote with no
    // Controller on the network). Confirms a pending update; else no-op.
    ota::noteSelfTestPass();
    gConnRetryMs = kConnMinMs;           // backoff resets on success
    gRungFails = 0;                      // #190
    if (gBrokerRung == 1) gFallbackSinceMs = nowMs;
    Serial.println("[mqtt] connected; subscribed to controller echo/status/roster");
  } else {
    gConnRetryMs = gConnRetryMs + gConnRetryMs / 2;
    if (gConnRetryMs > kConnMaxMs) gConnRetryMs = kConnMaxMs;
    Serial.printf("[mqtt] connect failed, state=%d, rung=%u\n", gMqtt.state(), gBrokerRung);
    if (++gRungFails >= dettson::kBrokerFailsPerRung) {  // #190: next rung
      gRungFails = 0;
      gBrokerRung ^= 1;
      gConnRetryMs = kConnMinMs;  // fresh rung deserves a prompt attempt
    }
  }
}

// #190 failback: on the standby rung, TCP-probe the primary and only switch
// back when it answers — no blind reconnect flaps (each would LWT-blip this
// remote's availability). Called from loop().
void serviceBrokerLadder(uint32_t nowMs) {
  if (!gMqtt.connected() || gBrokerRung != 1 ||
      nowMs - gFallbackSinceMs < dettson::kBrokerProbePrimaryMs)
    return;
  gFallbackSinceMs = nowMs;
  char host[64] = {};
  uint16_t port = 1883;
  mqtt_cfg::current(host, sizeof(host), &port, nullptr, 0, nullptr, 0);
  if (!host[0]) return;
  WiFiClient probe;
  const bool primaryUp = probe.connect(host, port, 1500);
  probe.stop();
  if (primaryUp) {
    Serial.println("[mqtt] primary broker answering — failing back");
    gBrokerRung = 0;
    gRungFails = 0;
    gMqtt.disconnect();  // tryConnect reconnects on rung 0
  }
}

// Pop queued UiIntents (the UI applied them optimistically already) and
// publish each to slytherm/remote/<id>/intent. Vacation/ack intents have no
// #104 wire type yet — logged and dropped rather than silently banked (the
// docs/11 "NO intent queuing" rule).
void pumpIntents() {
  if (!gMqtt.connected() || gModel == nullptr) return;

  // #174: service an outstanding intent first — confirm it (a controller echo
  // arrived after we sent) or re-send it, before starting the next one.
  if (!gOutstandingJson.empty()) {
    if (gEchoSinceIntent) {                       // Controller echoed -> delivered
      gOutstandingJson.clear();
    } else if (millis() - gOutstandingSentMs >= kIntentRetryMs) {
      if (gOutstandingRetries >= kIntentMaxRetries) {
        Serial.println("[link] intent unconfirmed after retries — giving up");
        gOutstandingJson.clear();
      } else {
        ++gOutstandingRetries;
        gOutstandingSentMs = millis();
        gLastIntentMs = millis();  // keep the #103 echo-apply suppression armed
        gMqtt.publish(gIntentTopic, gOutstandingJson.c_str());
        Serial.printf("[link] intent retry %u -> %s\n", gOutstandingRetries, gOutstandingJson.c_str());
      }
    }
    return;  // one intent in flight at a time so retry can track it
  }

  for (;;) {
    UiIntent it;
    bool have = false;
    char presetName[kUiPresetNameLen] = {};
    L();
    have = gModel->popIntent(it);
    if (have && it.type == IntentType::kSetPreset) {
      const auto& st = gModel->state();
      const int idx = static_cast<int>(it.preset);
      if (idx >= 0 && idx < st.presetCount) strlcpy(presetName, st.presets[idx].name, sizeof(presetName));
    }
    U();
    if (!have) break;

    std::string j;
    switch (it.type) {
      case IntentType::kSetSetpoints: j = rl::intentSetpointsJson(gIntentId + 1, it.heatC, it.coolC); break;
      case IntentType::kSetTarget: j = rl::intentTargetJson(gIntentId + 1, it.targetC); break;  // #234
      case IntentType::kSetMode: {
        rl::Mode m = rl::Mode::kOff;
        if (it.mode == UserMode::kHeat || it.mode == UserMode::kEmergencyHeat) m = rl::Mode::kHeat;
        else if (it.mode == UserMode::kCool) m = rl::Mode::kCool;
        else if (it.mode == UserMode::kAuto) m = rl::Mode::kHeatCool;
        j = rl::intentModeJson(gIntentId + 1, m);
        break;
      }
      case IntentType::kSetPreset:
        if (presetName[0] == '\0') { Serial.println("[link] preset intent with no roster match, dropped"); continue; }
        j = rl::intentPresetJson(gIntentId + 1, presetName);
        break;
      case IntentType::kSetHold: {
        rl::Hold h = rl::Hold::kNone;
        switch (it.hold) {
          case HoldType::kUntilNextPreset: h = rl::Hold::kUntilNextPreset; break;
          case HoldType::kTwoHours: h = rl::Hold::kTwoHours; break;
          case HoldType::kFourHours: h = rl::Hold::kFourHours; break;
          case HoldType::kIndefinite: h = rl::Hold::kIndefinite; break;
          default: break;
        }
        if (h == rl::Hold::kNone) continue;
        j = rl::intentHoldJson(gIntentId + 1, h);
        break;
      }
      case IntentType::kClearHold: j = rl::intentClearHoldJson(gIntentId + 1); break;
      case IntentType::kSetVacation:  // #118
        j = rl::intentVacationJson(gIntentId + 1, it.vacStartDays, it.vacNights,
                                   it.heatC, it.coolC);
        break;
      case IntentType::kClearVacation: j = rl::intentClearVacationJson(gIntentId + 1); break;  // #118
      case IntentType::kAckAlarms: j = rl::intentAckAlarmsJson(gIntentId + 1); break;          // #118
      case IntentType::kOtaCheck:   // firmware upgrade is LOCAL to this Remote — not forwarded
#ifdef SLYTHERM_OTA
        ota::requestCheck();
#endif
        continue;
      case IntentType::kOtaApply:
#ifdef SLYTHERM_OTA
        ota::requestApply();
#endif
        continue;
      default:
        // Every user-visible intent must round-trip or not exist (#118) —
        // reaching this is a bug in whoever added a new IntentType.
        Serial.printf("[link] BUG: intent type %d has no wire form, dropped\n", static_cast<int>(it.type));
        continue;
    }

    ++gIntentId;
    gPrefs.putUInt("iid", gIntentId);  // survive reboot (Controller dedupes across our reboots)
    gLastIntentMs = millis();          // open the #103 echo-suppression window
    gEchoSinceIntent = false;          // #174: arm delivery confirmation for this intent
    gOutstandingJson = j;              // #174: retry until a controller echo confirms
    gOutstandingSentMs = millis();
    gOutstandingRetries = 0;
    gMqtt.publish(gIntentTopic, j.c_str());
    Serial.printf("[link] intent #%lu -> %s: %s\n", static_cast<unsigned long>(gIntentId), gIntentTopic, j.c_str());
    return;  // #174: one intent in flight; the next loop confirms/retries, then pops the rest
  }
}

// #165: the loop task publishes commands the UI task queued (participation flips
// + fan settings). Snapshot under the lock, release, THEN publish — never hold
// RL() across a PubSubClient call.
void pumpPendingCmds() {
  if (!gMqtt.connected()) return;
  struct { char id[24]; bool want; } parts[kMaxSensorRows];
  uint8_t nParts = 0;
  bool fanMode = false, fanCirc = false, smartRec = false, smartRecVal = false;
  uint8_t fanModeVal = 0, fanCircPct = 0;
  uint32_t fanCircMin = 0;
  RL();
  for (uint8_t i = 0; i < gRowCount && nParts < kMaxSensorRows; ++i) {
    if (!gRows[i].needsPublish) continue;
    strlcpy(parts[nParts].id, gRows[i].id, sizeof(parts[nParts].id));
    parts[nParts].want = gRows[i].pendingWant;
    ++nParts;
    gRows[i].needsPublish = false;
  }
  if (gPendingFanMode) { fanMode = true; fanModeVal = gPendingFanModeVal; gPendingFanMode = false; }
  if (gPendingFanCirc) { fanCirc = true; fanCircMin = gPendingFanCircMin; fanCircPct = gPendingFanCircPct; gPendingFanCirc = false; }
  if (gPendingSmartRec) { smartRec = true; smartRecVal = gPendingSmartRecVal; gPendingSmartRec = false; }
  RU();
  for (uint8_t i = 0; i < nParts; ++i) {
    char t[64];
    snprintf(t, sizeof(t), "slytherm/cmd/sensor/%s/participating", parts[i].id);
    gMqtt.publish(t, parts[i].want ? "ON" : "OFF");
    Serial.printf("[link] participation %s -> %s (sent)\n", parts[i].id, parts[i].want ? "ON" : "OFF");
  }
  if (fanMode) {
    const hm::FanMode m = static_cast<hm::FanMode>(fanModeVal);
    gMqtt.publish(hm::topic::kCmdFanMode, hm::toString(m));
    Serial.printf("[link] fan mode -> %s\n", hm::toString(m));
  }
  if (fanCirc) {
    char b[12];
    snprintf(b, sizeof(b), "%lu", static_cast<unsigned long>(fanCircMin));
    gMqtt.publish(hm::topic::kCmdFanCirculateMin, b);
    snprintf(b, sizeof(b), "%u", static_cast<unsigned>(fanCircPct));
    gMqtt.publish(hm::topic::kCmdFanCirculatePct, b);
    Serial.printf("[link] fan circulate -> %lumin %u%%\n",
                  static_cast<unsigned long>(fanCircMin), static_cast<unsigned>(fanCircPct));
  }
  if (smartRec) {
    gMqtt.publish(hm::topic::kCmdSmartRecovery, smartRecVal ? "ON" : "OFF");
    Serial.printf("[link] smart setpoints -> %s\n", smartRecVal ? "ON" : "OFF");
  }
}

}  // namespace

void attachModel(UiModel* model, SemaphoreHandle_t mux) {
  gModel = model;
  gModelMux = mux;
}

void begin() {
  deriveIds();
  if (!gRowsMux) gRowsMux = xSemaphoreCreateMutex();  // #165: guards gRows + fan pending
  Serial.printf("[mqtt] client id: %s\n", gClientId);
  gPrefs.begin("rlink", false);
  gIntentId = gPrefs.getUInt("iid", 0);
  gMqtt.setBufferSize(2560);  // remote/state + roster + #156 graph series (~1.8KiB) exceed the 256 default
  gMqtt.setCallback(onMessage);
  mqtt_cfg::begin("", 0, "", "");
}

void loop() {
  if (!wifi_prov::connected()) return;

  const uint32_t nowMs = millis();
  discoverBroker(nowMs);

  if (mqtt_cfg::takeDirty()) {
    gMqtt.disconnect();
  }

  if (gMqtt.connected()) {
    gMqtt.loop();
    pumpIntents();
    pumpPendingCmds();  // #165: publish UI-queued participation/fan commands (loop task owns gMqtt)
    // #117: batch row updates into the model at 1 Hz max.
    static uint32_t sLastRowsMs = 0;
    if (gRowsDirty && nowMs - sLastRowsMs >= 1000) {
      sLastRowsMs = nowMs;
      gRowsDirty = false;
      publishRowsToModel();
    }
    // #111: live OTA client status, ~1 Hz, diff-suppressed. NOT retained
    // (a stale "downloading" after reboot would mislead; the cache reset
    // on connect republishes the current state instead).
    static uint32_t sLastOtaPubMs = 0;
    if (nowMs - sLastOtaPubMs >= 1000) {
      sLastOtaPubMs = nowMs;
      const ota::Status os = ota::status();
      const std::string j = hm::otaStateJson(ota::toString(os.state),
                                             os.progressPct, SLYTHERM_FW_VERSION,
                                             os.available, os.error);
      if (strncmp(gOtaStateCache, j.c_str(), sizeof(gOtaStateCache) - 1) != 0) {
        strlcpy(gOtaStateCache, j.c_str(), sizeof(gOtaStateCache));
        gMqtt.publish(gOtaStateTopic, j.c_str());
      }
    }
  } else {
    tryConnect(nowMs);
  }
  serviceBrokerLadder(nowMs);  // #190: probe-based failback to the primary
}

bool connected() { return gMqtt.connected(); }
bool controllerOnline() { return gControllerOnline; }

void toggleSensorParticipation(const char* displayName) {
  // #119/#155: the shared UI hands us the DISPLAY name; map back to the roster
  // id. OPTIMISTIC FLIP: turn the button visually to the new state IMMEDIATELY
  // (even if MQTT is down), THEN start transmitting the intent. A future echo
  // reinforces (never reverts — see the stale-ignore reconcile in onMessage).
  // Un-confirmed intents are re-sent on reconnect so a press on the flaky camera
  // link isn't silently lost.
  if (displayName == nullptr) return;
  // #165: runs on the UI/LVGL task. It must NOT touch PubSubClient (owned by the
  // loop task) — flip optimistically and flag needsPublish; the loop task sends.
  RL();
  for (uint8_t i = 0; i < gRowCount; ++i) {
    if (strncmp(gRows[i].name, displayName, sizeof(gRows[i].name)) != 0) continue;
    const bool want = !gRows[i].participating;
    gRows[i].participating = want;   // visual flip now
    gRows[i].pendingPart = true;     // awaiting the Controller's confirming echo
    gRows[i].pendingWant = want;
    gRows[i].needsPublish = true;    // loop task publishes the cmd
    gRowsDirty = true;
    Serial.printf("[link] participation %s -> %s (queued)\n", gRows[i].id, want ? "ON" : "OFF");
    break;
  }
  RU();
}
uint32_t attempts() { return gAttempts; }

// #128: fan getters read the cached retained state; setters FORWARD to the
// Controller over the fan cmd topics (the Remote has no local authority). A
// lost publish self-corrects — the sheet re-seeds from the retained state on
// the next open.
uint8_t fanMode() { return gFanMode; }
uint32_t fanCircMin() { return gFanCircMin; }
uint8_t fanCircPct() { return gFanCircPct; }
// #165: UI-task setters record the wanted command; the loop task publishes it in
// pumpPendingCmds() (never PubSubClient from the UI task). A lost publish still
// self-corrects — the sheet re-seeds from the retained state on the next open.
void setFanMode(uint8_t mode) {
  if (mode > 2) return;
  RL(); gPendingFanMode = true; gPendingFanModeVal = mode; RU();
}
void setFanCirculate(uint32_t minPerHour, uint8_t pct) {
  RL(); gPendingFanCirc = true; gPendingFanCircMin = minPerHour; gPendingFanCircPct = pct; RU();
}
// #183: same contract as the fan setters — record the wanted state, the loop
// task publishes it; the Mode sheet re-seeds from the retained echo on open.
bool smartRecovery() { return gSmartRec; }
void setSmartRecovery(bool on) {
  RL(); gPendingSmartRec = true; gPendingSmartRecVal = on; RU();
}

}  // namespace remote_mqtt
