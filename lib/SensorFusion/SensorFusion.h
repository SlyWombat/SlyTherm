// SensorFusion.h — multi-sensor indoor temperature fusion (docs/04 §4, docs/06).
//
// Occupancy-weighted "follow me" fusion of remote (HA/MQTT) sensors with the
// local DS18B20 as a flagged fallback. Per-sensor health gates (staleness,
// range, stuck-value, outlier-vs-median) are all mandatory per docs/04 §4.
//
// Fallback ladder: fused remotes -> single remaining remote -> local sensor
// (DEGRADED — caller must bound setpoints and disable cooling per the
// kDegraded* constants in DettsonConfig.h) -> coast on the last good output
// for <= kFusionCoastMaxS (#153: flagged `coasting`; bridges brief telemetry
// gaps / stuck-window trips without a safety stop) -> nothing valid (caller
// goes to no-demand). Boot state is invalid/no-demand until real updates
// arrive — there is no last-good to coast on at boot.
//
// Pure C++17, no Arduino. Time is injected as uint32_t nowS.

#pragma once
#include <cstddef>
#include <cstdint>

#include "DettsonConfig.h"

#ifndef SLYTHERM_FUSION_MAX_SENSORS
#define SLYTHERM_FUSION_MAX_SENSORS 8
#endif

namespace dettson {

enum class Occupancy : uint8_t { kUnknown = 0, kVacant = 1, kOccupied = 2 };

enum class SourceTier : uint8_t {
  kNone = 0,         // nothing valid -> caller must drop to no-demand
  kFusedRemotes,     // >=2 healthy remote participants
  kSingleRemote,     // exactly 1 healthy remote
  kLocalDegraded,    // local fallback only — DEGRADED mode (docs/04 §4)
};

// Alarm bits, also used as per-sensor fault flags in SensorStatus.
enum FusionAlarm : uint16_t {
  kAlarmStale         = 1u << 0,
  kAlarmRange         = 1u << 1,  // out of [kSensorRangeMinC, kSensorRangeMaxC] or NaN
  kAlarmStuck         = 1u << 2,  // implausibly flat: bit-identical past the suspect
                                  // window while peers moved, or past the absolute
                                  // ceiling (#153 redesign — flat != stuck)
  kAlarmOutlier       = 1u << 3,  // > outlier threshold from live-participant median
  kAlarmLocalDisagree = 1u << 4,  // local vs fused aggregate > kDs18b20DisagreeAlarmC
  kAlarmDegraded      = 1u << 5,  // running on the local fallback alone
  kAlarmAllBad        = 1u << 6,  // no valid source at all
  kAlarmCoasting      = 1u << 7,  // bridging an all-bad gap on last-good (#153)
};

struct FusedTemp {
  float value = 0.0f;     // meaningful only when valid
  bool valid = false;
  bool degraded = false;  // true iff tier == kLocalDegraded
  // #153: valid==true but every source is momentarily bad — value is the
  // last good output, held for at most kFusionCoastMaxS (tier/degraded are
  // carried from the last good evaluation). Callers needing live-only truth
  // (none today) can check this; safety consumers treat it as valid.
  bool coasting = false;
  SourceTier tier = SourceTier::kNone;
  uint16_t alarms = 0;    // FusionAlarm bits observed this evaluation
};

// Presence (issue #88): sticky home/away derived from HA's REPORTED last_seen
// timestamp, NOT the short motion window and NOT temp staleness. The system is
// Present while ANY presence sensor was seen within kPresenceAwayS, then follows
// the most-recently-seen room; once every sensor's last_seen is older than the
// window it goes Away ("Nobody home"). Seeded on boot from HA's retained
// presence topic so a reboot with people home shows Present immediately.
//
// Factored: presence() delegates to presenceWithin(window) over a per-sensor
// last_seen ledger. The night Sleep state (issue #90, lib/SleepState) reuses
// the same ledger: while asleep the away countdown is frozen by re-evaluating
// presenceWithin(kPresenceAwayS + SleepState::awayCreditS(...)).
constexpr uint32_t kPresenceAwayS = 3u * 3600u;  // 3 h across ALL presence sensors

struct PresenceState {
  bool     present      = false;         // someone seen within the window
  bool     anyReporting = false;         // >=1 presence sensor has ever reported
  bool     everSeen     = false;         // >=1 sensor has ever been placed in time
  uint8_t  dominantId   = 0xFF;          // most-recently-seen room (0xFF = none)
  uint32_t lastSeenAgeS = 0xFFFFFFFFu;   // age of the newest last_seen across all
};

struct SensorStatus {
  bool registered = false;
  bool live = false;       // passed all health gates at the last fusedTemp()
  bool participating = false;
  bool hasTemp = false;
  float tempC = 0.0f;      // corrected (offset applied) last value; valid iff hasTemp
  uint32_t ageS = 0;       // UINT32_MAX if never updated
  uint16_t faults = 0;     // FusionAlarm bits for this sensor (last evaluation)
  float offsetC = 0.0f;    // active calibration offset (docs/07 G6)
  bool occupied = false;   // occupied within the occupancy window ("present now")
  bool everOccupied = false;
  uint32_t lastOccAgeS = 0xFFFFFFFFu;  // seconds since last occupied (max = never)
  float weight = 1.0f;     // current occupancy weight = influence on the fusion
};

// Bounds documented in docs/05 defaults table but not (yet) named in
// DettsonConfig.h — module-local until promoted to the shared contract.
constexpr uint32_t kSensorMaxAgeMinS    = 180;
constexpr uint32_t kSensorMaxAgeMaxS    = 900;
// #153: flatness SUSPECT window — past this the sensor is only declared stuck
// if a majority of comparable peers moved >= kStuckPeerDeltaC since its last
// change (or, peerless, past kStuckCeilingS). See DettsonConfig.h for the
// field derivation. Staleness (no messages arriving) is a separate gate.
constexpr uint32_t kStuckWindowDefaultS = 3600;
constexpr uint32_t kStuckWindowMinS     = 300;

class SensorFusion {
 public:
  static constexpr size_t kMaxSensors = SLYTHERM_FUSION_MAX_SENSORS;
  static_assert(SLYTHERM_FUSION_MAX_SENSORS >= 2 && SLYTHERM_FUSION_MAX_SENSORS <= 16,
                "participant mask is 16-bit");

  // Registration / roster (docs/06 retained sensor roster). Returns false on
  // duplicate id or full table. maxAgeS is clamped to [180, 900].
  bool registerSensor(uint8_t id, bool isLocal = false, bool participating = true,
                      uint32_t maxAgeS = kSensorMaxAgeS);
  bool setParticipating(uint8_t id, bool participating);
  bool setSensorMaxAgeS(uint8_t id, uint32_t maxAgeS);

  // Calibration offset (docs/07 G6), clamped to ±kSensorOffsetMaxC; applies
  // to the local fallback sensor too. Corrected values feed every health gate
  // and the fusion mean; a change routes through the slew limit (no output
  // step) and never touches the stuck-value window. Non-finite is rejected.
  bool setSensorOffsetC(uint8_t id, float offsetC);

  // Feed a sample. occ = kUnknown for sensors without occupancy (e.g. local
  // DS18B20). Returns false for an unregistered id (caller should alarm).
  // Out-of-range/NaN samples are stored and rejected at evaluation time.
  bool update(uint8_t id, float tempC, Occupancy occ, uint32_t nowS);

  // Evaluate health, fuse, smooth, slew-limit. Call periodically (~1-60 s).
  FusedTemp fusedTemp(uint32_t nowS);

  // Feed HA-reported presence (issue #88). `occupied` is HA's current state;
  // `lastSeenS` is when this sensor last detected presence expressed in the SAME
  // monotonic timebase as nowS (the caller converts HA's unix last_seen with the
  // wall clock). `hasLastSeen` is false when the timestamp is unknown (no wall
  // clock yet): an occupied sample then counts as "seen now"; a vacant one is
  // recorded as reporting-but-not-placed. Independent of update()/motion window
  // and of temp maxAgeS. No-op for an unregistered id.
  void updatePresence(uint8_t id, bool occupied, uint32_t lastSeenS,
                      bool hasLastSeen, uint32_t nowS);

  // Overall presence right now (Present within kPresenceAwayS; most-recently-seen
  // room; anyReporting distinguishes "no sensor reporting" from "nobody home").
  PresenceState presence(uint32_t nowS) const;

  // Presence over an arbitrary window — the same ledger with a caller-chosen
  // horizon. Used by the Sleep state (issue #90) to freeze the away countdown
  // overnight: presenceWithin(kPresenceAwayS + awayCredit). Pure read.
  PresenceState presenceWithin(uint32_t windowS, uint32_t nowS) const;

  SensorStatus status(uint8_t id, uint32_t nowS) const;

  // Id of the sensor with the greatest current influence on the fused value
  // (top occupancy weight among live, non-local participants) — the "driving"
  // sensor for the ambient screen. 0xFF if none (local-only / all bad).
  uint8_t dominantParticipant() const;

  // #153 coast plausibility: a candidate last-good value must sit inside the
  // existing sensor range gate to be worth coasting on. Pure; the band is the
  // same one every live sample already passed, so this is defense-in-depth
  // against state corruption, exposed for direct unit testing.
  static bool coastPlausible(float v);

  // Runtime tunables, clamped to the documented ranges.
  void setCoastMaxS(uint32_t s);            // [0 (disable), 600] (#153)
  void setWeightRampTauS(uint32_t tauS);    // [kWeightRampTauMinS, kWeightRampTauMaxS]
  void setSmoothingTauS(uint32_t tauS);     // [kFusionSmoothingTauMinS, kFusionSmoothingTauMaxS]
  void setOccupancyWindowS(uint32_t windowS);
  void setStuckWindowS(uint32_t windowS);   // >= kStuckWindowMinS (flat-suspect window)
  void setStuckPeerDeltaC(float c);         // [0.2, 5.0] peer disagreement threshold (#153)
  void setStuckCeilingS(uint32_t s);        // >= kStuckWindowMinS; peerless/absolute limit (#153)
  void setSlewCPerMin(float cPerMin);
  // A display has no furnace to protect: when the set of sources changes
  // (a room joins or leaves, or the local fallback hands over), show the new
  // fusion at once instead of creeping to it at the slew limit. Off by
  // default: a controller wants the slew.
  void setSnapOnSetChange(bool on) { snapOnSetChange_ = on; }
  void setOccupiedWeight(float w);          // >= 1.0
  void setOutlierC(float c);
  void setLocalDisagreeAlarmC(float c);

 private:
  struct Slot {
    bool used = false;
    uint8_t id = 0;
    bool isLocal = false;
    bool participating = true;
    uint32_t maxAgeS = kSensorMaxAgeS;
    float offsetC = 0.0f;

    bool hasUpdate = false;
    float tempC = 0.0f;
    uint32_t lastUpdateS = 0;

    bool everOccupied = false;
    uint32_t lastOccS = 0;
    float weight = 1.0f;  // ramped occupancy weight

    float lastDistinctTempC = 0.0f;  // stuck-value tracking
    uint32_t lastChangeS = 0;
    // #153: RAW peer values captured when this sensor's current flat run began
    // (indexed by slot). Peer movement since then is judged raw-vs-raw so an
    // offset edit can neither trip nor mask the detector (docs/07 G6).
    float peerSnapC[kMaxSensors] = {};
    uint16_t peerSnapMask = 0;       // bit j set = slot j had reported at snapshot time

    bool live = false;    // last-evaluation result
    uint16_t faults = 0;

    // Presence ledger (issue #88): HA last_seen based, sticky, decoupled from
    // the occupancy weight (lastOccS) and from temp staleness (maxAgeS).
    bool presenceReported = false;   // any presence message received (occupied or vacant)
    bool presenceSeen = false;       // ever placed a real last_seen in the timebase
    uint32_t lastSeenS = 0;          // monotonic time of the most recent presence
    bool occupiedState = false;      // HA's last reported occupied flag

    float correctedC() const { return tempC + offsetC; }
  };

  Slot* find(uint8_t id);
  const Slot* find(uint8_t id) const;
  bool peersMovedMajority(const Slot& s, uint32_t nowS) const;  // #153 stuck evidence

  Slot slots_[kMaxSensors];

  // Tunables (defaults from DettsonConfig.h).
  float outlierC_           = kSensorOutlierC;
  float occupiedWeight_     = kOccupiedWeight;
  uint32_t occupancyWindowS_= kOccupancyWindowS;
  uint32_t weightRampTauS_  = kWeightRampTauMinS;
  uint32_t smoothingTauS_   = kFusionSmoothingTauMinS;
  float slewCPerMin_        = kFusionSlewCPerMin;
  float localDisagreeC_     = kDs18b20DisagreeAlarmC;
  uint32_t stuckWindowS_    = kStuckWindowDefaultS;
  float    stuckPeerDeltaC_ = kStuckPeerDeltaC;  // #153 peer disagreement threshold
  uint32_t stuckCeilingS_   = kStuckCeilingS;    // #153 absolute / peerless ceiling
  uint32_t coastMaxS_       = kFusionCoastMaxS;  // #153; 0 disables

  // Fusion state.
  bool hasTime_ = false;
  uint32_t lastNowS_ = 0;
  bool hasOutput_ = false;   // false at boot and after any all-bad interval
  float ema_ = 0.0f;
  float output_ = 0.0f;
  bool snapOnSetChange_ = false;
  bool slewActive_ = false;  // engaged on participant-set change, released on catch-up
  uint16_t lastMask_ = 0;
  // #153 coast anchors: time/tier of the last GOOD (non-coasting) evaluation.
  uint32_t lastGoodS_ = 0;
  SourceTier lastGoodTier_ = SourceTier::kNone;
};

}  // namespace dettson
