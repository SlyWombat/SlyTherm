// ThermostatMirror.h — dashboard mode's view of a thermostat that SOMETHING
// ELSE owns (design: issue #234, epic #233).
//
// In dashboard mode SlyTherm is not the thermostat. Home Assistant exposes a
// real one as a `climate` entity and a small blueprint bridges it onto MQTT:
//
//   DOWN  slytherm/bridge/state   (retained; on change + once a minute)
//     {"v":1,"ts":1798137000,"ok":true,
//      "mode":"heat","modes":["off","heat","cool"],"action":"idle",
//      "targetC":20.0,"lowC":null,"highC":null,
//      "currentC":20.4,"rh":43,"minC":10,"maxC":28,
//      "reported":1798136990,
//      "heatSource":"Gas","tariff":"Mid-Peak","price":0.146,"outdoorC":9.4}
//   UP    slytherm/bridge/cmd     (not retained)
//     {"type":"setpoint","targetC":20.5}
//     {"type":"setpoint","lowC":20.0,"highC":24.0}
//     {"type":"mode","mode":"heat"}
//
// The thermostat owns the setpoint. This class never holds truth: it mirrors
// the last bridge state, and between a tap and the thermostat's confirmation
// it shows the requested value as PENDING. There is no acknowledgement
// message — the only confirmation that counts is the thermostat's own state
// coming back. No confirmation in time and the view reverts, with a note.
//
// Pure C++17, no Arduino deps, host-tested (test/test_thermostat_mirror).
// Durations use a wrapping uint32 millisecond clock; ages use unix seconds.
// Both travel together in a Now, so every decision sees the same instant.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace thermostat_mirror {

enum class Mode : uint8_t { kOff, kHeat, kCool, kHeatCool, kOther };
enum class Action : uint8_t { kIdle, kHeating, kCooling, kFan, kOff, kOther };

// Which modes the thermostat offers (bit per Mode; kOther never offered).
constexpr uint8_t kModeBitOff      = 1u << 0;
constexpr uint8_t kModeBitHeat     = 1u << 1;
constexpr uint8_t kModeBitCool     = 1u << 2;
constexpr uint8_t kModeBitHeatCool = 1u << 3;
uint8_t modeBit(Mode m);          // 0 for kOther
const char* toString(Mode m);     // wire strings; kOther -> "other"
const char* toString(Action a);

constexpr size_t kLabelLen = 16;  // heat source / tariff display texts

// One decoded slytherm/bridge/state message.
struct BridgeState {
  uint32_t ts = 0;          // unix seconds when Home Assistant published
  bool     ok = false;      // false: the thermostat entity is unavailable
  Mode     mode = Mode::kOff;
  uint8_t  modesMask = 0;
  Action   action = Action::kIdle;
  bool  hasTarget = false;  float targetC = 0.0f;              // single target
  bool  hasRange = false;   float lowC = 0.0f, highC = 0.0f;   // two-setpoint mode
  bool  hasCurrent = false; float currentC = 0.0f;             // the thermostat's own reading
  bool  hasRh = false;      float rh = 0.0f;
  float minC = 5.0f, maxC = 35.0f;
  uint32_t reported = 0;    // unix seconds the integration last heard from it; 0 = unknown
  char  heatSource[kLabelLen] = {};
  char  tariff[kLabelLen] = {};
  bool  hasPrice = false;   float price = 0.0f;
  bool  hasOutdoor = false; float outdoorC = 0.0f;
};

// Strict on what the panels act on (v, ts, ok, and mode/modes when ok);
// everything else is optional. JSON null counts as absent. Any malformed
// required field rejects the whole message — the mirror must never show a
// half-parsed thermostat. Label texts are reduced to printable ASCII.
bool parseBridgeStateJson(const char* json, BridgeState& out);

std::string cmdSetpointJson(float targetC);
std::string cmdRangeJson(float lowC, float highC);
std::string cmdModeJson(Mode m);  // "" for kOther

enum class Link : uint8_t {
  kNeverSeen,  // no bridge state yet (blueprint not applied, or broker just connected)
  kOk,
  kHaDown,     // the once-a-minute heartbeat stopped
  kThermDown,  // Home Assistant is up but the thermostat entity is unavailable
};
const char* toString(Link l);  // "none" | "ok" | "ha_down" | "therm_down"

enum class Refusal : uint8_t {
  kNone,
  kLinkDown,     // nothing to send it to: say so, do not pretend
  kUnsupported,  // a mode the thermostat does not list, or no such setpoint in this mode
};

struct Config {
  uint32_t coalesceMs = 1500;           // quiet time after the last tap before sending
  uint32_t confirmTimeoutMs = 90000;    // tap-to-confirmation budget (measure on site, #234)
  uint32_t heartbeatTimeoutMs = 150000; // 2.5 missed once-a-minute publishes
  uint32_t noteHoldMs = 60000;          // how long a revert note stays up
  float    confirmTolC = 0.25f;
};

constexpr uint32_t kAgeUnknown = 0xFFFFFFFFu;

struct Now {
  uint32_t ms = 0;     // wrapping monotonic milliseconds
  uint32_t epoch = 0;  // unix seconds; 0 = clock not set yet
};

// What the panels render. Setpoints are the REQUESTED values while pending.
struct View {
  Link    link = Link::kNeverSeen;
  Mode    mode = Mode::kOff;
  uint8_t modesMask = 0;
  Action  action = Action::kIdle;
  bool    single = true;       // one target, not a low/high pair
  bool    hasTarget = false;   // false: nothing to show (off with no target, or never seen)
  float   targetC = 0.0f;      // single
  float   lowC = 0.0f, highC = 0.0f;  // pair
  float   minC = 5.0f, maxC = 35.0f;
  bool    pending = false;     // a tap is waiting for the thermostat
  const char* note = "";       // revert message, "" when none
  uint32_t thermAgeS = kAgeUnknown;   // age of the thermostat's last report
};

class ThermostatMirror {
 public:
  explicit ThermostatMirror(const Config& cfg = Config{}) : cfg_(cfg) {}

  // A decoded bridge state arrived.
  void onBridgeState(const BridgeState& s, Now now);

  // A user asked for a change (panel or Remote). Values are clamped to the
  // thermostat's limits. Refused requests change nothing.
  Refusal requestTarget(float targetC, Now now);
  Refusal requestRange(float lowC, float highC, Now now);
  Refusal requestMode(Mode m, Now now);

  // Call every tick. Returns true and fills outJson when a command is due on
  // slytherm/bridge/cmd (taps are coalesced). At most one command per call;
  // call again until it returns false. A request that already matches the
  // thermostat is dropped without sending.
  bool pollCommand(Now now, std::string& outJson);

  // Call every tick: confirmation timeouts and note expiry.
  void tick(Now now);

  Link link(Now now) const;
  View view(Now now) const;
  const BridgeState& last() const { return st_; }
  bool everSeen() const { return seen_; }

 private:
  struct PendingSp {
    bool active = false, sent = false, range = false;
    float a = 0.0f, b = 0.0f;   // target, or low/high
    uint32_t touchedMs = 0, sentMs = 0;
  };
  struct PendingMode {
    bool active = false, sent = false;
    Mode mode = Mode::kOff;
    uint32_t sentMs = 0;
  };
  float clampC(float c) const;
  void raiseNote(Now now);

  Config cfg_;
  BridgeState st_;
  bool seen_ = false;
  uint32_t lastRxMs_ = 0;
  PendingSp sp_;
  PendingMode md_;
  bool noteActive_ = false;
  uint32_t noteSinceMs_ = 0;
};

// The panel contract (slytherm/remote/state) has always carried a heat and a
// cool setpoint. With a single target, the side that matches the mode carries
// it and the other sits a deadband away, so a Remote on older firmware still
// shows the right number on the side that matters.
struct LegacySetpoints { float heatC; float coolC; };
LegacySetpoints legacySetpoints(const View& v, float minDeltaC);

}  // namespace thermostat_mirror
