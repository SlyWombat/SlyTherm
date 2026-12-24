// HaMqtt.cpp — see HaMqtt.h. Pure C++17, no Arduino.
#include "HaMqtt.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

namespace dettson {
namespace hamqtt {

// ---------- Topic helpers ----------

std::string sensorStateTopic(const std::string& sensorId) {
  return SLYTHERM_TOPIC_PREFIX "sensors/" + sensorId + "/state";
}

std::string sensorAgeStateTopic(const std::string& sensorId) {
  return SLYTHERM_TOPIC_PREFIX "state/sensor/" + sensorId + "/age";
}

std::string sensorParticipatingStateTopic(const std::string& sensorId) {
  return SLYTHERM_TOPIC_PREFIX "state/sensor/" + sensorId + "/participating";
}

std::string sensorOffsetCommandTopic(const std::string& sensorId) {
  return SLYTHERM_TOPIC_PREFIX "cmd/sensor/" + sensorId + "/offset";
}

std::string sensorOffsetStateTopic(const std::string& sensorId) {
  return SLYTHERM_TOPIC_PREFIX "state/sensor/" + sensorId + "/offset";
}

std::string discoveryTopic(const char* component, const std::string& objectId) {
  return std::string(topic::kDiscoveryPrefix) + "/" + component + "/slytherm/" +
         objectId + "/config";
}

// ---------- Enum strings ----------

const char* toString(Mode m) {
  switch (m) {
    case Mode::kOff: return "off";
    case Mode::kHeat: return "heat";
    case Mode::kCool: return "cool";
    case Mode::kHeatCool: return "heat_cool";
  }
  return "off";
}

const char* toString(FanMode f) {
  switch (f) {
    case FanMode::kAuto: return "auto";
    case FanMode::kOn: return "on";
    case FanMode::kCirculate: return "circulate";
  }
  return "auto";
}

const char* toString(LockState s) {
  switch (s) {
    case LockState::kUnlocked: return "unlocked";
    case LockState::kUserLocked: return "user_locked";
    case LockState::kInstallerLocked: return "installer_locked";
  }
  return "unlocked";
}

const char* toString(LockLevel l) {
  switch (l) {
    case LockLevel::kSettingsOnly: return "settings";
    case LockLevel::kSettingsAndSetpoints: return "settings_setpoints";
  }
  return "settings";
}

const char* toString(HoldType t) {
  switch (t) {
    case HoldType::kNone: return "none";
    case HoldType::kUntilNextPreset: return "until_next_preset";
    case HoldType::kTwoHours: return "two_hours";
    case HoldType::kFourHours: return "four_hours";
    case HoldType::kIndefinite: return "indefinite";
  }
  return "none";
}

// ---------- Inbound parsers ----------

Parsed<float> parseSetpoint(const char* payloadStr, float minC, float maxC) {
  Parsed<float> r;
  if (payloadStr == nullptr || *payloadStr == '\0') return r;
  char* end = nullptr;
  float v = std::strtof(payloadStr, &end);  // skips leading whitespace itself
  if (end == payloadStr) return r;          // no digits consumed
  while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
  if (*end != '\0') return r;               // trailing junk
  if (!std::isfinite(v)) return r;          // strtof accepts "nan"/"inf" text
  if (v < minC || v > maxC) return r;
  r.ok = true;
  r.value = v;
  return r;
}

Parsed<float> parseSensorOffset(const char* payloadStr) {
  return parseSetpoint(payloadStr, -kSensorOffsetMaxC, kSensorOffsetMaxC);
}

Parsed<Mode> parseMode(const char* payloadStr) {
  Parsed<Mode> r;
  if (payloadStr == nullptr) return r;
  if (std::strcmp(payloadStr, "off") == 0) { r.ok = true; r.value = Mode::kOff; }
  else if (std::strcmp(payloadStr, "heat") == 0) { r.ok = true; r.value = Mode::kHeat; }
  else if (std::strcmp(payloadStr, "cool") == 0) { r.ok = true; r.value = Mode::kCool; }
  else if (std::strcmp(payloadStr, "heat_cool") == 0) { r.ok = true; r.value = Mode::kHeatCool; }
  return r;
}

Parsed<FanMode> parseFanMode(const char* payloadStr) {
  Parsed<FanMode> r;
  if (payloadStr == nullptr) return r;
  if (std::strcmp(payloadStr, "auto") == 0) { r.ok = true; r.value = FanMode::kAuto; }
  else if (std::strcmp(payloadStr, "on") == 0) { r.ok = true; r.value = FanMode::kOn; }
  else if (std::strcmp(payloadStr, "circulate") == 0) { r.ok = true; r.value = FanMode::kCirculate; }
  return r;
}

Parsed<HoldCommand> parseHoldCommand(const char* payloadStr) {
  Parsed<HoldCommand> r;
  if (payloadStr == nullptr) return r;
  if (std::strcmp(payloadStr, "clear") == 0) {
    r.ok = true;
    r.value.clear = true;
  } else if (std::strcmp(payloadStr, "until_next_preset") == 0) {
    r.ok = true;
    r.value.type = HoldType::kUntilNextPreset;
  } else if (std::strcmp(payloadStr, "two_hours") == 0) {
    r.ok = true;
    r.value.type = HoldType::kTwoHours;
  } else if (std::strcmp(payloadStr, "four_hours") == 0) {
    r.ok = true;
    r.value.type = HoldType::kFourHours;
  } else if (std::strcmp(payloadStr, "indefinite") == 0) {
    r.ok = true;
    r.value.type = HoldType::kIndefinite;
  }
  // "none" deliberately rejected: ending a hold is the explicit "clear"
  return r;
}

Parsed<bool> parseEmHeatCommand(const char* payloadStr) {
  Parsed<bool> r;
  if (payloadStr == nullptr) return r;
  if (std::strcmp(payloadStr, payload::kOn) == 0) { r.ok = true; r.value = true; }
  else if (std::strcmp(payloadStr, payload::kOff) == 0) { r.ok = true; r.value = false; }
  return r;
}

Parsed<bool> parseLockClearCommand(const char* payloadStr) {
  // Exact-match only (see header: retained-safe contract). Empty payload is
  // the glue's own retained-delete tombstone — must parse as "not a command".
  Parsed<bool> r;
  if (payloadStr == nullptr) return r;
  if (std::strcmp(payloadStr, kLockClearPayload) == 0) {
    r.ok = true;
    r.value = true;
  }
  return r;
}

// ---------- Sensor JSON scanner ----------

namespace {

const char* skipWs(const char* p) {
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
  return p;
}

// Returns a pointer to the first character of the value for "key": ..., or
// nullptr. Substring scan over quoted keys; see header for documented limits.
const char* findValue(const char* json, const char* key) {
  std::string pat = "\"";
  pat += key;
  pat += "\"";
  const char* p = std::strstr(json, pat.c_str());
  while (p != nullptr) {
    const char* q = skipWs(p + pat.size());
    if (*q == ':') return skipWs(q + 1);
    p = std::strstr(p + 1, pat.c_str());
  }
  return nullptr;
}

// Parses a bare JSON number token; the token must end at , } or end-of-input.
bool numberToken(const char* q, float& out) {
  char* end = nullptr;
  float v = std::strtof(q, &end);
  if (end == q || !std::isfinite(v)) return false;
  const char* t = skipWs(end);
  if (*t != ',' && *t != '}' && *t != '\0') return false;
  out = v;
  return true;
}

// Parses a non-negative integer token (issue #88 last_seen = unix seconds).
// strtoull keeps full precision (a float rounds ~1.7e9 to the nearest ~128 s).
// The token must end at , } or end-of-input; overflow clamps to UINT32_MAX.
bool uint32Token(const char* q, uint32_t& out) {
  char* end = nullptr;
  unsigned long long v = std::strtoull(q, &end, 10);
  if (end == q) return false;
  const char* t = skipWs(end);
  if (*t != ',' && *t != '}' && *t != '\0') return false;
  if (v > 0xFFFFFFFFULL) v = 0xFFFFFFFFULL;
  out = static_cast<uint32_t>(v);
  return true;
}

bool keywordToken(const char* q, const char* kw) {
  size_t n = std::strlen(kw);
  if (std::strncmp(q, kw, n) != 0) return false;
  char c = q[n];
  return !(std::isalnum(static_cast<unsigned char>(c)) || c == '_');
}

// Parses a JSON string token at q. Only \" \\ and \/ escapes are supported
// (preset names are plain identifiers-with-spaces); anything else — control
// chars, \uXXXX, unterminated — fails. Empty strings fail.
bool stringToken(const char* q, std::string& out) {
  if (*q != '"') return false;
  ++q;
  out.clear();
  while (*q != '\0' && *q != '"') {
    if (*q == '\\') {
      ++q;
      if (*q == '"' || *q == '\\' || *q == '/') out += *q++;
      else return false;
    } else if (static_cast<unsigned char>(*q) < 0x20) {
      return false;
    } else {
      out += *q++;
    }
  }
  return *q == '"' && !out.empty();
}

// p at '{': returns pointer to the matching '}' (string-aware), or nullptr.
const char* objEnd(const char* p) {
  int depth = 0;
  bool inStr = false, esc = false;
  for (; *p != '\0'; ++p) {
    if (inStr) {
      if (esc) esc = false;
      else if (*p == '\\') esc = true;
      else if (*p == '"') inStr = false;
    } else if (*p == '"') {
      inStr = true;
    } else if (*p == '{') {
      ++depth;
    } else if (*p == '}') {
      if (--depth == 0) return p;
    }
  }
  return nullptr;
}

}  // namespace

bool parseSensorJson(const char* json, SensorReading& out) {
  out = SensorReading{};
  if (json == nullptr) return false;
  if (*skipWs(json) != '{') return false;

  float v = 0.0f;
  const char* t = findValue(json, "temp");
  if (t != nullptr && numberToken(t, v)) {
    out.hasTemp = true;
    out.tempC = v;
  }
  const char* o = findValue(json, "occ");
  if (o != nullptr) {
    if (keywordToken(o, "true")) { out.hasOcc = true; out.occupied = true; }
    else if (keywordToken(o, "false")) { out.hasOcc = true; out.occupied = false; }
    // null / malformed -> absent
  }
  const char* b = findValue(json, "bat");
  if (b != nullptr && numberToken(b, v) && v >= 0.0f && v <= 100.0f) {
    out.hasBat = true;
    out.batteryPct = static_cast<uint8_t>(v + 0.5f);
  }
  const char* h = findValue(json, "hum");
  if (h != nullptr && numberToken(h, v) && v >= 0.0f && v <= 100.0f) {
    out.hasHum = true;
    out.humidityPct = v;
  }
  return out.hasTemp;  // a reading without a valid temp is unusable
}

bool parsePresenceJson(const char* json, PresenceReading& out) {
  out = PresenceReading{};
  if (json == nullptr) return false;
  if (*skipWs(json) != '{') return false;

  const char* o = findValue(json, "occupied");
  if (o != nullptr) {
    if (keywordToken(o, "true")) { out.hasOccupied = true; out.occupied = true; }
    else if (keywordToken(o, "false")) { out.hasOccupied = true; out.occupied = false; }
    // null / malformed -> absent
  }
  uint32_t ts = 0;
  const char* l = findValue(json, "last_seen");
  if (l != nullptr && uint32Token(l, ts) && ts > 0) {
    out.hasLastSeen = true;
    out.lastSeen = ts;
  }
  return out.hasOccupied || out.hasLastSeen;  // usable if it carries either field
}

bool parseNextTargetJson(const char* json, NextTarget& out) {
  out = NextTarget{};
  if (json == nullptr) return false;
  if (*skipWs(json) != '{') return false;

  float temp = 0.0f;
  const char* t = findValue(json, "temp");
  if (t == nullptr || !numberToken(t, temp) || temp < kClimateMinTempC ||
      temp > kClimateMaxTempC) {
    return false;
  }
  const char* m = findValue(json, "mode");
  std::string modeStr;
  if (m == nullptr || !stringToken(m, modeStr)) return false;
  Mode mode;
  if (modeStr == "heat") mode = Mode::kHeat;
  else if (modeStr == "cool") mode = Mode::kCool;
  else return false;

  float inS = 0.0f;
  const char* i = findValue(json, "in_s");
  if (i == nullptr || !numberToken(i, inS) || inS < 0.0f ||
      inS > static_cast<float>(kNextTargetMaxInS)) {
    return false;
  }

  out.tempC = temp;  // assign only after every gate passed
  out.mode = mode;
  out.inS = static_cast<uint32_t>(inS);
  return true;
}

bool parseEnergyPricesJson(const char* json, EnergyPrices& out) {
  out = EnergyPrices{};
  if (json == nullptr) return false;
  if (*skipWs(json) != '{') return false;

  float elec = 0.0f, gas = 0.0f;
  const char* e = findValue(json, "elecKwh");
  if (e == nullptr || !numberToken(e, elec) || elec <= 0.0f ||
      elec > kEnergyPriceMax) {
    return false;
  }
  const char* g = findValue(json, "gasM3");
  if (g == nullptr || !numberToken(g, gas) || gas <= 0.0f ||
      gas > kEnergyPriceMax) {
    return false;
  }

  out.elecPerKwh = elec;  // assign only after every gate passed
  out.gasPerM3 = gas;
  return true;
}

bool parseRemoteIntentJson(const char* json, RemoteIntent& out) {
  out = RemoteIntent{};
  if (json == nullptr) return false;
  if (*skipWs(json) != '{') return false;

  uint32_t id = 0;
  const char* idv = findValue(json, "id");
  // id must be a positive, monotonically increasing sequence number (never 0
  // — 0 is reserved as the Controller-side dedupe "unset" sentinel).
  if (idv == nullptr || !uint32Token(idv, id) || id == 0) return false;

  std::string typeStr;
  const char* tv = findValue(json, "type");
  if (tv == nullptr || !stringToken(tv, typeStr)) return false;

  RemoteIntent r;
  r.id = id;
  if (typeStr == "setpoints") {
    r.type = RemoteIntentType::kSetpoints;
    float h = 0.0f, c = 0.0f;
    const char* hv = findValue(json, "heatC");
    const char* cv = findValue(json, "coolC");
    if (hv == nullptr || !numberToken(hv, h) || h < kClimateMinTempC || h > kClimateMaxTempC) return false;
    if (cv == nullptr || !numberToken(cv, c) || c < kClimateMinTempC || c > kClimateMaxTempC) return false;
    r.heatC = h;
    r.coolC = c;
  } else if (typeStr == "target") {
    r.type = RemoteIntentType::kTarget;
    float t = 0.0f;
    const char* v = findValue(json, "targetC");
    if (v == nullptr || !numberToken(v, t) || t < kRemoteTargetMinC || t > kRemoteTargetMaxC) return false;
    r.targetC = t;
  } else if (typeStr == "mode") {
    r.type = RemoteIntentType::kMode;
    std::string m;
    const char* mv = findValue(json, "mode");
    if (mv == nullptr || !stringToken(mv, m)) return false;
    if (m == "off") r.mode = Mode::kOff;
    else if (m == "heat") r.mode = Mode::kHeat;
    else if (m == "cool") r.mode = Mode::kCool;
    else if (m == "heat_cool") r.mode = Mode::kHeatCool;
    else return false;
  } else if (typeStr == "preset") {
    r.type = RemoteIntentType::kPreset;
    std::string p;
    const char* pv = findValue(json, "preset");
    if (pv == nullptr || !stringToken(pv, p) || p.size() > kPresetNameMaxLen) return false;
    r.preset = p;
  } else if (typeStr == "hold") {
    r.type = RemoteIntentType::kHold;
    std::string h;
    const char* hv = findValue(json, "hold");
    if (hv == nullptr || !stringToken(hv, h)) return false;
    if (h == "until_next_preset") r.hold = HoldType::kUntilNextPreset;
    else if (h == "two_hours") r.hold = HoldType::kTwoHours;
    else if (h == "four_hours") r.hold = HoldType::kFourHours;
    else if (h == "indefinite") r.hold = HoldType::kIndefinite;
    else return false;
  } else if (typeStr == "clear_hold") {
    r.type = RemoteIntentType::kClearHold;
  } else if (typeStr == "vacation") {  // #118
    r.type = RemoteIntentType::kVacation;
    uint32_t sd = 0, ni = 0;
    const char* sv = findValue(json, "startDays");
    const char* nv = findValue(json, "nights");
    if (sv == nullptr || !uint32Token(sv, sd) || sd > 30) return false;
    if (nv == nullptr || !uint32Token(nv, ni) || ni < 1 || ni > 60) return false;
    float h = 0.0f, c = 0.0f;
    const char* hv = findValue(json, "heatC");
    const char* cv = findValue(json, "coolC");
    if (hv == nullptr || !numberToken(hv, h) || h < kClimateMinTempC || h > kClimateMaxTempC) return false;
    if (cv == nullptr || !numberToken(cv, c) || c < kClimateMinTempC || c > kClimateMaxTempC) return false;
    r.vacStartDays = static_cast<uint16_t>(sd);
    r.vacNights = static_cast<uint16_t>(ni);
    r.heatC = h;
    r.coolC = c;
  } else if (typeStr == "clear_vacation") {  // #118
    r.type = RemoteIntentType::kClearVacation;
  } else if (typeStr == "ack_alarms") {      // #118
    r.type = RemoteIntentType::kAckAlarms;
  } else {
    return false;
  }
  out = r;
  return true;
}

bool parsePresetRosterJson(const char* json, std::vector<PresetEntry>& out) {
  out.clear();
  if (json == nullptr) return false;
  if (*skipWs(json) != '{') return false;
  const char* p = findValue(json, "presets");
  if (p == nullptr || *p != '[') return false;
  p = skipWs(p + 1);
  while (*p != ']') {
    if (*p != '{') { out.clear(); return false; }  // structural junk
    const char* e = objEnd(p);
    if (e == nullptr) { out.clear(); return false; }
    const std::string entry(p, e + 1);  // nul-terminated slice for findValue

    PresetEntry pe;
    bool valid = true;
    const char* n = findValue(entry.c_str(), "name");
    if (n == nullptr || !stringToken(n, pe.name) ||
        pe.name.size() > kPresetNameMaxLen) {
      valid = false;
    }
    float v = 0.0f;
    const char* h = findValue(entry.c_str(), "heat");
    if (valid && h != nullptr && numberToken(h, v) && v >= kClimateMinTempC &&
        v <= kClimateMaxTempC) {
      pe.heatC = v;
    } else {
      valid = false;
    }
    const char* c = findValue(entry.c_str(), "cool");
    if (valid && c != nullptr && numberToken(c, v) && v >= kClimateMinTempC &&
        v <= kClimateMaxTempC) {
      pe.coolC = v;
    } else {
      valid = false;
    }
    if (valid) {
      for (const PresetEntry& prev : out) {
        if (prev.name == pe.name) { valid = false; break; }  // duplicate name
      }
    }
    if (valid && out.size() < kMaxPresets) out.push_back(pe);

    p = skipWs(e + 1);
    if (*p == ',') p = skipWs(p + 1);
    else if (*p != ']') { out.clear(); return false; }
  }
  return true;  // an empty roster is a legitimate "clear the presets"
}

bool parseSensorRosterJson(const char* json, std::vector<SensorRosterEntry>& out) {
  out.clear();
  if (json == nullptr) return false;
  if (*skipWs(json) != '{') return false;
  const char* p = findValue(json, "sensors");
  if (p == nullptr || *p != '[') return false;
  p = skipWs(p + 1);
  while (*p != ']') {
    if (*p != '{') { out.clear(); return false; }  // structural junk
    const char* e = objEnd(p);
    if (e == nullptr) { out.clear(); return false; }
    const std::string entry(p, e + 1);  // nul-terminated slice for findValue

    SensorRosterEntry se;
    bool valid = true;
    const char* n = findValue(entry.c_str(), "id");
    if (n == nullptr || !stringToken(n, se.id)) valid = false;
    const char* dn = findValue(entry.c_str(), "name");  // #85: optional display label
    if (dn != nullptr) stringToken(dn, se.name);         // absent/malformed -> empty (caller falls back to id)
    float v = 0.0f;
    const char* m = findValue(entry.c_str(), "max_age_s");
    if (m != nullptr && numberToken(m, v) && v > 0.0f) {
      se.hasMaxAge = true;
      se.maxAgeS = static_cast<uint32_t>(v);
    }
    const char* o = findValue(entry.c_str(), "offset");
    if (o != nullptr && numberToken(o, v)) {
      se.offsetC = v > kSensorOffsetMaxC
                       ? kSensorOffsetMaxC
                       : (v < -kSensorOffsetMaxC ? -kSensorOffsetMaxC : v);
    }
    if (valid) {
      for (const SensorRosterEntry& prev : out) {
        if (prev.id == se.id) { valid = false; break; }  // duplicate id
      }
    }
    if (valid && out.size() < kSensorRosterMax) out.push_back(se);

    p = skipWs(e + 1);
    if (*p == ',') p = skipWs(p + 1);
    else if (*p != ']') { out.clear(); return false; }
  }
  return true;  // an empty roster is a legitimate "clear the sensors"
}

// ---------- JSON building ----------

std::string jsonEscape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char ch : s) {
    unsigned char c = static_cast<unsigned char>(ch);
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04x", c);
          out += buf;
        } else {
          out += ch;
        }
    }
  }
  return out;
}

namespace {

std::string numStr(double v) {
  char buf[32];
  // %g goes scientific past 6 significant digits, which mangles big integers
  // (epochs, long uptimes) — emit integral values as plain integers.
  if (std::floor(v) == v && std::fabs(v) < 9.007199254740992e15)
    std::snprintf(buf, sizeof buf, "%.0f", v);
  else
    std::snprintf(buf, sizeof buf, "%g", v);
  return buf;
}

// Minimal append-only JSON object builder; all string values escaped.
class Obj {
 public:
  Obj() : s_("{") {}
  Obj& str(const char* key, const std::string& val) {
    addKey(key);
    s_ += '"';
    s_ += jsonEscape(val);
    s_ += '"';
    return *this;
  }
  Obj& num(const char* key, double val) {
    addKey(key);
    s_ += numStr(val);
    return *this;
  }
  Obj& raw(const char* key, const std::string& alreadyJson) {
    addKey(key);
    s_ += alreadyJson;
    return *this;
  }
  std::string close() {
    s_ += '}';
    return s_;
  }

 private:
  void addKey(const char* key) {
    if (!first_) s_ += ',';
    first_ = false;
    s_ += '"';
    s_ += jsonEscape(key);
    s_ += "\":";
  }
  std::string s_;
  bool first_ = true;
};

std::string strList(std::initializer_list<const char*> items) {
  std::string s = "[";
  bool first = true;
  for (const char* it : items) {
    if (!first) s += ',';
    first = false;
    s += '"';
    s += jsonEscape(it);
    s += '"';
  }
  s += ']';
  return s;
}

std::string strList(const std::vector<std::string>& items) {
  std::string s = "[";
  bool first = true;
  for (const std::string& it : items) {
    if (!first) s += ',';
    first = false;
    s += '"';
    s += jsonEscape(it);
    s += '"';
  }
  s += ']';
  return s;
}

// #113: injected by tools/version_flag.py in firmware builds; host/native test
// builds get the fallback so this pure lib never depends on the pre-script.
#ifndef SLYTHERM_FW_VERSION
#define SLYTHERM_FW_VERSION "0.0.0-dev"
#endif

std::string deviceJson() {
  return Obj()
      .raw("identifiers", strList({"slytherm_esp32"}))
      .str("name", "SlyTherm ClimateTalk Thermostat")
      .str("manufacturer", "ElectricRV")
      .str("model", "ESP32-S3 CT-485")
      .str("sw_version", SLYTHERM_FW_VERSION)  // #113: HA device page shows fw version
      .close();
}

struct EntitySpec {
  std::string name;
  std::string uniqueId;
  std::string stateTopic;
  std::string commandTopic;  // non-empty for editable entities (number)
  const char* unit = nullptr;
  const char* deviceClass = nullptr;
  const char* valueTemplate = nullptr;
  const char* jsonAttributesTopic = nullptr;
  bool diagnostic = false;
  bool config = false;  // entity_category config (HA-editable settings)
  bool binary = false;  // adds payload_on/payload_off ON/OFF
  bool hasRange = false;  // adds min/max/step (number entities)
  float minV = 0.0f, maxV = 0.0f, stepV = 0.0f;
  const char* optionsJson = nullptr;  // pre-built JSON array for a select entity
  const char* stateClass = nullptr;   // e.g. "measurement" (long-term statistics)
  uint32_t expireAfterS = 0;          // > 0: HA marks unavailable when no update this long
  const char* icon = nullptr;
};

std::string entityDiscoveryJson(const EntitySpec& e) {
  Obj o;
  // object_id pins a clean entity_id (sensor.slytherm_<x>) instead of HA
  // auto-prefixing the device name (docs/06; matches ha/packages).
  o.str("name", e.name).str("unique_id", e.uniqueId).str("object_id", e.uniqueId)
      .str("state_topic", e.stateTopic);
  if (!e.commandTopic.empty()) o.str("command_topic", e.commandTopic);
  if (e.hasRange) o.num("min", e.minV).num("max", e.maxV).num("step", e.stepV);
  if (e.optionsJson != nullptr) o.raw("options", e.optionsJson);
  if (e.unit != nullptr) o.str("unit_of_measurement", e.unit);
  if (e.deviceClass != nullptr) o.str("device_class", e.deviceClass);
  if (e.valueTemplate != nullptr) o.str("value_template", e.valueTemplate);
  if (e.jsonAttributesTopic != nullptr) o.str("json_attributes_topic", e.jsonAttributesTopic);
  if (e.diagnostic) o.str("entity_category", "diagnostic");
  else if (e.config) o.str("entity_category", "config");
  if (e.binary) o.str("payload_on", payload::kOn).str("payload_off", payload::kOff);
  if (e.stateClass != nullptr) o.str("state_class", e.stateClass);
  if (e.expireAfterS > 0) o.num("expire_after", e.expireAfterS);
  if (e.icon != nullptr) o.str("icon", e.icon);
  o.str("availability_topic", topic::kAvailability)
      .str("payload_available", payload::kOnline)
      .str("payload_not_available", payload::kOffline)
      .raw("device", deviceJson());
  return o.close();
}

}  // namespace

std::string climateDiscoveryJson(const std::vector<std::string>& presetModes) {
  return Obj()
      .str("name", "SlyTherm HVAC")
      .str("unique_id", "slytherm_hvac")
      .str("object_id", "slytherm_hvac")
      .raw("modes", strList({"off", "heat", "cool", "heat_cool"}))
      .raw("fan_modes", strList({"auto", "on", "circulate"}))
      .raw("preset_modes", strList(presetModes))  // built from the roster
      .num("min_temp", kClimateMinTempC)
      .num("max_temp", kClimateMaxTempC)
      .num("temp_step", kClimateTempStepC)
      .str("temperature_unit", "C")
      .str("current_temperature_topic", topic::kStateCurrentTemp)
      .str("temperature_command_topic", topic::kCmdSetpoint)
      .str("temperature_state_topic", topic::kStateSetpoint)
      .str("temperature_low_command_topic", topic::kCmdTargetTempLow)
      .str("temperature_low_state_topic", topic::kStateTargetTempLow)
      .str("temperature_high_command_topic", topic::kCmdTargetTempHigh)
      .str("temperature_high_state_topic", topic::kStateTargetTempHigh)
      .str("mode_command_topic", topic::kCmdMode)
      .str("mode_state_topic", topic::kStateMode)
      .str("fan_mode_command_topic", topic::kCmdFanMode)
      .str("fan_mode_state_topic", topic::kStateFanMode)
      .str("preset_mode_command_topic", topic::kCmdPreset)
      .str("preset_mode_state_topic", topic::kStatePreset)
      .str("action_topic", topic::kStateAction)
      .str("availability_topic", topic::kAvailability)
      .str("payload_available", payload::kOnline)
      .str("payload_not_available", payload::kOffline)
      .raw("device", deviceJson())
      .close();
}

std::string activeEquipmentDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Active Equipment";
  e.uniqueId = "slytherm_active_equipment";
  e.stateTopic = topic::kStateActiveEquipment;
  return entityDiscoveryJson(e);
}

std::string filterLifeDiscoveryJson() {  // #175
  EntitySpec e;
  e.name = "SlyTherm Filter Life Used";
  e.uniqueId = "slytherm_filter_life";
  e.stateTopic = topic::kStateFilterLife;
  e.unit = "%";
  e.diagnostic = true;
  return entityDiscoveryJson(e);
}

std::string filterResetButtonDiscoveryJson() {  // #175 (button: entityDiscoveryJson is
  // state-topic-centric, so build the command-only button directly)
  return Obj()
      .str("name", "SlyTherm Reset Filter")
      .str("unique_id", "slytherm_filter_reset")
      .str("object_id", "slytherm_filter_reset")
      .str("command_topic", SLYTHERM_TOPIC_PREFIX "cmd/filter_reset")
      .str("payload_press", "reset")
      .str("entity_category", "config")
      .str("availability_topic", topic::kAvailability)
      .str("payload_available", payload::kOnline)
      .str("payload_not_available", payload::kOffline)
      .raw("device", deviceJson())
      .close();
}

std::string energySensorDiscoveryJson(const char* name, const char* uniqueId,
                                      const char* jsonKey, const char* unit,
                                      const char* deviceClass) {  // #176
  const std::string vt = std::string("{{ value_json.") + jsonKey + " }}";
  return Obj()
      .str("name", name).str("unique_id", uniqueId).str("object_id", uniqueId)
      .str("state_topic", topic::kStateEnergy)
      .str("value_template", vt)
      .str("unit_of_measurement", unit)
      .str("device_class", deviceClass)
      .str("state_class", "total_increasing")  // HA Energy dashboard consumes this
      .str("availability_topic", topic::kAvailability)
      .str("payload_available", payload::kOnline)
      .str("payload_not_available", payload::kOffline)
      .raw("device", deviceJson())
      .close();
}

std::string suggestedScheduleDiscoveryJson() {  // #177
  EntitySpec e;
  e.name = "SlyTherm Suggested Schedule";
  e.uniqueId = "slytherm_suggested_schedule";
  e.stateTopic = topic::kStateSuggestedSchedule;
  e.valueTemplate = "{{ 'Learning your routine...' if not value_json.confident else value_json.weekday }}";
  e.jsonAttributesTopic = topic::kStateSuggestedSchedule;  // weekday/weekend/confident
  e.diagnostic = true;
  return entityDiscoveryJson(e);
}

std::string modulationDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Gas Modulation";
  e.uniqueId = "slytherm_modulation";
  e.stateTopic = topic::kStateModulation;
  e.unit = "%";
  return entityDiscoveryJson(e);
}

std::string blowerDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Blower";
  e.uniqueId = "slytherm_blower";
  e.stateTopic = topic::kStateBlower;
  return entityDiscoveryJson(e);
}

std::string faultDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Fault";
  e.uniqueId = "slytherm_fault";
  e.stateTopic = topic::kStateFault;
  return entityDiscoveryJson(e);
}

std::string healthDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Health";
  e.uniqueId = "slytherm_health";
  e.stateTopic = topic::kStateHealth;
  e.deviceClass = "problem";
  e.binary = true;
  return entityDiscoveryJson(e);
}

std::string lastErrorDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Last Error";
  e.uniqueId = "slytherm_last_error";
  e.stateTopic = topic::kStateLastError;
  e.diagnostic = true;
  return entityDiscoveryJson(e);
}

std::string compressorMinOffRemainingDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Compressor Min-Off Remaining";
  e.uniqueId = "slytherm_compressor_min_off_remaining";
  e.stateTopic = topic::kStateCompressorMinOffRemaining;
  e.unit = "s";
  e.diagnostic = true;
  return entityDiscoveryJson(e);
}

std::string compressorLockedOutDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Compressor Locked Out";
  e.uniqueId = "slytherm_compressor_locked_out";
  e.stateTopic = topic::kStateCompressorLockedOut;
  e.diagnostic = true;
  e.binary = true;
  return entityDiscoveryJson(e);
}

std::string holdDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Hold";
  e.uniqueId = "slytherm_hold";
  e.stateTopic = topic::kStateHold;
  e.valueTemplate = "{{ value_json.type }}";
  e.jsonAttributesTopic = topic::kStateHold;
  e.diagnostic = true;
  return entityDiscoveryJson(e);
}

// Hold-duration select (issue #81): set/read the active hold from HA. The
// command topic (kCmdHold) already accepts the wire strings; "none" resumes
// the schedule (mapped to a clear in the glue, since the parser reserves
// "clear"). Options mirror the HoldType<->string map so state round-trips.
std::string holdSelectDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Hold Duration";
  e.uniqueId = "slytherm_hold_duration";
  e.stateTopic = topic::kStateHold;
  e.commandTopic = topic::kCmdHold;
  e.valueTemplate = "{{ value_json.type }}";
  e.optionsJson =
      "[\"none\",\"until_next_preset\",\"two_hours\",\"four_hours\",\"indefinite\"]";
  e.config = true;
  return entityDiscoveryJson(e);
}

std::string emHeatDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Emergency Heat";
  e.uniqueId = "slytherm_em_heat";
  e.stateTopic = topic::kStateEmHeat;
  e.commandTopic = topic::kCmdEmHeat;
  e.binary = true;  // ON/OFF payloads, both directions
  return entityDiscoveryJson(e);
}

// #50: a settings-class toggle, not an operating control — it changes WHEN a
// scheduled setpoint is applied, never what the equipment is allowed to do.
std::string smartRecoveryDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Smart Setpoints";  // owner's product name; unique_id stays for entity continuity
  e.uniqueId = "slytherm_smart_recovery";
  e.stateTopic = topic::kStateSmartRecovery;
  e.commandTopic = topic::kCmdSmartRecovery;
  e.binary = true;   // ON/OFF payloads, both directions
  e.config = true;   // entity_category config
  return entityDiscoveryJson(e);
}

// ---------- #227/#228 furnace status ----------

std::string furnaceStateTopic(const char* reading) {
  return std::string(topic::kStateFurnacePrefix) + reading;
}

const char* furnaceStatusComponent(const char* reading) {
  return std::strcmp(reading, "eac") == 0 ? "binary_sensor" : "sensor";
}

std::string furnaceStatusDiscoveryJson(const char* reading) {
  // Names say "Furnace" so they never read as SlyTherm's own commanded
  // values (the existing Gas Modulation and Blower entities).
  struct Row { const char* id; const char* name; const char* unit;
               const char* devClass; const char* stateClass; const char* icon; };
  static const Row kRows[] = {
      {"gas_valve_pct", "SlyTherm Furnace Gas Valve", "%", nullptr, "measurement", "mdi:valve"},
      {"flame", "SlyTherm Furnace Flame", nullptr, nullptr, nullptr, "mdi:fire"},
      {"blower_cfm", "SlyTherm Furnace Blower Airflow", "ft\xC2\xB3/min", "volume_flow_rate",
       "measurement", "mdi:fan"},
      {"inducer_rpm", "SlyTherm Furnace Inducer Speed", "rpm", nullptr, "measurement",
       "mdi:fan-chevron-up"},
      {"mode", "SlyTherm Furnace Mode", nullptr, nullptr, nullptr, "mdi:hvac"},
      {"motor_rpm", "SlyTherm Furnace Blower Motor Speed", "rpm", nullptr, "measurement", "mdi:fan"},
      {"eac", "SlyTherm Furnace Air Cleaner Output", nullptr, nullptr, nullptr, "mdi:air-filter"},
  };
  for (const Row& r : kRows) {
    if (std::strcmp(r.id, reading) != 0) continue;
    EntitySpec e;
    e.name = r.name;
    e.uniqueId = std::string("slytherm_furnace_") + r.id;
    e.stateTopic = furnaceStateTopic(r.id);
    e.unit = r.unit;
    e.deviceClass = r.devClass;
    e.stateClass = r.stateClass;
    e.icon = r.icon;
    e.binary = std::strcmp(r.id, "eac") == 0;
    e.expireAfterS = kFurnaceExpireAfterS;
    return entityDiscoveryJson(e);
  }
  return std::string();
}

std::string furnaceLastSeenDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Furnace Status Last Seen";
  e.uniqueId = "slytherm_furnace_last_seen";
  e.stateTopic = topic::kStateFurnaceLastSeen;
  e.deviceClass = "timestamp";
  e.diagnostic = true;
  return entityDiscoveryJson(e);
}

std::string furnaceMenuPollDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Furnace Status Polling";
  e.uniqueId = "slytherm_furnace_menu_poll";
  e.stateTopic = topic::kStateFurnaceMenuPoll;
  e.commandTopic = topic::kCmdFurnaceMenuPoll;
  e.binary = true;
  e.config = true;
  e.icon = "mdi:transit-connection-variant";
  return entityDiscoveryJson(e);
}

std::string furnacePollStalledDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Furnace Status Poll Stalled";
  e.uniqueId = "slytherm_furnace_poll_stalled";
  e.stateTopic = topic::kStateFurnacePollStalled;
  e.deviceClass = "problem";
  e.binary = true;
  e.diagnostic = true;
  return entityDiscoveryJson(e);
}

std::string holdStateJson(HoldType t, uint32_t remainingS) {
  return Obj().str("type", toString(t)).num("remaining", remainingS).close();
}

std::string lockStateJson(LockState s, LockLevel l, bool userPinSet) {
  return Obj()
      .str("state", toString(s))
      .str("level", toString(l))
      .raw("pin_set", userPinSet ? "true" : "false")
      .close();
}

std::string otaStateJson(const char* state, uint8_t progressPct,
                          const std::string& runningVersion,
                          const std::string& availableVersion,
                          const std::string& error) {
  return Obj()
      .str("state", state ? state : "idle")
      .num("progress", progressPct > 100 ? 100 : progressPct)
      .str("running", runningVersion)
      .str("available", availableVersion)
      .str("error", error)
      .close();
}

std::string controllerStatusJson(const std::string& cid, bool online,
                                  const std::string& version) {
  return Obj()
      .str("cid", cid)
      .str("status", online ? payload::kOnline : payload::kOffline)
      .str("version", version)
      .close();
}

bool coredumpShaMatches(const char* dumpShaHex, const char* appShaHex) {
  if (!dumpShaHex || !appShaHex) return false;
  const size_t da = strlen(dumpShaHex);
  const size_t ap = strlen(appShaHex);
  const size_t n = da < ap ? da : ap;
  if (n < 8) return false;  // too short to distinguish builds
  for (size_t i = 0; i < n; ++i) {
    if (tolower((unsigned char)dumpShaHex[i]) !=
        tolower((unsigned char)appShaHex[i]))
      return false;
  }
  return true;
}

std::string bootStatusJson(const BootStatus& s) {
  return Obj()
      .str("reason", s.reason ? s.reason : "unknown")
      .raw("coredump", s.coredump ? "true" : "false")
      .raw("coredumpFresh", s.coredumpFresh ? "true" : "false")
      .num("prevUptimeS", s.prevUptimeS)
      .str("version", s.version ? s.version : "")
      .num("bootCount", s.bootCount)
      .num("rawReason", s.rawReason)
      .num("rtcReason0", s.rtcReason0)
      .num("rtcReason1", s.rtcReason1)
      .num("lastAliveUptimeS", s.lastAliveUptimeS)
      .num("lastAliveEpoch", s.lastAliveEpoch)
      .num("uptimeS", s.uptimeS)
      .raw("republish", s.republish ? "true" : "false")
      .close();
}

std::string remoteStateJson(float heatC, float coolC, Mode mode, bool emHeat,
                             HoldType holdType, uint32_t holdRemainS,
                             const std::string& activePreset,
                             float fusedTempC, bool fusedTempValid,
                             const char* action, const char* equipment,
                             uint8_t alarmN, const char* alarm1, const char* alarm2,
                             bool vacationActive, const char* vacBanner) {
  // Quantize the fused temp to 0.1 °C (display granularity). The glue
  // diff-suppresses on the serialized string, and this topic is RETAINED —
  // full-precision fusion wobble would defeat the diff and re-write the
  // retained echo every control tick (measured 1 Hz on the bench).
  fusedTempC = std::round(fusedTempC * 10.0f) / 10.0f;
  Obj o;
  o.num("heatC", heatC)
      .num("coolC", coolC)
      .str("mode", toString(mode))
      .raw("emHeat", emHeat ? "true" : "false")
      .str("hold", toString(holdType))
      .num("holdRemainS", holdRemainS)
      .str("activePreset", activePreset)
      .num("fusedTempC", fusedTempC)
      .raw("fusedTempValid", fusedTempValid ? "true" : "false");
  // #116/#118 (optional on the Remote side — see the header note).
  o.str("action", action).str("equipment", equipment).num("alarmN", alarmN);
  if (alarmN > 0 && alarm1 && alarm1[0]) o.str("alarm1", alarm1);
  if (alarmN > 1 && alarm2 && alarm2[0]) o.str("alarm2", alarm2);
  o.raw("vacation", vacationActive ? "true" : "false").str("vacBanner", vacBanner);
  return o.close();
}

std::string lockDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Screen Lock";
  e.uniqueId = "slytherm_lock";
  e.stateTopic = topic::kStateLock;
  e.valueTemplate = "{{ value_json.state }}";
  e.jsonAttributesTopic = topic::kStateLock;
  e.diagnostic = true;
  return entityDiscoveryJson(e);
}

std::string outdoorTempDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Outdoor Temperature";
  e.uniqueId = "slytherm_outdoor_temp";
  e.stateTopic = topic::kStateOutdoorTemp;
  e.unit = "°C";
  e.deviceClass = "temperature";
  // Not diagnostic: the accessory blueprints automate on it (docs/06).
  return entityDiscoveryJson(e);
}

std::string outdoorSourceDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Outdoor Source";
  e.uniqueId = "slytherm_outdoor_source";
  e.stateTopic = topic::kStateOutdoorSource;
  e.diagnostic = true;
  return entityDiscoveryJson(e);
}

std::string fusionDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Fusion";
  e.uniqueId = "slytherm_fusion";
  e.stateTopic = topic::kStateFusion;
  e.unit = "°C";
  e.deviceClass = "temperature";
  e.valueTemplate = "{{ value_json.temp }}";
  e.jsonAttributesTopic = topic::kStateFusion;
  e.diagnostic = true;  // the climate entity already carries current_temp
  return entityDiscoveryJson(e);
}

std::string changeoverReasonDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Changeover Reason";
  e.uniqueId = "slytherm_changeover_reason";
  e.stateTopic = topic::kStateChangeoverReason;
  e.diagnostic = true;
  return entityDiscoveryJson(e);
}

std::string statusLineDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Status Line";
  e.uniqueId = "slytherm_status_line";
  e.stateTopic = topic::kStateStatusLine;
  e.diagnostic = true;
  return entityDiscoveryJson(e);
}

std::string trackingLineDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Tracking Line";
  e.uniqueId = "slytherm_tracking_line";
  e.stateTopic = topic::kStateTrackingLine;
  e.diagnostic = true;
  return entityDiscoveryJson(e);
}

std::string sensorAgeDiscoveryJson(const std::string& sensorId) {
  EntitySpec e;
  e.name = "SlyTherm Sensor " + sensorId + " Age";
  e.uniqueId = "slytherm_sensor_" + sensorId + "_age";
  e.stateTopic = sensorAgeStateTopic(sensorId);
  e.unit = "s";
  e.diagnostic = true;
  return entityDiscoveryJson(e);
}

std::string sensorOffsetDiscoveryJson(const std::string& sensorId) {
  EntitySpec e;
  e.name = "SlyTherm Sensor " + sensorId + " Offset";
  e.uniqueId = "slytherm_sensor_" + sensorId + "_offset";
  e.stateTopic = sensorOffsetStateTopic(sensorId);
  e.commandTopic = sensorOffsetCommandTopic(sensorId);
  e.unit = "°C";
  e.config = true;
  e.hasRange = true;
  e.minV = -kSensorOffsetMaxC;
  e.maxV = kSensorOffsetMaxC;
  e.stepV = 0.1f;
  return entityDiscoveryJson(e);
}

std::string sensorParticipatingDiscoveryJson(const std::string& sensorId) {
  EntitySpec e;
  e.name = "SlyTherm Sensor " + sensorId + " Participating";
  e.uniqueId = "slytherm_sensor_" + sensorId + "_participating";
  e.stateTopic = sensorParticipatingStateTopic(sensorId);
  e.diagnostic = true;
  e.binary = true;
  return entityDiscoveryJson(e);
}

// #128: HA-editable number entities so HA surfaces the circulate tunables (the
// panel Fan sheet writes the same retained cmd/state pair). Minutes 0-60 (the
// panel offers 5/10/15/20/30); speed % snaps to Low/Med/High (25/50/75)
// on the Controller, but HA gets a 25-step slider over the same range.
std::string fanCirculateMinDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Fan Circulate Minutes";
  e.uniqueId = "slytherm_fan_circulate_min";
  e.stateTopic = topic::kStateFanCirculateMin;
  e.commandTopic = topic::kCmdFanCirculateMin;
  e.unit = "min";
  e.config = true;
  e.hasRange = true;
  e.minV = 0.0f;
  e.maxV = 60.0f;
  e.stepV = 5.0f;
  return entityDiscoveryJson(e);
}

std::string fanCirculatePctDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Fan Circulate Speed";
  e.uniqueId = "slytherm_fan_circulate_pct";
  e.stateTopic = topic::kStateFanCirculatePct;
  e.commandTopic = topic::kCmdFanCirculatePct;
  e.unit = "%";
  e.config = true;
  e.hasRange = true;
  e.minV = 25.0f;
  e.maxV = 75.0f;
  e.stepV = 25.0f;
  return entityDiscoveryJson(e);
}

// #163: HA-editable safe setpoints used only after the 30-min MQTT-stale
// fallback latches (the on-board SHT31 becomes the temp source). Persisted to
// NVS on the Controller so they survive the outage. Range clamps to the same
// climate band as the normal setpoints.
std::string emergencyHeatDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Emergency Heat Setpoint";
  e.uniqueId = "slytherm_emergency_heat";
  e.stateTopic = topic::kStateEmergencyHeat;
  e.commandTopic = topic::kCmdEmergencyHeat;
  e.unit = "°C";
  e.deviceClass = "temperature";
  e.config = true;
  e.hasRange = true;
  e.minV = kClimateMinTempC;
  e.maxV = kClimateMaxTempC;
  e.stepV = 0.5f;
  return entityDiscoveryJson(e);
}

std::string emergencyCoolDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Emergency Cool Setpoint";
  e.uniqueId = "slytherm_emergency_cool";
  e.stateTopic = topic::kStateEmergencyCool;
  e.commandTopic = topic::kCmdEmergencyCool;
  e.unit = "°C";
  e.deviceClass = "temperature";
  e.config = true;
  e.hasRange = true;
  e.minV = kClimateMinTempC;
  e.maxV = kClimateMaxTempC;
  e.stepV = 0.5f;
  return entityDiscoveryJson(e);
}

// ---------- Dashboard mode (#234, #235) ----------

std::string houseTempDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm House Temperature";
  e.uniqueId = "slytherm_house_temp";
  e.stateTopic = topic::kStateFusion;
  e.unit = "°C";
  e.deviceClass = "temperature";
  e.stateClass = "measurement";
  e.valueTemplate = "{{ value_json.temp }}";
  e.jsonAttributesTopic = topic::kStateFusion;
  return entityDiscoveryJson(e);
}

std::string roomsSpreadDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Room Spread";
  e.uniqueId = "slytherm_rooms_spread";
  e.stateTopic = topic::kStateRooms;
  e.unit = "°C";
  e.stateClass = "measurement";
  e.valueTemplate = "{{ value_json.spread }}";
  e.jsonAttributesTopic = topic::kStateRooms;
  e.icon = "mdi:arrow-expand-vertical";
  return entityDiscoveryJson(e);
}

std::string roomsColdestDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Coldest Room";
  e.uniqueId = "slytherm_rooms_coldest";
  e.stateTopic = topic::kStateRooms;
  e.unit = "°C";
  e.deviceClass = "temperature";
  e.stateClass = "measurement";
  e.valueTemplate = "{{ value_json.coldestC }}";
  e.jsonAttributesTopic = topic::kStateRooms;
  return entityDiscoveryJson(e);
}

std::string roomsWarmestDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Warmest Room";
  e.uniqueId = "slytherm_rooms_warmest";
  e.stateTopic = topic::kStateRooms;
  e.unit = "°C";
  e.deviceClass = "temperature";
  e.stateClass = "measurement";
  e.valueTemplate = "{{ value_json.warmestC }}";
  e.jsonAttributesTopic = topic::kStateRooms;
  return entityDiscoveryJson(e);
}

std::string thermLinkDiscoveryJson() {
  EntitySpec e;
  e.name = "SlyTherm Thermostat Link";
  e.uniqueId = "slytherm_therm_link";
  e.stateTopic = topic::kStateThermLink;
  e.diagnostic = true;
  e.icon = "mdi:lan-connect";
  return entityDiscoveryJson(e);
}

std::vector<std::string> dashboardRetiredDiscoveryTopics() {
  std::vector<std::string> t;
  auto add = [&t](const char* component, const std::string& objectId) {
    t.push_back(discoveryTopic(component, objectId));
  };
  add("climate", "hvac");
  for (const char* s : {"active_equipment", "modulation", "blower", "filter_life",
                        "energy_gas", "energy_hp", "energy_cool", "cost_gas", "cost_elec",
                        "suggested_schedule", "fault", "furnace_last_seen", "last_error",
                        "compressor_min_off_remaining", "hold", "lock", "outdoor_temp",
                        "outdoor_source", "fusion", "changeover_reason", "status_line",
                        "tracking_line"}) {
    add("sensor", s);
  }
  for (size_t i = 0; i < kFurnaceStatusKeyCount; ++i) {
    add(furnaceStatusComponent(kFurnaceStatusKeys[i]),
        std::string("furnace_") + kFurnaceStatusKeys[i]);
  }
  for (const char* s : {"furnace_poll_stalled", "health", "compressor_locked_out"}) {
    add("binary_sensor", s);
  }
  for (const char* s : {"furnace_menu_poll", "em_heat", "smart_recovery"}) add("switch", s);
  for (const char* s : {"fan_circulate_min", "fan_circulate_pct", "emergency_heat",
                        "emergency_cool"}) {
    add("number", s);
  }
  add("button", "filter_reset");
  add("select", "hold_duration");
  return t;
}

}  // namespace hamqtt
}  // namespace dettson
