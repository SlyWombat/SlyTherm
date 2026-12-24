// ThermostatMirror.cpp — see ThermostatMirror.h. Flat-object JSON scanner in
// the same style as lib/RemoteLink and lib/HaMqtt: find a top-level key, parse
// its token strictly, reject the whole message on a malformed required field.

#include "ThermostatMirror.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace thermostat_mirror {
namespace {

const char* skipWs(const char* p) {
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
  return p;
}

// Value position of "key" in a flat JSON object, or nullptr. Tracks quotes so
// a key name inside a string value is not mistaken for the key.
const char* findValue(const char* json, const char* key) {
  const size_t klen = strlen(key);
  bool inStr = false;
  for (const char* p = json; *p; ++p) {
    if (*p == '"' && (p == json || p[-1] != '\\')) {
      if (!inStr && strncmp(p + 1, key, klen) == 0 && p[1 + klen] == '"') {
        const char* q = skipWs(p + 2 + klen);
        if (*q == ':') return skipWs(q + 1);
      }
      inStr = !inStr;
    }
  }
  return nullptr;
}

bool isNull(const char* p) { return strncmp(p, "null", 4) == 0; }

bool numberToken(const char* p, double& out) {
  char* end = nullptr;
  const double v = strtod(p, &end);
  if (end == p || !std::isfinite(v)) return false;
  const char* q = skipWs(end);
  if (*q != ',' && *q != '}' && *q != ']') return false;
  out = v;
  return true;
}

bool boolToken(const char* p, bool& out) {
  if (strncmp(p, "true", 4) == 0) { out = true; return true; }
  if (strncmp(p, "false", 5) == 0) { out = false; return true; }
  return false;
}

// Reads one JSON string; *end is left just past the closing quote.
bool stringToken(const char* p, std::string& out, const char** end = nullptr) {
  if (*p != '"') return false;
  out.clear();
  for (++p; *p && *p != '"'; ++p) {
    if (*p == '\\' && p[1]) ++p;
    out.push_back(*p);
  }
  if (*p != '"') return false;
  if (end) *end = p + 1;
  return true;
}

// Optional float: absent or null leaves `has` false; a malformed token fails.
bool optFloat(const char* json, const char* key, bool& has, float& out) {
  has = false;
  const char* v = findValue(json, key);
  if (v == nullptr || isNull(v)) return true;
  double d = 0.0;
  if (!numberToken(v, d)) return false;
  has = true;
  out = static_cast<float>(d);
  return true;
}

// Optional unix time: absent, null or negative reads as 0 (unknown).
bool optEpoch(const char* json, const char* key, uint32_t& out) {
  out = 0;
  const char* v = findValue(json, key);
  if (v == nullptr || isNull(v)) return true;
  double d = 0.0;
  if (!numberToken(v, d)) return false;
  if (d > 0.0 && d < 4294967295.0) out = static_cast<uint32_t>(d);
  return true;
}

// Optional display text, reduced to printable ASCII and bounded.
void optLabel(const char* json, const char* key, char* out, size_t n) {
  out[0] = '\0';
  const char* v = findValue(json, key);
  std::string s;
  if (v == nullptr || !stringToken(v, s)) return;
  size_t w = 0;
  for (char c : s) {
    if (w + 1 >= n) break;
    if (c >= 0x20 && c < 0x7F) out[w++] = c;
  }
  out[w] = '\0';
}

bool modeFromString(const std::string& s, Mode& m) {
  if (s == "off") m = Mode::kOff;
  else if (s == "heat") m = Mode::kHeat;
  else if (s == "cool") m = Mode::kCool;
  else if (s == "heat_cool" || s == "auto") m = Mode::kHeatCool;
  else m = Mode::kOther;   // dry, fan_only, ... : shown, never offered
  return !s.empty();
}

Action actionFromString(const std::string& s) {
  if (s == "idle") return Action::kIdle;
  if (s == "heating" || s == "preheating") return Action::kHeating;
  if (s == "cooling") return Action::kCooling;
  if (s == "fan") return Action::kFan;
  if (s == "off") return Action::kOff;
  return Action::kOther;
}

bool near(float a, float b, float tol) { return std::fabs(a - b) <= tol; }

std::string fmt2(float v) {
  char b[24];
  snprintf(b, sizeof(b), "%.2f", static_cast<double>(v));
  return b;
}

}  // namespace

uint8_t modeBit(Mode m) {
  switch (m) {
    case Mode::kOff: return kModeBitOff;
    case Mode::kHeat: return kModeBitHeat;
    case Mode::kCool: return kModeBitCool;
    case Mode::kHeatCool: return kModeBitHeatCool;
    default: return 0;
  }
}

const char* toString(Mode m) {
  switch (m) {
    case Mode::kOff: return "off";
    case Mode::kHeat: return "heat";
    case Mode::kCool: return "cool";
    case Mode::kHeatCool: return "heat_cool";
    default: return "other";
  }
}

const char* toString(Action a) {
  switch (a) {
    case Action::kIdle: return "idle";
    case Action::kHeating: return "heating";
    case Action::kCooling: return "cooling";
    case Action::kFan: return "fan";
    case Action::kOff: return "off";
    default: return "other";
  }
}

const char* toString(Link l) {
  switch (l) {
    case Link::kOk: return "ok";
    case Link::kHaDown: return "ha_down";
    case Link::kThermDown: return "therm_down";
    default: return "none";
  }
}

bool parseBridgeStateJson(const char* json, BridgeState& out) {
  out = BridgeState{};
  if (json == nullptr || *skipWs(json) != '{') return false;
  BridgeState s;

  double d = 0.0;
  const char* v = findValue(json, "v");
  if (v == nullptr || !numberToken(v, d) || d != 1.0) return false;
  v = findValue(json, "ts");
  if (v == nullptr || !numberToken(v, d) || d <= 0.0 || d >= 4294967295.0) return false;
  s.ts = static_cast<uint32_t>(d);
  v = findValue(json, "ok");
  if (v == nullptr || !boolToken(v, s.ok)) return false;

  std::string str;
  v = findValue(json, "mode");
  if (v != nullptr && !isNull(v)) {
    if (!stringToken(v, str) || !modeFromString(str, s.mode)) return false;
  } else if (s.ok) {
    return false;   // an available thermostat always has a mode
  }

  v = findValue(json, "modes");
  if (v != nullptr && *v == '[') {
    const char* p = skipWs(v + 1);
    while (*p == '"') {
      Mode m;
      if (!stringToken(p, str, &p)) return false;
      if (modeFromString(str, m)) s.modesMask |= modeBit(m);
      p = skipWs(p);
      if (*p == ',') p = skipWs(p + 1);
    }
    if (*p != ']') return false;
  }
  s.modesMask |= modeBit(s.mode);   // the current mode is always offered

  v = findValue(json, "action");
  if (v != nullptr && stringToken(v, str)) s.action = actionFromString(str);

  bool hasLow = false, hasHigh = false, has = false;
  float f = 0.0f;
  if (!optFloat(json, "targetC", s.hasTarget, s.targetC)) return false;
  if (!optFloat(json, "lowC", hasLow, s.lowC)) return false;
  if (!optFloat(json, "highC", hasHigh, s.highC)) return false;
  s.hasRange = hasLow && hasHigh && s.lowC <= s.highC;
  if (s.hasRange) s.hasTarget = false;   // a pair wins: the mode is two-setpoint
  if (!optFloat(json, "currentC", s.hasCurrent, s.currentC)) return false;
  if (!optFloat(json, "rh", s.hasRh, s.rh)) return false;
  if (!optFloat(json, "minC", has, f)) return false;
  if (has) s.minC = f;
  if (!optFloat(json, "maxC", has, f)) return false;
  if (has) s.maxC = f;
  if (!(s.minC < s.maxC)) { s.minC = 5.0f; s.maxC = 35.0f; }
  if (!optEpoch(json, "reported", s.reported)) return false;

  optLabel(json, "heatSource", s.heatSource, sizeof(s.heatSource));
  optLabel(json, "tariff", s.tariff, sizeof(s.tariff));
  if (!optFloat(json, "price", s.hasPrice, s.price)) return false;
  if (!optFloat(json, "outdoorC", s.hasOutdoor, s.outdoorC)) return false;

  out = s;
  return true;
}

std::string cmdSetpointJson(float targetC) {
  return "{\"type\":\"setpoint\",\"targetC\":" + fmt2(targetC) + "}";
}

std::string cmdRangeJson(float lowC, float highC) {
  return "{\"type\":\"setpoint\",\"lowC\":" + fmt2(lowC) + ",\"highC\":" + fmt2(highC) + "}";
}

std::string cmdModeJson(Mode m) {
  if (modeBit(m) == 0) return "";
  return std::string("{\"type\":\"mode\",\"mode\":\"") + toString(m) + "\"}";
}

// ---------------------------------------------------------------- mirror

float ThermostatMirror::clampC(float c) const {
  if (c < st_.minC) return st_.minC;
  if (c > st_.maxC) return st_.maxC;
  return c;
}

void ThermostatMirror::raiseNote(Now now) {
  noteActive_ = true;
  noteSinceMs_ = now.ms;
}

Link ThermostatMirror::link(Now now) const {
  if (!seen_) return Link::kNeverSeen;
  if (now.ms - lastRxMs_ > cfg_.heartbeatTimeoutMs) return Link::kHaDown;
  // A retained message can be delivered long after Home Assistant died: its
  // own timestamp settles that once our clock is set.
  if (now.epoch != 0 && now.epoch > st_.ts &&
      now.epoch - st_.ts > cfg_.heartbeatTimeoutMs / 1000u) {
    return Link::kHaDown;
  }
  if (!st_.ok) return Link::kThermDown;
  return Link::kOk;
}

void ThermostatMirror::onBridgeState(const BridgeState& s, Now now) {
  st_ = s;
  seen_ = true;
  lastRxMs_ = now.ms;
  if (!s.ok) return;
  if (sp_.active && sp_.sent) {
    const bool hit = sp_.range
        ? (s.hasRange && near(s.lowC, sp_.a, cfg_.confirmTolC) &&
           near(s.highC, sp_.b, cfg_.confirmTolC))
        : (s.hasTarget && near(s.targetC, sp_.a, cfg_.confirmTolC));
    // A state with the OLD value is not a refusal — it may have been
    // published before the command landed. Only the timeout reverts.
    if (hit) sp_ = PendingSp{};
  }
  if (md_.active && md_.sent && s.mode == md_.mode) md_ = PendingMode{};
}

Refusal ThermostatMirror::requestTarget(float targetC, Now now) {
  if (link(now) != Link::kOk) return Refusal::kLinkDown;
  if (!std::isfinite(targetC)) return Refusal::kUnsupported;
  const bool pair = sp_.active ? sp_.range : st_.hasRange;
  if (pair || !(st_.hasTarget || sp_.active)) return Refusal::kUnsupported;
  sp_.active = true; sp_.sent = false; sp_.range = false;
  sp_.a = clampC(targetC);
  sp_.touchedMs = now.ms;
  noteActive_ = false;
  return Refusal::kNone;
}

Refusal ThermostatMirror::requestRange(float lowC, float highC, Now now) {
  if (link(now) != Link::kOk) return Refusal::kLinkDown;
  if (!std::isfinite(lowC) || !std::isfinite(highC) || lowC > highC) return Refusal::kUnsupported;
  const bool pair = sp_.active ? sp_.range : st_.hasRange;
  if (!pair) return Refusal::kUnsupported;
  sp_.active = true; sp_.sent = false; sp_.range = true;
  sp_.a = clampC(lowC);
  sp_.b = clampC(highC);
  sp_.touchedMs = now.ms;
  noteActive_ = false;
  return Refusal::kNone;
}

Refusal ThermostatMirror::requestMode(Mode m, Now now) {
  if (link(now) != Link::kOk) return Refusal::kLinkDown;
  if ((st_.modesMask & modeBit(m)) == 0) return Refusal::kUnsupported;
  md_.active = true; md_.sent = false; md_.mode = m;
  noteActive_ = false;
  return Refusal::kNone;
}

bool ThermostatMirror::pollCommand(Now now, std::string& outJson) {
  const bool up = link(now) == Link::kOk;
  if (md_.active && !md_.sent) {
    if (!up) { md_ = PendingMode{}; raiseNote(now); }
    else if (md_.mode == st_.mode) { md_ = PendingMode{}; }   // already there
    else {
      md_.sent = true; md_.sentMs = now.ms;
      outJson = cmdModeJson(md_.mode);
      return true;
    }
  }
  if (sp_.active && !sp_.sent) {
    if (!up) { sp_ = PendingSp{}; raiseNote(now); return false; }
    if (now.ms - sp_.touchedMs < cfg_.coalesceMs) return false;   // still tapping
    const bool same = sp_.range
        ? (st_.hasRange && near(st_.lowC, sp_.a, cfg_.confirmTolC) &&
           near(st_.highC, sp_.b, cfg_.confirmTolC))
        : (st_.hasTarget && near(st_.targetC, sp_.a, cfg_.confirmTolC));
    if (same) { sp_ = PendingSp{}; return false; }   // tapped back to where it was
    sp_.sent = true; sp_.sentMs = now.ms;
    outJson = sp_.range ? cmdRangeJson(sp_.a, sp_.b) : cmdSetpointJson(sp_.a);
    return true;
  }
  return false;
}

void ThermostatMirror::tick(Now now) {
  if (sp_.active && sp_.sent && now.ms - sp_.sentMs > cfg_.confirmTimeoutMs) {
    sp_ = PendingSp{};
    raiseNote(now);
  }
  if (md_.active && md_.sent && now.ms - md_.sentMs > cfg_.confirmTimeoutMs) {
    md_ = PendingMode{};
    raiseNote(now);
  }
  if (noteActive_ && now.ms - noteSinceMs_ > cfg_.noteHoldMs) noteActive_ = false;
}

View ThermostatMirror::view(Now now) const {
  View v;
  v.link = link(now);
  if (!seen_) return v;
  v.mode = md_.active ? md_.mode : st_.mode;
  v.modesMask = st_.modesMask;
  v.action = st_.action;
  v.minC = st_.minC;
  v.maxC = st_.maxC;
  if (sp_.active) {
    v.single = !sp_.range;
    v.hasTarget = true;
    if (sp_.range) { v.lowC = sp_.a; v.highC = sp_.b; }
    else v.targetC = sp_.a;
  } else if (st_.hasRange) {
    v.single = false; v.hasTarget = true;
    v.lowC = st_.lowC; v.highC = st_.highC;
  } else if (st_.hasTarget) {
    v.single = true; v.hasTarget = true;
    v.targetC = st_.targetC;
  }
  v.pending = sp_.active || md_.active;
  v.note = noteActive_ ? "Thermostat did not take the change" : "";
  if (now.epoch != 0 && st_.reported != 0 && now.epoch >= st_.reported) {
    v.thermAgeS = now.epoch - st_.reported;
  }
  return v;
}

LegacySetpoints legacySetpoints(const View& v, float minDeltaC) {
  if (!(minDeltaC > 0.0f)) minDeltaC = 1.0f;
  if (!v.hasTarget) return {20.0f, 20.0f + minDeltaC};
  if (!v.single) return {v.lowC, v.highC};
  if (v.mode == Mode::kCool) return {v.targetC - minDeltaC, v.targetC};
  return {v.targetC, v.targetC + minDeltaC};
}

}  // namespace thermostat_mirror
