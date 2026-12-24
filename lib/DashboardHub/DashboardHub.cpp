// DashboardHub.cpp — see DashboardHub.h.
#include "DashboardHub.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "RemoteLink.h"
#include "RoomsView.h"
#include "SensorRoster.h"

namespace dashboard_hub {

namespace hm = dettson::hamqtt;
namespace tm = thermostat_mirror;
namespace ui = dettson::ui;
using dettson::Occupancy;
using dettson::SensorStatus;

namespace {

void copyStr(char* dst, size_t n, const char* src) {
  if (n == 0) return;
  size_t i = 0;
  if (src) for (; src[i] && i + 1 < n; ++i) dst[i] = src[i];
  dst[i] = '\0';
}

const char* tierName(dettson::SourceTier t) {
  switch (t) {
    case dettson::SourceTier::kFusedRemotes: return "fused_remotes";
    case dettson::SourceTier::kSingleRemote: return "single_remote";
    case dettson::SourceTier::kLocalDegraded: return "local_degraded";
    default: return "none";
  }
}

hm::Mode toHmMode(tm::Mode m) {
  switch (m) {
    case tm::Mode::kHeat: return hm::Mode::kHeat;
    case tm::Mode::kCool: return hm::Mode::kCool;
    case tm::Mode::kHeatCool: return hm::Mode::kHeatCool;
    default: return hm::Mode::kOff;   // off, and modes the panels cannot name
  }
}

tm::Mode toMirrorMode(hm::Mode m) {
  switch (m) {
    case hm::Mode::kHeat: return tm::Mode::kHeat;
    case hm::Mode::kCool: return tm::Mode::kCool;
    case hm::Mode::kHeatCool: return tm::Mode::kHeatCool;
    default: return tm::Mode::kOff;
  }
}

ui::UserMode toUiMode(tm::Mode m) {
  switch (m) {
    case tm::Mode::kHeat: return ui::UserMode::kHeat;
    case tm::Mode::kCool: return ui::UserMode::kCool;
    case tm::Mode::kHeatCool: return ui::UserMode::kAuto;
    default: return ui::UserMode::kOff;
  }
}

// What the thermostat is doing. A thermostat that does not report an action
// reads as idle; the panel never guesses one from temperatures.
const char* actionWire(const tm::View& v) {
  if (v.mode == tm::Mode::kOff) return "off";
  switch (v.action) {
    case tm::Action::kHeating: return "heating";
    case tm::Action::kCooling: return "cooling";
    case tm::Action::kFan: return "fan";
    case tm::Action::kOff: return "off";
    default: return "idle";
  }
}

ui::HvacAction toUiAction(const tm::View& v) {
  if (v.mode == tm::Mode::kOff) return ui::HvacAction::kIdle;
  switch (v.action) {
    case tm::Action::kHeating: return ui::HvacAction::kHeating;
    case tm::Action::kCooling: return ui::HvacAction::kCooling;
    case tm::Action::kFan: return ui::HvacAction::kFanOnly;
    default: return ui::HvacAction::kIdle;
  }
}

remote_link::ThermLink toWireLink(tm::Link l) {
  switch (l) {
    case tm::Link::kOk: return remote_link::ThermLink::kOk;
    case tm::Link::kHaDown: return remote_link::ThermLink::kHaDown;
    case tm::Link::kThermDown: return remote_link::ThermLink::kThermDown;
    default: return remote_link::ThermLink::kNone;
  }
}

ui::DisplayState::ThermLink toUiLink(tm::Link l) {
  using L = ui::DisplayState::ThermLink;
  switch (l) {
    case tm::Link::kOk: return L::kOk;
    case tm::Link::kHaDown: return L::kHaDown;
    case tm::Link::kThermDown: return L::kThermDown;
    default: return L::kNone;
  }
}

// The thermostat's report age is shown in minutes; quantising it here keeps
// the retained echo from being republished every second.
uint32_t quantAge(uint32_t ageS) {
  return ageS == tm::kAgeUnknown ? ageS : (ageS / 60u) * 60u;
}

// Splits "<prefix><id><suffix-starting-with-slash>" into id and leaf.
bool splitIdLeaf(const char* topic, const char* prefix, char* id, size_t idLen, const char** leaf) {
  const size_t pl = strlen(prefix);
  if (strncmp(topic, prefix, pl) != 0) return false;
  const char* p = topic + pl;
  const char* slash = strchr(p, '/');
  if (slash == nullptr) return false;
  const size_t n = static_cast<size_t>(slash - p);
  if (n == 0 || n >= idLen) return false;
  memcpy(id, p, n);
  id[n] = '\0';
  *leaf = slash;
  return true;
}

}  // namespace

Hub::Hub(const Config& cfg) : cfg_(cfg), mirror_(cfg.mirror) {
  // Nothing is controlled from this number, so it follows the rooms at once.
  fusion_.setSnapOnSetChange(true);
}

void Hub::setIdentity(const std::string& cid, const std::string& version) {
  cid_ = cid;
  version_ = version;
}

const std::vector<std::string>& Hub::subscriptions() {
  static const std::vector<std::string> subs = {
      hm::topic::kBridgeState,
      hm::topic::kConfigSensors,
      "slytherm/sensors/+/state",
      "slytherm/sensors/+/presence",
      "slytherm/cmd/sensor/+/participating",
      "slytherm/cmd/sensor/+/offset",
      "slytherm/remote/+/intent",
  };
  return subs;
}

size_t Hub::roomCount() const {
  size_t n = 0;
  for (size_t i = 1; i < kSlots; ++i) if (slots_[i].used && slots_[i].inRoster) ++n;
  return n;
}

// ------------------------------------------------------------ sensor table

uint8_t Hub::findSlot(const char* name) const {
  if (name == nullptr || !name[0]) return 0xFF;
  if (localFed_ && strcmp(name, hm::kLocalSensorId) == 0) return 0;
  return slyroster::findSlot(slots_, 1, kSlots, name, kNameLen);
}

uint8_t Hub::findOrAddSlot(const char* id) {
  for (size_t i = 1; i < kSlots; ++i)
    if (slots_[i].used && strncmp(slots_[i].name, id, kNameLen) == 0) return static_cast<uint8_t>(i);
  for (size_t i = 1; i < kSlots; ++i)
    if (!slots_[i].used) {
      slots_[i] = Slot{};
      slots_[i].used = true;
      copyStr(slots_[i].name, kNameLen, id);
      return static_cast<uint8_t>(i);
    }
  return 0;
}

void Hub::applyRosterToFusion() {
  for (size_t i = 1; i < kSlots; ++i) {
    if (!slots_[i].used) continue;
    const uint8_t id = static_cast<uint8_t>(i);
    fusion_.registerSensor(id);   // a duplicate returns false, harmless
    fusion_.setParticipating(id, dettson::fusionParticipates(slots_[i].inRoster,
                                                             slots_[i].participating));
    if (slots_[i].hasMaxAge) fusion_.setSensorMaxAgeS(id, slots_[i].maxAgeS);
    fusion_.setSensorOffsetC(id, slots_[i].offsetC);
  }
}

void Hub::setParticipation(uint8_t idx, bool on) {
  if (idx == 0 || idx >= kSlots || !slots_[idx].used) return;
  if (participation_.set(slots_[idx].name, on)) partDirty_ = true;
  slots_[idx].participating = on;
  applyRosterToFusion();
  partEchoDirty_ = true;   // re-echo even an unchanged value: the retained copy may be lost
}

void Hub::toggleParticipation(const char* name, Clock /*now*/) {
  const uint8_t idx = findSlot(name);
  if (idx == 0 || idx == 0xFF) return;
  setParticipation(idx, !slots_[idx].participating);
}

void Hub::feedLocal(float tempC, Clock now) {
  if (!localFed_) {
    localFed_ = true;
    slots_[0] = Slot{};
    slots_[0].used = true;
    copyStr(slots_[0].name, kNameLen, hm::kLocalSensorId);
    fusion_.registerSensor(0, /*isLocal=*/true);
  }
  fusion_.update(0, tempC, Occupancy::kUnknown, now.s);
}

bool Hub::remoteIntentIsDuplicate(const char* remoteId, uint32_t id) {
  for (auto& d : dedupe_) {
    if (d.used && strncmp(d.id, remoteId, sizeof(d.id)) == 0) {
      if (d.lastId != 0 && id <= d.lastId) return true;
      d.lastId = id;
      return false;
    }
  }
  for (auto& d : dedupe_) {
    if (!d.used) {
      d.used = true;
      copyStr(d.id, sizeof(d.id), remoteId);
      d.lastId = id;
      return false;
    }
  }
  return false;   // table full: act on it rather than drop it silently
}

// ------------------------------------------------------------------ inbound

void Hub::handleRoster(const char* json) {
  std::vector<hm::SensorRosterEntry> entries;
  if (!hm::parseSensorRosterJson(json, entries)) return;
  for (size_t i = 1; i < kSlots; ++i) slots_[i].inRoster = false;
  for (const auto& e : entries) {
    const uint8_t idx = findOrAddSlot(e.id.c_str());
    if (idx == 0) continue;   // table full
    Slot& s = slots_[idx];
    // Roster membership comes from Home Assistant; the include-in-fusion
    // choice and the calibration offset are the user's and survive a replay.
    dettson::applyRosterMember(s, e.id.c_str(), participation_);
    s.hasMaxAge = e.hasMaxAge;
    if (e.hasMaxAge) s.maxAgeS = e.maxAgeS;
    dettson::applyRosterOffset(s, e.id.c_str(), e.offsetC, calibration_);
    copyStr(s.disp, kNameLen, e.name.c_str());
  }
  applyRosterToFusion();
  discoveryDirty_ = true;
  partEchoDirty_ = true;
}

void Hub::handleSensor(const char* id, const char* leaf, const char* payload, Clock now) {
  const uint8_t idx = findSlot(id);
  if (idx == 0 || idx == 0xFF) return;
  if (strcmp(leaf, "/presence") == 0) {
    hm::PresenceReading pr;
    if (!hm::parsePresenceJson(payload, pr)) return;
    const bool occupied = pr.hasOccupied ? pr.occupied : false;
    uint32_t lastSeen = 0;
    bool hasSeen = false;
    if (pr.hasLastSeen) {
      if (now.epoch > 1600000000u && pr.lastSeen <= now.epoch) {
        const uint32_t age = now.epoch - pr.lastSeen;
        lastSeen = now.s > age ? now.s - age : 0;
        hasSeen = true;
      } else if (occupied) {   // no clock yet but occupied now: seen now
        lastSeen = now.s; hasSeen = true;
      }
    } else if (occupied) {
      lastSeen = now.s; hasSeen = true;
    }
    fusion_.updatePresence(idx, occupied, lastSeen, hasSeen, now.s);
    return;
  }
  if (strcmp(leaf, "/state") != 0) return;
  hm::SensorReading r;
  if (!hm::parseSensorJson(payload, r) || !r.hasTemp) return;
  if (!slots_[idx].inRoster) return;
  fusion_.update(idx, r.tempC,
                 !r.hasOcc ? Occupancy::kUnknown
                           : (r.occupied ? Occupancy::kOccupied : Occupancy::kVacant),
                 now.s);
  if (r.hasOcc) {
    slots_[idx].lastOcc = r.occupied;
    fusion_.updatePresence(idx, r.occupied, now.s, r.occupied, now.s);
  }
}

void Hub::handleSensorCmd(const char* id, const char* leaf, const char* payload) {
  const uint8_t idx = findSlot(id);
  if (idx == 0xFF) return;
  if (strcmp(leaf, "/participating") == 0) {
    const bool on = strcmp(payload, hm::payload::kOn) == 0;
    if (!on && strcmp(payload, hm::payload::kOff) != 0) return;
    setParticipation(idx, on);
    return;
  }
  if (strcmp(leaf, "/offset") != 0) return;
  const auto p = hm::parseSensorOffset(payload);
  if (!p.ok) return;
  slots_[idx].offsetC = p.value;
  fusion_.setSensorOffsetC(idx, p.value);
  if (calibration_.set(slots_[idx].name, p.value)) calDirty_ = true;
}

void Hub::requestSetpoints(float heatC, float coolC, Clock now) {
  const tm::View v = mirror_.view(mnow(now));
  if (!v.single) { mirror_.requestRange(heatC, coolC, mnow(now)); return; }
  // One target: the side that matches the mode is the one the person moved.
  mirror_.requestTarget(v.mode == tm::Mode::kCool ? coolC : heatC, mnow(now));
}

void Hub::requestMode(hm::Mode m, Clock now) { mirror_.requestMode(toMirrorMode(m), mnow(now)); }

void Hub::handleRemoteIntent(const char* remoteId, const char* payload, Clock now) {
  hm::RemoteIntent ri;
  if (!hm::parseRemoteIntentJson(payload, ri)) return;
  // Answer every intent with an echo, changed or not, and a re-sent one too:
  // a Remote keeps re-sending until it hears one. It also ignores echoes for
  // 2 s after its own tap, so say it once more after that window.
  lastEcho_.clear();
  echoAgain_ = true;
  echoAgainAtMs_ = now.ms + 2500u;
  if (remoteIntentIsDuplicate(remoteId, ri.id)) return;
  switch (ri.type) {
    case hm::RemoteIntentType::kTarget: mirror_.requestTarget(ri.targetC, mnow(now)); break;
    case hm::RemoteIntentType::kSetpoints: requestSetpoints(ri.heatC, ri.coolC, now); break;
    case hm::RemoteIntentType::kMode: requestMode(ri.mode, now); break;
    default: break;   // presets, holds, vacation: not this thermostat's to give (#234)
  }
}

bool Hub::onMessage(const char* topic, const char* payload, Clock now) {
  if (topic == nullptr || payload == nullptr) return false;
  if (strcmp(topic, hm::topic::kBridgeState) == 0) {
    tm::BridgeState s;
    if (tm::parseBridgeStateJson(payload, s)) mirror_.onBridgeState(s, mnow(now));
    return true;
  }
  if (strcmp(topic, hm::topic::kConfigSensors) == 0) { handleRoster(payload); return true; }
  char id[kNameLen];
  const char* leaf = nullptr;
  if (splitIdLeaf(topic, "slytherm/sensors/", id, sizeof(id), &leaf)) {
    handleSensor(id, leaf, payload, now);
    return true;
  }
  if (splitIdLeaf(topic, "slytherm/cmd/sensor/", id, sizeof(id), &leaf)) {
    handleSensorCmd(id, leaf, payload);
    return true;
  }
  if (splitIdLeaf(topic, hm::topic::kRemoteIntentTopicPrefix, id, sizeof(id), &leaf)) {
    if (strcmp(leaf, hm::topic::kRemoteIntentTopicSuffix) != 0) return false;
    handleRemoteIntent(id, payload, now);
    return true;
  }
  return false;
}

bool Hub::onPanelIntent(const ui::UiIntent& it, Clock now) {
  switch (it.type) {
    case ui::IntentType::kSetTarget:
      mirror_.requestTarget(it.targetC, mnow(now));
      return true;
    case ui::IntentType::kSetSetpoints:
      requestSetpoints(it.heatC, it.coolC, now);
      return true;
    case ui::IntentType::kSetMode: {
      hm::Mode m = hm::Mode::kOff;
      if (it.mode == ui::UserMode::kHeat) m = hm::Mode::kHeat;
      else if (it.mode == ui::UserMode::kCool) m = hm::Mode::kCool;
      else if (it.mode == ui::UserMode::kAuto) m = hm::Mode::kHeatCool;
      else if (it.mode != ui::UserMode::kOff) return true;   // emergency heat: not offered
      requestMode(m, now);
      return true;
    }
    case ui::IntentType::kOtaCheck:
    case ui::IntentType::kOtaApply:
      return false;
    default:
      return true;   // presets, holds, vacation, alarm ack: nothing to do here
  }
}

// ----------------------------------------------------------------- outbound

void Hub::pub(const std::string& topic, const std::string& payload, bool retain) {
  if (out_.size() >= 256) out_.pop_front();   // bounded: never grows while offline
  out_.push_back(OutMsg{topic, payload, retain});
}

bool Hub::popOut(OutMsg& out) {
  if (out_.empty()) return false;
  out = out_.front();
  out_.pop_front();
  return true;
}

void Hub::pubOnChange(std::string& last, const char* topic, const std::string& payload,
                      bool retain, bool force) {
  if (!force && payload == last) return;
  last = payload;
  pub(topic, payload, retain);
}

void Hub::publishDiscovery() {
  pub(hm::discoveryTopic("sensor", "house_temp"), hm::houseTempDiscoveryJson(), true);
  pub(hm::discoveryTopic("sensor", "rooms_spread"), hm::roomsSpreadDiscoveryJson(), true);
  pub(hm::discoveryTopic("sensor", "rooms_coldest"), hm::roomsColdestDiscoveryJson(), true);
  pub(hm::discoveryTopic("sensor", "rooms_warmest"), hm::roomsWarmestDiscoveryJson(), true);
  pub(hm::discoveryTopic("sensor", "therm_link"), hm::thermLinkDiscoveryJson(), true);
  for (size_t i = 1; i < kSlots; ++i) {
    if (!slots_[i].used || !slots_[i].inRoster) continue;
    const std::string id(slots_[i].name);
    pub(hm::discoveryTopic("sensor", "sensor_" + id + "_age"), hm::sensorAgeDiscoveryJson(id), true);
    pub(hm::discoveryTopic("binary_sensor", "sensor_" + id + "_participating"),
        hm::sensorParticipatingDiscoveryJson(id), true);
    pub(hm::discoveryTopic("number", "sensor_" + id + "_offset"),
        hm::sensorOffsetDiscoveryJson(id), true);
  }
}

void Hub::onConnect(Clock now) {
  connected_ = true;
  out_.clear();   // anything queued while offline is stale
  pub(hm::topic::kAvailability, "online", true);
  pub(hm::topic::kControllerStatus, hm::controllerStatusJson(cid_, true, version_), true);
  // The cutover (#234): this board is no longer a thermostat, so its old
  // climate entity and furnace sensors leave Home Assistant.
  for (const std::string& t : hm::dashboardRetiredDiscoveryTopics()) pub(t, "", true);
  publishDiscovery();
  discoveryDirty_ = false;
  lastEcho_.clear(); lastFusion_.clear(); lastRooms_.clear(); lastLink_.clear(); lastOutdoor_.clear();
  publishState(now, /*force=*/true);
  lastHeartbeatS_ = now.s;
}

uint8_t Hub::activeAlarms(Clock now, const char** a1, const char** a2,
                          uint16_t* c1, uint16_t* c2) const {
  const char* text[2] = {"", ""};
  uint16_t code[2] = {0, 0};
  uint8_t n = 0;
  const tm::Link l = mirror_.link(mnow(now));
  if (l == tm::Link::kHaDown) { text[n] = "Home Assistant not responding"; code[n++] = kAlarmHaDown; }
  else if (l == tm::Link::kThermDown) { text[n] = "Thermostat unavailable in Home Assistant"; code[n++] = kAlarmThermDown; }
  else if (l == tm::Link::kNeverSeen && bootSet_ && now.s - bootS_ >= cfg_.noBridgeAfterS) {
    text[n] = "Thermostat bridge not set up"; code[n++] = kAlarmNoBridge;
  }
  if (a1) *a1 = text[0];
  if (a2) *a2 = text[1];
  if (c1) *c1 = code[0];
  if (c2) *c2 = code[1];
  return n;
}

std::string Hub::fusionJson() const {
  std::string parts;
  bool occupied = false;
  for (size_t i = 1; i < kSlots; ++i) {
    if (!slots_[i].used || !slots_[i].inRoster || !slots_[i].participating) continue;
    if (slots_[i].lastOcc) occupied = true;
    if (!parts.empty()) parts += ",";
    parts += "\"" + std::string(slots_[i].name) + "\"";
  }
  const uint8_t dom = fusion_.dominantParticipant();
  const char* domId = (dom < kSlots && slots_[dom].used) ? slots_[dom].name : "";
  char head[64];
  snprintf(head, sizeof(head), "{\"temp\":%.2f,\"tier\":\"%s\",\"participants\":[",
           static_cast<double>(fused_.value), tierName(fused_.tier));
  return std::string(head) + parts + "],\"occupied\":" + (occupied ? "true" : "false") +
         ",\"dominant\":\"" + domId + "\"}";
}

// A room counts when it has a current, plausible reading. A room far from the
// others is still a reading — on the Rooms screen it is the one that matters —
// so the fusion's outlier flag does not hide it.
//
// Age and range are judged here and not from the fusion's fault flags: the
// fusion raises no flags at all for a room the user has switched out of the
// house temperature, and such a room is still shown.
bool Hub::fresh(size_t slot, const SensorStatus& st) const {
  if (!st.hasTemp || st.ageS == UINT32_MAX) return false;
  uint32_t maxAge = slots_[slot].hasMaxAge ? slots_[slot].maxAgeS : dettson::kSensorMaxAgeS;
  if (maxAge < 180) maxAge = 180;
  if (maxAge > 900) maxAge = 900;
  if (st.ageS > maxAge) return false;
  if (!(st.tempC >= dettson::kSensorRangeMinC && st.tempC <= dettson::kSensorRangeMaxC)) return false;
  return (st.faults & (dettson::kAlarmRange | dettson::kAlarmStuck)) == 0;
}

// The target in this payload is the one the thermostat has confirmed, never a
// request still on its way: Home Assistant records this topic.
std::string Hub::roomsJson(Clock now) const {
  rooms_view::Room rooms[kSlots];
  size_t n = 0;
  for (size_t i = 1; i < kSlots; ++i) {
    if (!slots_[i].used || !slots_[i].inRoster) continue;
    const SensorStatus st = fusion_.status(static_cast<uint8_t>(i), now.s);
    rooms[n].name = slots_[i].name;
    rooms[n].tempC = st.tempC;
    rooms[n].fresh = fresh(i, st);
    ++n;
  }
  bool hasTarget = false;
  float target = 0.0f;
  if (mirror_.everSeen()) {
    const tm::BridgeState& st = mirror_.last();
    if (st.ok && st.mode != tm::Mode::kOff) {
      if (st.hasTarget) { hasTarget = true; target = st.targetC; }
      else if (st.hasRange) {
        hasTarget = true;
        target = rooms_view::pickTarget(st.lowC, st.highC, fused_.value, fused_.valid);
      }
    }
  }
  return rooms_view::stateJson(rooms, n, hasTarget, target);
}

std::string Hub::echoJson(Clock now) const {
  const tm::View v = mirror_.view(mnow(now));
  const tm::LegacySetpoints sp = tm::legacySetpoints(v, cfg_.minSetpointDeltaC);
  const char* a1 = ""; const char* a2 = "";
  const uint8_t alarmN = activeAlarms(now, &a1, &a2, nullptr, nullptr);
  const std::string base = hm::remoteStateJson(
      sp.heatC, sp.coolC, toHmMode(v.mode), /*emHeat=*/false, dettson::HoldType::kNone, 0,
      "none", fused_.value, fused_.valid, actionWire(v), "idle", alarmN, a1, a2);
  remote_link::DashExtras d;
  d.single = v.single;
  d.hasTarget = v.hasTarget;
  d.pending = v.pending;
  d.link = toWireLink(v.link);
  d.thermAgeS = quantAge(v.thermAgeS);
  d.modesMask = v.modesMask;   // same bit layout as the wire (off, heat, cool, heat_cool)
  d.minC = v.minC;
  d.maxC = v.maxC;
  d.note = v.note;
  const tm::BridgeState& st = mirror_.last();
  if (mirror_.everSeen()) {
    d.heatSource = st.heatSource;
    d.tariff = st.tariff;
    d.hasPrice = st.hasPrice;
    d.price = st.price;
  }
  return remote_link::withDashExtras(base, d);
}

void Hub::publishState(Clock now, bool force) {
  const tm::View v = mirror_.view(mnow(now));
  pubOnChange(lastEcho_, hm::topic::kRemoteState, echoJson(now), /*retain=*/true, force);
  pubOnChange(lastFusion_, hm::topic::kStateFusion, fusionJson(), false, force);
  pubOnChange(lastRooms_, hm::topic::kStateRooms, roomsJson(now), true, force);
  pubOnChange(lastLink_, hm::topic::kStateThermLink, tm::toString(v.link), true, force);
  if (mirror_.everSeen() && mirror_.last().hasOutdoor) {
    char b[16];
    snprintf(b, sizeof(b), "%.1f", static_cast<double>(mirror_.last().outdoorC));
    pubOnChange(lastOutdoor_, hm::topic::kStateOutdoorTemp, b, false, force);
  }
  if (force) {
    for (size_t i = 0; i < kSlots; ++i) {
      if (!slots_[i].used) continue;
      const SensorStatus st = fusion_.status(static_cast<uint8_t>(i), now.s);
      const std::string id(slots_[i].name);
      char b[16];
      snprintf(b, sizeof(b), "%lu", static_cast<unsigned long>(st.ageS == UINT32_MAX ? 0 : st.ageS));
      pub(hm::sensorAgeStateTopic(id), b, false);
      snprintf(b, sizeof(b), "%.1f", static_cast<double>(st.offsetC));
      pub(hm::sensorOffsetStateTopic(id), b, false);
    }
  }
  if (force || partEchoDirty_) {
    partEchoDirty_ = false;
    for (size_t i = 1; i < kSlots; ++i) {
      if (!slots_[i].used) continue;
      pub(hm::sensorParticipatingStateTopic(std::string(slots_[i].name)),
          slots_[i].participating ? hm::payload::kOn : hm::payload::kOff, true);
    }
  }
}

void Hub::tick(Clock now) {
  if (!bootSet_) { bootSet_ = true; bootS_ = now.s; }
  fused_ = fusion_.fusedTemp(now.s);
  mirror_.tick(mnow(now));
  std::string cmd;
  while (mirror_.pollCommand(mnow(now), cmd)) {
    if (connected_) pub(hm::topic::kBridgeCmd, cmd, false);
  }
  if (!connected_) return;
  if (discoveryDirty_) { discoveryDirty_ = false; publishDiscovery(); }
  if (echoAgain_ && static_cast<int32_t>(now.ms - echoAgainAtMs_) >= 0) {
    echoAgain_ = false;
    lastEcho_.clear();
  }
  const bool beat = now.s - lastHeartbeatS_ >= cfg_.heartbeatS;
  if (beat) {
    lastHeartbeatS_ = now.s;
    // Said again on every heartbeat: a last-will from an older session of this
    // board can land after our "online" and would otherwise stick (seen on the
    // wall 2026-12-24; the CT-485 Controller learned the same in #190).
    pub(hm::topic::kAvailability, "online", true);
  }
  publishState(now, beat);
}

// ------------------------------------------------------------- panel model

void Hub::fillModel(ui::UiModel& m, Clock now) {
  const tm::View v = mirror_.view(mnow(now));
  const tm::LegacySetpoints sp = tm::legacySetpoints(v, cfg_.minSetpointDeltaC);

  m.setHasBus(false);
  m.setFusedTemp(fused_.value, fused_.valid);
  m.setDegradedMode(fused_.degraded);
  m.setSetpoints(sp.heatC, sp.coolC);     // also snaps back a refused tap
  m.setUserMode(toUiMode(v.mode));
  m.setHvacAction(toUiAction(v));
  m.setActiveEquipment(ui::kEquipNone);

  ui::DisplayState::ThermostatView t;
  t.backed = true;
  t.single = v.single;
  t.hasTarget = v.hasTarget;
  t.pending = v.pending;
  t.link = toUiLink(v.link);
  t.ageS = v.thermAgeS;
  t.modesMask = v.modesMask;
  t.minC = v.minC;
  t.maxC = v.maxC;
  copyStr(t.note, sizeof(t.note), v.note);
  if (mirror_.everSeen()) {
    const tm::BridgeState& st = mirror_.last();
    copyStr(t.heatSource, sizeof(t.heatSource), st.heatSource);
    copyStr(t.tariff, sizeof(t.tariff), st.tariff);
    t.hasPrice = st.hasPrice;
    t.price = st.price;
    m.setOutdoor(st.outdoorC, st.hasOutdoor,
                 st.hasOutdoor ? ui::OutdoorSource::kHaWeather : ui::OutdoorSource::kNone);
  }
  m.setThermostat(t);

  ui::SensorRow rows[ui::kMaxSensorRows];
  uint8_t rn = 0;
  const uint8_t dom = fusion_.dominantParticipant();
  for (size_t i = 0; i < kSlots && rn < ui::kMaxSensorRows; ++i) {
    if (!slots_[i].used) continue;
    const SensorStatus st = fusion_.status(static_cast<uint8_t>(i), now.s);
    if (i == 0 && !st.hasTemp) continue;   // an unwired on-board sensor is not a row
    ui::SensorRow& r = rows[rn++];
    copyStr(r.name, sizeof(r.name), slots_[i].disp[0] ? slots_[i].disp : slots_[i].name);
    r.tempC = st.tempC;
    r.occupied = st.occupied;
    r.ageS = st.ageS == UINT32_MAX ? 0 : st.ageS;
    r.participating = i == 0 ? false
        : dettson::fusionParticipates(slots_[i].inRoster, slots_[i].participating);
    r.healthy = fresh(i, st);
    r.dominant = static_cast<uint8_t>(i) == dom;
    r.lastOccAgeS = st.lastOccAgeS;
    if (i == 0) { r.emergency = true; r.emergencyActive = fused_.degraded; }
  }
  m.setSensorRows(rows, rn);

  const dettson::PresenceState pres = fusion_.presence(now.s);
  char room[kNameLen] = "";
  const uint8_t which = dom != 0xFF ? dom : pres.dominantId;
  if (pres.present && which != 0xFF && which < kSlots && slots_[which].used) {
    copyStr(room, sizeof(room), slots_[which].disp[0] ? slots_[which].disp : slots_[which].name);
  }
  m.setPresence(pres.anyReporting, pres.present, pres.anyReporting, room, pres.lastSeenAgeS);

  // Alarms: rebuilt only when the set changes, so an unchanged alarm does not
  // repaint every second.
  const char* a1 = ""; const char* a2 = "";
  uint16_t c1 = 0, c2 = 0;
  const uint8_t n = activeAlarms(now, &a1, &a2, &c1, &c2);
  const ui::DisplayState& s = m.state();
  const bool same = s.alarmCount == n && (n < 1 || s.alarms[0].code == c1) &&
                    (n < 2 || s.alarms[1].code == c2);
  if (!same) {
    m.clearAlarms();
    if (n > 0) m.pushAlarm(a1, c1);
    if (n > 1) m.pushAlarm(a2, c2);
  }
}

}  // namespace dashboard_hub
