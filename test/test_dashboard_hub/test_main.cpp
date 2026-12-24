// End-to-end tests of the dashboard-mode hub core (#234, #235): messages in,
// messages out, and the panel model, with no hardware.
#include <unity.h>

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "DashboardHub.h"
#include "RemoteLink.h"

using namespace dashboard_hub;
namespace ui = dettson::ui;

void setUp() {}
void tearDown() {}

static const uint32_t kEpoch0 = 1798137000u;

static Clock at(uint32_t s, uint32_t msExtra = 0) {
  Clock c;
  c.s = s;
  c.ms = s * 1000u + msExtra;
  c.epoch = kEpoch0 + s;
  return c;
}

struct Outbox {
  std::map<std::string, std::string> last;     // topic -> last payload
  std::map<std::string, int> count;
  std::map<std::string, bool> retained;
  std::vector<std::string> order;
  void drain(Hub& h) {
    OutMsg m;
    while (h.popOut(m)) {
      last[m.topic] = m.payload;
      ++count[m.topic];
      retained[m.topic] = m.retain;
      order.push_back(m.topic);
    }
  }
  bool has(const char* t) const { return last.count(t) != 0; }
  const std::string& get(const char* t) { return last[t]; }
  void clear() { last.clear(); count.clear(); retained.clear(); order.clear(); }
};

static std::string bridge(uint32_t s, const char* mode, float target, bool ok = true,
                          const char* action = "idle") {
  char b[512];
  snprintf(b, sizeof(b),
           "{\"v\":1,\"ts\":%lu,\"ok\":%s,\"mode\":\"%s\",\"modes\":[\"heat\",\"off\",\"cool\"],"
           "\"action\":\"%s\",\"targetC\":%.1f,\"lowC\":null,\"highC\":null,\"currentC\":20.4,"
           "\"rh\":43,\"minC\":5.0,\"maxC\":30.0,\"reported\":%lu,\"heatSource\":\"Gas\","
           "\"tariff\":\"Mid-Peak\",\"price\":0.146,\"outdoorC\":9.4}",
           static_cast<unsigned long>(kEpoch0 + s), ok ? "true" : "false", mode, action,
           static_cast<double>(target), static_cast<unsigned long>(kEpoch0 + s - 10));
  return b;
}

static const char* kRoster =
    "{\"sensors\":[{\"id\":\"living\",\"name\":\"Living Room\",\"max_age_s\":900},"
    "{\"id\":\"basement\",\"name\":\"Basement\",\"max_age_s\":900},"
    "{\"id\":\"dining\",\"name\":\"Dining Room\",\"max_age_s\":900},"
    "{\"id\":\"bedroom\",\"name\":\"Bedroom\",\"max_age_s\":900}]}";

static void feedRooms(Hub& h, uint32_t s, float living = 20.4f, float basement = 20.0f,
                      float dining = 19.7f, float bedroom = 17.7f) {
  char b[64];
  snprintf(b, sizeof(b), "{\"temp\":%.2f,\"occ\":true}", static_cast<double>(living));
  TEST_ASSERT_TRUE(h.onMessage("slytherm/sensors/living/state", b, at(s)));
  snprintf(b, sizeof(b), "{\"temp\":%.2f}", static_cast<double>(basement));
  h.onMessage("slytherm/sensors/basement/state", b, at(s));
  snprintf(b, sizeof(b), "{\"temp\":%.2f}", static_cast<double>(dining));
  h.onMessage("slytherm/sensors/dining/state", b, at(s));
  snprintf(b, sizeof(b), "{\"temp\":%.2f}", static_cast<double>(bedroom));
  h.onMessage("slytherm/sensors/bedroom/state", b, at(s));
}

// A hub that is connected, has its rooms and a thermostat in heat at 20.
static void bringUp(Hub& h, Outbox& ob, uint32_t s = 10) {
  h.setIdentity("8d82f4", "1.5.0");
  h.onConnect(at(s));
  h.onMessage("slytherm/config/sensors", kRoster, at(s));
  feedRooms(h, s);
  h.onMessage("slytherm/bridge/state", bridge(s, "heat", 20.0f).c_str(), at(s));
  h.tick(at(s));
  ob.drain(h);
}

static remote_link::ControllerEcho echoOf(Outbox& ob) {
  remote_link::ControllerEcho e;
  TEST_ASSERT_TRUE(ob.has("slytherm/remote/state"));
  TEST_ASSERT_TRUE_MESSAGE(remote_link::parseRemoteStateJson(ob.get("slytherm/remote/state").c_str(), e),
                           ob.get("slytherm/remote/state").c_str());
  return e;
}

// ---------------------------------------------------------------- connect

static void test_connect_announces_and_retires_the_old_thermostat() {
  Hub h;
  Outbox ob;
  h.setIdentity("8d82f4", "1.5.0");
  h.onConnect(at(5));
  ob.drain(h);
  TEST_ASSERT_EQUAL_STRING("online", ob.get("slytherm/availability").c_str());
  TEST_ASSERT_TRUE(ob.retained["slytherm/availability"]);
  TEST_ASSERT_TRUE(ob.get("slytherm/controller/status").find("\"cid\":\"8d82f4\"") != std::string::npos);
  // the cutover: the old climate entity and furnace sensors are cleared
  TEST_ASSERT_TRUE(ob.has("homeassistant/climate/slytherm/hvac/config"));
  TEST_ASSERT_EQUAL_STRING("", ob.get("homeassistant/climate/slytherm/hvac/config").c_str());
  TEST_ASSERT_TRUE(ob.retained["homeassistant/climate/slytherm/hvac/config"]);
  TEST_ASSERT_EQUAL_STRING("", ob.get("homeassistant/sensor/slytherm/modulation/config").c_str());
  TEST_ASSERT_EQUAL_STRING("", ob.get("homeassistant/switch/slytherm/em_heat/config").c_str());
  // and the hub's own sensors are announced; no climate entity among them
  TEST_ASSERT_TRUE(ob.get("homeassistant/sensor/slytherm/house_temp/config").size() > 20);
  TEST_ASSERT_TRUE(ob.get("homeassistant/sensor/slytherm/rooms_spread/config").size() > 20);
  for (const auto& kv : ob.last) {
    if (kv.first.find("homeassistant/climate/") == 0) TEST_ASSERT_EQUAL_STRING("", kv.second.c_str());
  }
  // a panel must never be left without an echo, even before any thermostat
  remote_link::ControllerEcho e = echoOf(ob);
  TEST_ASSERT_TRUE(e.dash.present);
  TEST_ASSERT_FALSE(e.dash.hasTarget);
  TEST_ASSERT_EQUAL(static_cast<int>(remote_link::ThermLink::kNone), static_cast<int>(e.dash.link));
}

static void test_subscriptions_cover_what_the_hub_handles() {
  const std::vector<std::string>& s = Hub::subscriptions();
  auto has = [&s](const char* t) { for (const auto& x : s) if (x == t) return true; return false; };
  TEST_ASSERT_TRUE(has("slytherm/bridge/state"));
  TEST_ASSERT_TRUE(has("slytherm/config/sensors"));
  TEST_ASSERT_TRUE(has("slytherm/sensors/+/state"));
  TEST_ASSERT_TRUE(has("slytherm/remote/+/intent"));
  Hub h;
  TEST_ASSERT_FALSE(h.onMessage("slytherm/cmd/mode", "heat", at(1)));   // not the hub's any more
  TEST_ASSERT_FALSE(h.onMessage("zigbee2mqtt/thing", "{}", at(1)));
}

// ------------------------------------------------------------------ rooms

static void test_rooms_are_fused_and_summarised() {
  Hub h;
  Outbox ob;
  bringUp(h, ob);
  TEST_ASSERT_EQUAL_UINT(4, h.roomCount());
  TEST_ASSERT_TRUE(h.fused().valid);
  TEST_ASSERT_FLOAT_WITHIN(1.5f, 19.5f, h.fused().value);

  TEST_ASSERT_EQUAL_STRING(
      "{\"n\":4,\"spread\":2.7,\"coldest\":\"bedroom\",\"coldestC\":17.7,"
      "\"warmest\":\"living\",\"warmestC\":20.4,\"targetC\":20.0}",
      ob.get("slytherm/state/rooms").c_str());
  TEST_ASSERT_TRUE(ob.retained["slytherm/state/rooms"]);
  TEST_ASSERT_TRUE(ob.get("slytherm/state/fusion").find("\"participants\":[\"living\",\"basement\",\"dining\",\"bedroom\"]") != std::string::npos);
  TEST_ASSERT_TRUE(ob.get("slytherm/state/fusion").find("\"dominant\":\"living\"") != std::string::npos);
  TEST_ASSERT_TRUE(ob.has("homeassistant/sensor/slytherm/sensor_bedroom_age/config"));

  ui::UiModel m;
  h.fillModel(m, at(10));
  const ui::DisplayState& s = m.state();
  TEST_ASSERT_EQUAL_UINT8(4, s.sensorCount);
  TEST_ASSERT_EQUAL_STRING("Living Room", s.sensors[0].name);   // friendly names on the panel
  TEST_ASSERT_EQUAL_STRING("Bedroom", s.sensors[3].name);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 17.7f, s.sensors[3].tempC);
  TEST_ASSERT_TRUE(s.sensors[3].healthy);
  TEST_ASSERT_TRUE(s.sensors[3].participating);
  TEST_ASSERT_TRUE(s.sensors[0].occupied);
  TEST_ASSERT_TRUE(s.fusedTempValid);
  TEST_ASSERT_FALSE(s.hasBus);
  TEST_ASSERT_TRUE(s.presence.valid);
  TEST_ASSERT_TRUE(s.presence.present);
}

static void test_a_stale_room_drops_out_of_the_summary() {
  Hub h;
  Outbox ob;
  bringUp(h, ob);
  // everyone but the bedroom keeps reporting for 20 minutes (max age 900 s)
  for (uint32_t s = 40; s <= 1210; s += 30) {
    h.onMessage("slytherm/sensors/living/state", "{\"temp\":20.4}", at(s));
    h.onMessage("slytherm/sensors/basement/state", "{\"temp\":20.0}", at(s));
    h.onMessage("slytherm/sensors/dining/state", "{\"temp\":19.7}", at(s));
    h.onMessage("slytherm/bridge/state", bridge(s, "heat", 20.0f).c_str(), at(s));
    h.tick(at(s));
  }
  ob.drain(h);
  TEST_ASSERT_EQUAL_STRING(
      "{\"n\":3,\"spread\":0.7,\"coldest\":\"dining\",\"coldestC\":19.7,"
      "\"warmest\":\"living\",\"warmestC\":20.4,\"targetC\":20.0}",
      ob.get("slytherm/state/rooms").c_str());
  ui::UiModel m;
  h.fillModel(m, at(1210));
  TEST_ASSERT_FALSE(m.state().sensors[3].healthy);
  TEST_ASSERT_TRUE(m.state().sensors[0].healthy);
}

// The fusion raises no stale flag for a room that is switched out of the
// house temperature; the Rooms screen must still not show its old number.
static void test_a_stale_room_that_is_switched_out_is_still_stale() {
  Hub h;
  Outbox ob;
  bringUp(h, ob);
  h.toggleParticipation("bedroom", at(11));
  ui::UiModel m;
  h.tick(at(11));
  h.fillModel(m, at(11));
  TEST_ASSERT_TRUE(m.state().sensors[3].healthy);
  for (uint32_t s = 40; s <= 1210; s += 30) {
    h.onMessage("slytherm/sensors/living/state", "{\"temp\":20.4}", at(s));
    h.onMessage("slytherm/sensors/basement/state", "{\"temp\":20.0}", at(s));
    h.onMessage("slytherm/sensors/dining/state", "{\"temp\":19.7}", at(s));
    h.tick(at(s));
  }
  ob.drain(h);
  h.fillModel(m, at(1210));
  TEST_ASSERT_FALSE(m.state().sensors[3].healthy);
  TEST_ASSERT_TRUE(ob.get("slytherm/state/rooms").find("\"n\":3") != std::string::npos);
}

static void test_participation_toggle_persists_and_echoes() {
  Hub h;
  Outbox ob;
  bringUp(h, ob);
  ob.clear();
  TEST_ASSERT_FALSE(h.takeParticipationDirty());
  h.toggleParticipation("Bedroom", at(11));          // the panel passes the display name
  TEST_ASSERT_TRUE(h.takeParticipationDirty());
  TEST_ASSERT_FALSE(h.participation().participating("bedroom"));
  h.tick(at(11));
  ob.drain(h);
  TEST_ASSERT_EQUAL_STRING("OFF", ob.get("slytherm/state/sensor/bedroom/participating").c_str());
  TEST_ASSERT_TRUE(ob.retained["slytherm/state/sensor/bedroom/participating"]);
  TEST_ASSERT_TRUE(ob.get("slytherm/state/fusion").find("bedroom") == std::string::npos);
  // the room is still a room: the Rooms summary did not change, so it is not re-sent
  TEST_ASSERT_EQUAL_INT(0, ob.count["slytherm/state/rooms"]);
  ui::UiModel m;
  h.fillModel(m, at(11));
  TEST_ASSERT_FALSE(m.state().sensors[3].participating);

  // a roster replay (reconnect) must not turn it back on
  h.onMessage("slytherm/config/sensors", kRoster, at(12));
  h.fillModel(m, at(12));
  TEST_ASSERT_FALSE(m.state().sensors[3].participating);
  // Home Assistant can set it too, by id
  h.onMessage("slytherm/cmd/sensor/bedroom/participating", "ON", at(13));
  TEST_ASSERT_TRUE(h.takeParticipationDirty());
  h.onMessage("slytherm/cmd/sensor/bedroom/participating", "maybe", at(13));
  h.fillModel(m, at(13));
  TEST_ASSERT_TRUE(m.state().sensors[3].participating);
}

static void test_sensor_offset_is_applied_and_persisted() {
  Hub h;
  Outbox ob;
  bringUp(h, ob);
  h.onMessage("slytherm/cmd/sensor/bedroom/offset", "1.5", at(11));
  TEST_ASSERT_TRUE(h.takeCalibrationDirty());
  TEST_ASSERT_EQUAL_FLOAT(1.5f, h.calibration().offsetFor("bedroom"));
  h.onMessage("slytherm/sensors/bedroom/state", "{\"temp\":17.7}", at(12));
  h.tick(at(12));
  ui::UiModel m;
  h.fillModel(m, at(12));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 19.2f, m.state().sensors[3].tempC);
  h.onMessage("slytherm/cmd/sensor/bedroom/offset", "junk", at(13));
  TEST_ASSERT_FALSE(h.takeCalibrationDirty());
}

static void test_unknown_and_unrostered_sensors_are_ignored() {
  Hub h;
  Outbox ob;
  bringUp(h, ob);
  h.onMessage("slytherm/sensors/garage/state", "{\"temp\":3.0}", at(11));
  h.onMessage("slytherm/sensors/living/state", "not json", at(11));
  h.onMessage("slytherm/sensors//state", "{\"temp\":3.0}", at(11));
  h.tick(at(11));
  TEST_ASSERT_EQUAL_UINT(4, h.roomCount());
  ui::UiModel m;
  h.fillModel(m, at(11));
  TEST_ASSERT_EQUAL_UINT8(4, m.state().sensorCount);
}

// -------------------------------------------------------------- thermostat

static void test_thermostat_is_mirrored_to_panels_and_model() {
  Hub h;
  Outbox ob;
  bringUp(h, ob);
  remote_link::ControllerEcho e = echoOf(ob);
  TEST_ASSERT_TRUE(ob.retained["slytherm/remote/state"]);
  TEST_ASSERT_EQUAL(static_cast<int>(remote_link::Mode::kHeat), static_cast<int>(e.mode));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 20.0f, e.heatC);       // the heat side carries the target
  TEST_ASSERT_TRUE(e.coolC - e.heatC >= 2.7f);           // old Remotes still get a legal pair
  TEST_ASSERT_TRUE(e.fusedTempValid);
  TEST_ASSERT_EQUAL_STRING("idle", e.action.c_str());
  TEST_ASSERT_EQUAL_UINT8(0, e.alarmN);
  TEST_ASSERT_TRUE(e.dash.present);
  TEST_ASSERT_TRUE(e.dash.single);
  TEST_ASSERT_TRUE(e.dash.hasTarget);
  TEST_ASSERT_FALSE(e.dash.pending);
  TEST_ASSERT_EQUAL(static_cast<int>(remote_link::ThermLink::kOk), static_cast<int>(e.dash.link));
  TEST_ASSERT_EQUAL_HEX8(remote_link::kModeBitOff | remote_link::kModeBitHeat | remote_link::kModeBitCool,
                         e.dash.modesMask);
  TEST_ASSERT_EQUAL_STRING("Gas", e.dash.heatSource.c_str());
  TEST_ASSERT_EQUAL_STRING("Mid-Peak", e.dash.tariff.c_str());
  TEST_ASSERT_FLOAT_WITHIN(0.0005f, 0.146f, e.dash.price);
  TEST_ASSERT_EQUAL_UINT32(0, e.dash.thermAgeS);         // 10 s old, shown in whole minutes
  TEST_ASSERT_EQUAL_STRING("ok", ob.get("slytherm/state/therm_link").c_str());
  TEST_ASSERT_EQUAL_STRING("9.4", ob.get("slytherm/state/outdoor_temp").c_str());

  ui::UiModel m;
  h.fillModel(m, at(10));
  const ui::DisplayState& s = m.state();
  TEST_ASSERT_TRUE(s.therm.backed);
  TEST_ASSERT_TRUE(ui::thermCanAdjust(s));
  TEST_ASSERT_EQUAL(static_cast<int>(ui::UserMode::kHeat), static_cast<int>(s.mode));
  TEST_ASSERT_EQUAL_FLOAT(20.0f, ui::thermTargetC(s));
  TEST_ASSERT_EQUAL(static_cast<int>(ui::HvacAction::kIdle), static_cast<int>(s.action));
  TEST_ASSERT_TRUE(s.outdoorValid);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 9.4f, s.outdoorTempC);
  TEST_ASSERT_EQUAL_STRING("Gas", s.therm.heatSource);
  TEST_ASSERT_TRUE(ui::thermOffersMode(s, ui::UserMode::kCool));
  TEST_ASSERT_FALSE(ui::thermOffersMode(s, ui::UserMode::kAuto));
  TEST_ASSERT_EQUAL_UINT8(0, s.alarmCount);

  h.onMessage("slytherm/bridge/state", bridge(40, "heat", 20.0f, true, "heating").c_str(), at(40));
  h.tick(at(40));
  h.fillModel(m, at(40));
  TEST_ASSERT_EQUAL(static_cast<int>(ui::HvacAction::kHeating), static_cast<int>(m.state().action));
}

static void test_panel_tap_goes_out_and_is_confirmed() {
  Hub h;
  Outbox ob;
  bringUp(h, ob);
  ui::UiModel m;
  h.fillModel(m, at(10));
  ob.clear();

  // two taps on the panel's + button, half a second apart
  ui::UiIntent it;
  while (m.popIntent(it)) {}
  m.adjustThermTarget(0.5f);
  TEST_ASSERT_TRUE(m.popIntent(it));
  TEST_ASSERT_TRUE(m.state().therm.pending);              // marked at once, before the hub answers
  TEST_ASSERT_TRUE(h.onPanelIntent(it, at(11)));
  m.adjustThermTarget(0.5f);
  TEST_ASSERT_TRUE(m.popIntent(it));
  TEST_ASSERT_TRUE(h.onPanelIntent(it, at(11, 500)));

  h.tick(at(12));
  ob.drain(h);
  TEST_ASSERT_FALSE(ob.has("slytherm/bridge/cmd"));       // still inside the quiet time
  remote_link::ControllerEcho e = echoOf(ob);
  TEST_ASSERT_TRUE(e.dash.pending);                       // every panel shows the request
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 21.0f, e.heatC);
  h.fillModel(m, at(12));
  TEST_ASSERT_TRUE(m.state().therm.pending);
  TEST_ASSERT_EQUAL_FLOAT(21.0f, ui::thermTargetC(m.state()));

  h.tick(at(13, 100));
  ob.drain(h);
  TEST_ASSERT_EQUAL_INT(1, ob.count["slytherm/bridge/cmd"]);
  TEST_ASSERT_EQUAL_STRING("{\"type\":\"setpoint\",\"targetC\":21.00}", ob.get("slytherm/bridge/cmd").c_str());
  TEST_ASSERT_FALSE(ob.retained["slytherm/bridge/cmd"]);  // a command is never retained

  ob.clear();
  h.onMessage("slytherm/bridge/state", bridge(15, "heat", 21.0f).c_str(), at(15));
  h.tick(at(15));
  ob.drain(h);
  e = echoOf(ob);
  TEST_ASSERT_FALSE(e.dash.pending);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 21.0f, e.heatC);
  TEST_ASSERT_TRUE(ob.get("slytherm/state/rooms").find("\"targetC\":21.0") != std::string::npos);
  h.fillModel(m, at(15));
  TEST_ASSERT_FALSE(m.state().therm.pending);
}

static void test_unconfirmed_tap_reverts_on_every_panel() {
  Hub h;
  Outbox ob;
  bringUp(h, ob);
  ui::UiModel m;
  h.fillModel(m, at(10));
  ui::UiIntent it;
  it.type = ui::IntentType::kSetSetpoints; it.heatC = 23.0f; it.coolC = 25.8f;
  h.onPanelIntent(it, at(11));
  for (uint32_t s = 12; s <= 105; ++s) {
    if (s % 30 == 0) h.onMessage("slytherm/bridge/state", bridge(s, "heat", 20.0f).c_str(), at(s));
    h.tick(at(s));
  }
  ob.drain(h);
  remote_link::ControllerEcho e = echoOf(ob);
  TEST_ASSERT_FALSE(e.dash.pending);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 20.0f, e.heatC);
  TEST_ASSERT_EQUAL_STRING("Thermostat did not take the change", e.dash.note.c_str());
  h.fillModel(m, at(105));
  TEST_ASSERT_EQUAL_FLOAT(20.0f, ui::thermTargetC(m.state()));
  TEST_ASSERT_EQUAL_STRING("Thermostat did not take the change", m.state().therm.note);
}

static void test_remote_intents() {
  Hub h;
  Outbox ob;
  bringUp(h, ob);
  ob.clear();
  TEST_ASSERT_TRUE(h.onMessage("slytherm/remote/d2d30c/intent",
                               "{\"id\":1,\"type\":\"setpoints\",\"heatC\":21.5,\"coolC\":24.3}", at(11)));
  // the same id again (a re-delivery) is ignored, an older one too
  h.onMessage("slytherm/remote/d2d30c/intent",
              "{\"id\":1,\"type\":\"setpoints\",\"heatC\":25.0,\"coolC\":27.8}", at(11));
  h.tick(at(13));
  ob.drain(h);
  TEST_ASSERT_EQUAL_INT(1, ob.count["slytherm/bridge/cmd"]);
  TEST_ASSERT_EQUAL_STRING("{\"type\":\"setpoint\",\"targetC\":21.50}", ob.get("slytherm/bridge/cmd").c_str());

  // another Remote has its own id sequence
  ob.clear();
  h.onMessage("slytherm/remote/dc25b0/intent", "{\"id\":1,\"type\":\"mode\",\"mode\":\"off\"}", at(14));
  h.tick(at(14));
  ob.drain(h);
  TEST_ASSERT_EQUAL_STRING("{\"type\":\"mode\",\"mode\":\"off\"}", ob.get("slytherm/bridge/cmd").c_str());
  TEST_ASSERT_EQUAL(static_cast<int>(remote_link::Mode::kOff), static_cast<int>(echoOf(ob).mode));

  // what this thermostat cannot do is dropped, and still answered with an echo
  ob.clear();
  h.onMessage("slytherm/remote/d2d30c/intent", "{\"id\":2,\"type\":\"preset\",\"preset\":\"away\"}", at(15));
  h.onMessage("slytherm/remote/d2d30c/intent", "{\"id\":3,\"type\":\"hold\",\"hold\":\"two_hours\"}", at(15));
  h.onMessage("slytherm/remote/d2d30c/intent", "{\"id\":4,\"type\":\"mode\",\"mode\":\"heat_cool\"}", at(15));
  h.tick(at(15));
  ob.drain(h);
  TEST_ASSERT_FALSE(ob.has("slytherm/bridge/cmd"));
  TEST_ASSERT_TRUE(ob.has("slytherm/remote/state"));
  // junk is not an intent
  h.onMessage("slytherm/remote/d2d30c/intent", "junk", at(16));
  TEST_ASSERT_FALSE(h.onMessage("slytherm/remote/d2d30c/status", "online", at(16)));
}

static void test_cool_mode_uses_the_cool_side() {
  Hub h;
  Outbox ob;
  h.setIdentity("8d82f4", "1.5.0");
  h.onConnect(at(10));
  h.onMessage("slytherm/bridge/state", bridge(10, "cool", 24.0f).c_str(), at(10));
  h.tick(at(10));
  ob.drain(h);
  remote_link::ControllerEcho e = echoOf(ob);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 24.0f, e.coolC);
  TEST_ASSERT_TRUE(e.heatC <= 21.3f);
  ui::UiModel m;
  h.fillModel(m, at(10));
  TEST_ASSERT_EQUAL_FLOAT(24.0f, ui::thermTargetC(m.state()));
  ob.clear();
  h.onMessage("slytherm/remote/d2d30c/intent",
              "{\"id\":1,\"type\":\"setpoints\",\"heatC\":20.7,\"coolC\":23.5}", at(11));
  h.tick(at(13));
  ob.drain(h);
  TEST_ASSERT_EQUAL_STRING("{\"type\":\"setpoint\",\"targetC\":23.50}", ob.get("slytherm/bridge/cmd").c_str());
}

static void test_remote_target_intent_and_the_second_echo() {
  Hub h;
  Outbox ob;
  bringUp(h, ob);
  ob.clear();
  // the full range of the thermostat, which the heat/cool pair form cannot carry
  h.onMessage("slytherm/remote/d2d30c/intent", "{\"id\":5,\"type\":\"target\",\"targetC\":29.5}", at(11));
  h.tick(at(11));
  ob.drain(h);
  TEST_ASSERT_EQUAL_INT(1, ob.count["slytherm/remote/state"]);     // answered at once
  TEST_ASSERT_TRUE(echoOf(ob).dash.pending);
  h.tick(at(12));
  h.tick(at(13));
  ob.drain(h);
  TEST_ASSERT_EQUAL_STRING("{\"type\":\"setpoint\",\"targetC\":29.50}", ob.get("slytherm/bridge/cmd").c_str());
  // the Remote ignores echoes for 2 s after its own tap: it is told again after that
  h.tick(at(14));
  ob.drain(h);
  TEST_ASSERT_EQUAL_INT(2, ob.count["slytherm/remote/state"]);
  // past the thermostat's limit is clamped, not dropped
  ob.clear();
  h.onMessage("slytherm/remote/d2d30c/intent", "{\"id\":6,\"type\":\"target\",\"targetC\":45}", at(20));
  for (uint32_t s = 20; s <= 23; ++s) h.tick(at(s));
  ob.drain(h);
  TEST_ASSERT_EQUAL_STRING("{\"type\":\"setpoint\",\"targetC\":30.00}", ob.get("slytherm/bridge/cmd").c_str());
  // a re-sent intent (same id) is not acted on twice but is still answered
  ob.clear();
  h.onMessage("slytherm/remote/d2d30c/intent", "{\"id\":6,\"type\":\"target\",\"targetC\":45}", at(24));
  h.tick(at(24));
  ob.drain(h);
  TEST_ASSERT_EQUAL_INT(1, ob.count["slytherm/remote/state"]);
  TEST_ASSERT_FALSE(ob.has("slytherm/bridge/cmd"));
}

// ------------------------------------------------------------------ faults

static void test_home_assistant_going_quiet_is_an_alarm_and_blocks_taps() {
  Hub h;
  Outbox ob;
  bringUp(h, ob);
  ui::UiModel m;
  for (uint32_t s = 11; s <= 170; ++s) { feedRooms(h, s); h.tick(at(s)); }
  ob.drain(h);
  remote_link::ControllerEcho e = echoOf(ob);
  TEST_ASSERT_EQUAL(static_cast<int>(remote_link::ThermLink::kHaDown), static_cast<int>(e.dash.link));
  TEST_ASSERT_EQUAL_UINT8(1, e.alarmN);
  TEST_ASSERT_EQUAL_STRING("Home Assistant not responding", e.alarm1.c_str());
  TEST_ASSERT_EQUAL_STRING("ha_down", ob.get("slytherm/state/therm_link").c_str());
  TEST_ASSERT_TRUE(e.fusedTempValid);                    // the rooms keep working without it

  h.fillModel(m, at(170));
  TEST_ASSERT_EQUAL_UINT8(1, m.state().alarmCount);
  TEST_ASSERT_EQUAL_STRING("Home Assistant not responding", m.state().alarms[0].text);
  TEST_ASSERT_FALSE(ui::thermCanAdjust(m.state()));

  // the panel itself refuses the tap
  ob.clear();
  ui::UiIntent it;
  m.adjustThermTarget(2.0f);
  TEST_ASSERT_FALSE(m.popIntent(it));
  // a tap anyway (a Remote on older firmware does not know): refused by the
  // hub, and the panel snaps back
  m.adjustSetpoint(ui::SetpointSide::kHeat, 2.0f);
  TEST_ASSERT_TRUE(m.popIntent(it));
  h.onPanelIntent(it, at(171));
  for (uint32_t s = 171; s <= 175; ++s) h.tick(at(s));
  ob.drain(h);
  TEST_ASSERT_FALSE(ob.has("slytherm/bridge/cmd"));
  h.fillModel(m, at(175));
  TEST_ASSERT_EQUAL_FLOAT(20.0f, ui::thermTargetC(m.state()));

  // it comes back: the alarm clears by itself
  h.onMessage("slytherm/bridge/state", bridge(176, "heat", 20.0f).c_str(), at(176));
  h.tick(at(176));
  h.fillModel(m, at(176));
  TEST_ASSERT_EQUAL_UINT8(0, m.state().alarmCount);
  TEST_ASSERT_TRUE(ui::thermCanAdjust(m.state()));
}

static void test_thermostat_unavailable_and_bridge_never_set_up() {
  Hub h;
  Outbox ob;
  bringUp(h, ob);
  h.onMessage("slytherm/bridge/state",
              "{\"v\":1,\"ts\":1798137020,\"ok\":false,\"mode\":null,\"targetC\":null}", at(20));
  h.tick(at(20));
  ob.drain(h);
  remote_link::ControllerEcho e = echoOf(ob);
  TEST_ASSERT_EQUAL(static_cast<int>(remote_link::ThermLink::kThermDown), static_cast<int>(e.dash.link));
  TEST_ASSERT_EQUAL_STRING("Thermostat unavailable in Home Assistant", e.alarm1.c_str());

  Hub fresh;
  Outbox ob2;
  fresh.onConnect(at(0));
  fresh.tick(at(0));
  fresh.tick(at(179));
  ob2.drain(fresh);
  TEST_ASSERT_EQUAL_UINT8(0, echoOf(ob2).alarmN);        // give Home Assistant time to start
  fresh.tick(at(180));
  ob2.drain(fresh);
  TEST_ASSERT_EQUAL_STRING("Thermostat bridge not set up", echoOf(ob2).alarm1.c_str());
}

static void test_a_malformed_bridge_state_changes_nothing() {
  Hub h;
  Outbox ob;
  bringUp(h, ob);
  TEST_ASSERT_TRUE(h.onMessage("slytherm/bridge/state", "{\"v\":1,\"ok\":true}", at(11)));
  h.onMessage("slytherm/bridge/state", "", at(11));
  h.tick(at(11));
  ob.drain(h);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 20.0f, echoOf(ob).heatC);
}

// ---------------------------------------------------------------- cadence

static void test_quiet_house_publishes_little_and_heartbeats() {
  Hub h;
  Outbox ob;
  bringUp(h, ob);
  ob.clear();
  for (uint32_t s = 11; s <= 39; ++s) {
    if (s % 5 == 0) h.onMessage("slytherm/bridge/state", bridge(s, "heat", 20.0f).c_str(), at(s));
    h.tick(at(s));
  }
  ob.drain(h);
  TEST_ASSERT_EQUAL_INT(0, ob.count["slytherm/remote/state"]);   // nothing changed
  TEST_ASSERT_EQUAL_INT(0, ob.count["slytherm/state/rooms"]);
  h.tick(at(40));                                                // 30 s heartbeat
  ob.drain(h);
  TEST_ASSERT_EQUAL_INT(1, ob.count["slytherm/remote/state"]);
  TEST_ASSERT_EQUAL_INT(1, ob.count["slytherm/state/sensor/bedroom/age"]);
  TEST_ASSERT_EQUAL_INT(1, ob.count["slytherm/availability"]);   // a late last-will cannot stick
  TEST_ASSERT_EQUAL_STRING("online", ob.get("slytherm/availability").c_str());
  TEST_ASSERT_EQUAL_STRING("ON", ob.get("slytherm/state/sensor/bedroom/participating").c_str());
}

static void test_nothing_is_published_while_offline() {
  Hub h;
  h.onMessage("slytherm/config/sensors", kRoster, at(1));
  feedRooms(h, 1);
  for (uint32_t s = 1; s < 100; ++s) h.tick(at(s));
  TEST_ASSERT_EQUAL_UINT(0, h.pendingOut());
  TEST_ASSERT_TRUE(h.fused().valid);              // fusion runs regardless
}

static void test_on_board_sensor_is_a_fallback_row() {
  Hub h;
  Outbox ob;
  h.onConnect(at(1));
  h.feedLocal(21.3f, at(1));
  h.tick(at(1));
  ui::UiModel m;
  h.fillModel(m, at(1));
  TEST_ASSERT_EQUAL_UINT8(1, m.state().sensorCount);
  TEST_ASSERT_TRUE(m.state().sensors[0].emergency);
  TEST_ASSERT_TRUE(m.state().fusedTempValid);
  TEST_ASSERT_TRUE(m.state().degradedMode);
  // with real rooms present it is not part of the house temperature
  h.onMessage("slytherm/config/sensors", kRoster, at(2));
  feedRooms(h, 2);
  for (uint32_t s = 2; s < 400; s += 20) { feedRooms(h, s); h.feedLocal(30.0f, at(s)); h.tick(at(s)); }
  TEST_ASSERT_TRUE(h.fused().value < 21.0f);
  ob.drain(h);
  TEST_ASSERT_TRUE(ob.get("slytherm/state/rooms").find("\"n\":4") != std::string::npos);
}

// Found on the wall, 2026-12-24: the board's own sensor reads warm and is heard
// first after a boot. The house temperature then crept towards the rooms at
// the furnace-safe slew rate and was wrong for over half an hour.
static void test_house_temperature_snaps_to_the_rooms_after_boot() {
  Hub h;
  h.onConnect(at(1));
  for (uint32_t s = 1; s <= 30; ++s) { h.feedLocal(24.0f, at(s)); h.tick(at(s)); }
  TEST_ASSERT_FLOAT_WITHIN(0.05f, 24.0f, h.fused().value);     // nothing else to go on yet
  h.onMessage("slytherm/config/sensors", kRoster, at(31));
  feedRooms(h, 31);                                            // 17.7 .. 20.4
  h.feedLocal(24.0f, at(31));
  h.tick(at(31));
  TEST_ASSERT_TRUE(h.fused().valid);
  TEST_ASSERT_FALSE(h.fused().degraded);
  TEST_ASSERT_TRUE_MESSAGE(h.fused().value <= 20.45f && h.fused().value >= 17.65f,
                           "the first fusion from real rooms must not carry the local reading");
  // and it stays with the rooms
  for (uint32_t s = 32; s < 200; s += 10) { feedRooms(h, s); h.feedLocal(24.0f, at(s)); h.tick(at(s)); }
  TEST_ASSERT_TRUE(h.fused().value <= 20.45f && h.fused().value >= 17.65f);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_connect_announces_and_retires_the_old_thermostat);
  RUN_TEST(test_subscriptions_cover_what_the_hub_handles);
  RUN_TEST(test_rooms_are_fused_and_summarised);
  RUN_TEST(test_a_stale_room_drops_out_of_the_summary);
  RUN_TEST(test_a_stale_room_that_is_switched_out_is_still_stale);
  RUN_TEST(test_participation_toggle_persists_and_echoes);
  RUN_TEST(test_sensor_offset_is_applied_and_persisted);
  RUN_TEST(test_unknown_and_unrostered_sensors_are_ignored);
  RUN_TEST(test_thermostat_is_mirrored_to_panels_and_model);
  RUN_TEST(test_panel_tap_goes_out_and_is_confirmed);
  RUN_TEST(test_unconfirmed_tap_reverts_on_every_panel);
  RUN_TEST(test_remote_intents);
  RUN_TEST(test_remote_target_intent_and_the_second_echo);
  RUN_TEST(test_cool_mode_uses_the_cool_side);
  RUN_TEST(test_home_assistant_going_quiet_is_an_alarm_and_blocks_taps);
  RUN_TEST(test_thermostat_unavailable_and_bridge_never_set_up);
  RUN_TEST(test_a_malformed_bridge_state_changes_nothing);
  RUN_TEST(test_quiet_house_publishes_little_and_heartbeats);
  RUN_TEST(test_nothing_is_published_while_offline);
  RUN_TEST(test_on_board_sensor_is_a_fallback_row);
  RUN_TEST(test_house_temperature_snaps_to_the_rooms_after_boot);
  return UNITY_END();
}
