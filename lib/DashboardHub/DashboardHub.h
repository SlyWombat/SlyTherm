// DashboardHub.h — the hub of dashboard mode, minus the hardware (#234, #235).
//
// In dashboard mode the controller board does not run a furnace. It is a hub:
//   - room sensors in  -> fused house temperature, participation, presence
//   - the thermostat bridge in (lib/ThermostatMirror) -> what the panels show
//   - taps from its own panel and from Remotes -> commands to the bridge
//   - out: the panel contract (slytherm/remote/state and friends) and a few
//     Home Assistant sensors. Never a climate entity.
//
// This class is everything that can be decided without Wi-Fi, a display or
// flash: messages in, messages out, and a fill of the panel model. The
// firmware glue (src/main_dashboard.cpp) only moves bytes. Pure C++17, no
// Arduino deps, host-tested end to end (test/test_dashboard_hub).
//
// Not thread-safe: the glue calls it from one task.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "HaMqtt.h"
#include "SensorCalibration.h"
#include "SensorFusion.h"
#include "SensorParticipation.h"
#include "ThermostatMirror.h"
#include "UiModel.h"

namespace dashboard_hub {

constexpr size_t kSlots = dettson::SensorFusion::kMaxSensors;  // 0 = local, 1.. = rooms
constexpr size_t kNameLen = 24;

struct Clock {
  uint32_t ms = 0;     // wrapping monotonic milliseconds
  uint32_t s = 0;      // monotonic seconds (fusion timebase)
  uint32_t epoch = 0;  // unix seconds; 0 = not set yet
};

struct OutMsg {
  std::string topic;
  std::string payload;
  bool retain = false;
};

// Alarm codes shown on the panels (UiModel::pushAlarm / the echo's alarm texts).
constexpr uint16_t kAlarmHaDown    = 0x4801;
constexpr uint16_t kAlarmThermDown = 0x4802;
constexpr uint16_t kAlarmNoBridge  = 0x4803;

struct Config {
  thermostat_mirror::Config mirror;
  float    minSetpointDeltaC = dettson::kMinSetpointDeltaC;
  uint32_t heartbeatS = 30;      // full republish cadence
  uint32_t noBridgeAfterS = 180; // "bridge not set up" only after this long without one
};

class Hub {
 public:
  explicit Hub(const Config& cfg = Config{});

  // ---- identity (for slytherm/controller/status) ----
  void setIdentity(const std::string& cid, const std::string& version);

  // ---- persistence: the glue loads these at boot and saves on the flags ----
  dettson::SensorParticipation& participation() { return participation_; }
  dettson::SensorCalibration& calibration() { return calibration_; }
  bool takeParticipationDirty() { const bool d = partDirty_; partDirty_ = false; return d; }
  bool takeCalibrationDirty() { const bool d = calDirty_; calDirty_ = false; return d; }

  // ---- MQTT ----
  static const std::vector<std::string>& subscriptions();
  // The broker connection came up: status, discovery, cleanup of the old
  // thermostat's entities, and a full republish.
  void onConnect(Clock now);
  // Returns true when the topic was one of the hub's.
  bool onMessage(const char* topic, const char* payload, Clock now);
  bool popOut(OutMsg& out);
  size_t pendingOut() const { return out_.size(); }

  // ---- this board's own panel ----
  // Returns false for an intent the hub does not own (OTA check/apply): the
  // glue handles those.
  bool onPanelIntent(const dettson::ui::UiIntent& it, Clock now);
  // The Rooms screen's participation switch; `name` is an id or display name.
  void toggleParticipation(const char* name, Clock now);
  // The on-board sensor (fusion slot 0), if the board has one.
  void feedLocal(float tempC, Clock now);

  // ---- 1 Hz ----
  void tick(Clock now);
  // Push everything the panel renders into the model (caller holds its lock).
  void fillModel(dettson::ui::UiModel& m, Clock now);

  // ---- for tests and diagnostics ----
  const thermostat_mirror::ThermostatMirror& mirror() const { return mirror_; }
  dettson::FusedTemp fused() const { return fused_; }
  size_t roomCount() const;

 private:
  struct Slot {
    bool used = false;
    char name[kNameLen] = {};   // wire id
    char disp[kNameLen] = {};   // display label ("" = use the id)
    bool inRoster = false;
    bool participating = true;
    bool hasMaxAge = false;
    uint32_t maxAgeS = 0;
    float offsetC = 0.0f;
    bool lastOcc = false;
  };
  struct Dedupe { bool used = false; char id[kNameLen] = {}; uint32_t lastId = 0; };

  uint8_t findSlot(const char* name) const;       // id or display name; 0xFF = none
  uint8_t findOrAddSlot(const char* id);          // 0 = table full
  void applyRosterToFusion();
  void setParticipation(uint8_t idx, bool on);
  bool remoteIntentIsDuplicate(const char* remoteId, uint32_t id);

  void handleRoster(const char* json);
  void handleSensor(const char* id, const char* leaf, const char* payload, Clock now);
  void handleSensorCmd(const char* id, const char* leaf, const char* payload);
  void handleRemoteIntent(const char* remoteId, const char* payload, Clock now);
  void requestSetpoints(float heatC, float coolC, Clock now);
  void requestMode(dettson::hamqtt::Mode m, Clock now);

  thermostat_mirror::Now mnow(Clock c) const { thermostat_mirror::Now n; n.ms = c.ms; n.epoch = c.epoch; return n; }
  void pub(const std::string& topic, const std::string& payload, bool retain);
  void pubOnChange(std::string& last, const char* topic, const std::string& payload,
                   bool retain, bool force);
  void publishDiscovery();
  void publishState(Clock now, bool force);
  std::string echoJson(Clock now) const;
  std::string fusionJson() const;
  std::string roomsJson(Clock now) const;
  bool fresh(size_t slot, const dettson::SensorStatus& st) const;
  uint8_t activeAlarms(Clock now, const char** a1, const char** a2, uint16_t* c1, uint16_t* c2) const;

  Config cfg_;
  std::string cid_, version_;
  dettson::SensorFusion fusion_;
  dettson::SensorParticipation participation_;
  dettson::SensorCalibration calibration_;
  thermostat_mirror::ThermostatMirror mirror_;
  Slot slots_[kSlots];
  Dedupe dedupe_[8];
  dettson::FusedTemp fused_;
  bool localFed_ = false;
  bool partDirty_ = false, calDirty_ = false;
  bool partEchoDirty_ = false, discoveryDirty_ = false;
  bool connected_ = false;
  uint32_t bootS_ = 0; bool bootSet_ = false;
  uint32_t lastHeartbeatS_ = 0;
  bool echoAgain_ = false; uint32_t echoAgainAtMs_ = 0;
  std::string lastEcho_, lastFusion_, lastRooms_, lastLink_, lastOutdoor_;
  std::deque<OutMsg> out_;
};

}  // namespace dashboard_hub
