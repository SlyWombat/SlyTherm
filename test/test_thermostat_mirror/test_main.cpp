// Unit tests for ThermostatMirror (#234): the bridge wire contract and the
// pending / confirm / revert behaviour of dashboard mode.
#include <unity.h>

#include <cstring>
#include <string>

#include "ThermostatMirror.h"

using namespace thermostat_mirror;

void setUp() {}
void tearDown() {}

// The reference house's thermostat as the blueprint publishes it.
static const char* kHeat20 =
    "{\"v\":1,\"ts\":1798137000,\"ok\":true,"
    "\"mode\":\"heat\",\"modes\":[\"off\",\"heat\",\"cool\"],\"action\":\"idle\","
    "\"targetC\":20.0,\"lowC\":null,\"highC\":null,"
    "\"currentC\":20.4,\"rh\":43,\"minC\":5,\"maxC\":30,"
    "\"reported\":1798136990,"
    "\"heatSource\":\"Gas\",\"tariff\":\"Mid-Peak\",\"price\":0.146,\"outdoorC\":9.4}";

static BridgeState heatState(float target, uint32_t ts = 1798137000u) {
  BridgeState s;
  TEST_ASSERT_TRUE(parseBridgeStateJson(kHeat20, s));
  s.targetC = target;
  s.ts = ts;
  return s;
}

static Now at(uint32_t ms, uint32_t epoch = 0) { Now n; n.ms = ms; n.epoch = epoch; return n; }

// ------------------------------------------------------------ wire: state

static void test_parse_full_state() {
  BridgeState s;
  TEST_ASSERT_TRUE(parseBridgeStateJson(kHeat20, s));
  TEST_ASSERT_EQUAL_UINT32(1798137000u, s.ts);
  TEST_ASSERT_TRUE(s.ok);
  TEST_ASSERT_EQUAL(static_cast<int>(Mode::kHeat), static_cast<int>(s.mode));
  TEST_ASSERT_EQUAL_HEX8(kModeBitOff | kModeBitHeat | kModeBitCool, s.modesMask);
  TEST_ASSERT_EQUAL(static_cast<int>(Action::kIdle), static_cast<int>(s.action));
  TEST_ASSERT_TRUE(s.hasTarget);
  TEST_ASSERT_FALSE(s.hasRange);
  TEST_ASSERT_EQUAL_FLOAT(20.0f, s.targetC);
  TEST_ASSERT_TRUE(s.hasCurrent);
  TEST_ASSERT_EQUAL_FLOAT(20.4f, s.currentC);
  TEST_ASSERT_EQUAL_FLOAT(43.0f, s.rh);
  TEST_ASSERT_EQUAL_FLOAT(5.0f, s.minC);
  TEST_ASSERT_EQUAL_FLOAT(30.0f, s.maxC);
  TEST_ASSERT_EQUAL_UINT32(1798136990u, s.reported);
  TEST_ASSERT_EQUAL_STRING("Gas", s.heatSource);
  TEST_ASSERT_EQUAL_STRING("Mid-Peak", s.tariff);
  TEST_ASSERT_TRUE(s.hasPrice);
  TEST_ASSERT_EQUAL_FLOAT(0.146f, s.price);
  TEST_ASSERT_TRUE(s.hasOutdoor);
  TEST_ASSERT_EQUAL_FLOAT(9.4f, s.outdoorC);
}

// Byte for byte what Home Assistant 2026.12.2 published from the blueprint in
// tools/ha_bridge_e2e.sh: compact JSON, nulls for what the thermostat lacks.
static void test_parse_payload_as_home_assistant_emits_it() {
  BridgeState s;
  TEST_ASSERT_TRUE(parseBridgeStateJson(
      "{\"v\":1,\"ts\":1798122597,\"ok\":true,\"mode\":\"heat\",\"modes\":[\"heat\",\"off\"],"
      "\"action\":\"idle\",\"targetC\":20.0,\"lowC\":null,\"highC\":null,\"currentC\":20.4,"
      "\"rh\":null,\"minC\":5.0,\"maxC\":30.0,\"reported\":1798122597,\"heatSource\":\"Gas\","
      "\"tariff\":\"Mid-Peak\",\"price\":0.146,\"outdoorC\":9.4}", s));
  TEST_ASSERT_TRUE(s.ok);
  TEST_ASSERT_EQUAL_HEX8(kModeBitOff | kModeBitHeat, s.modesMask);
  TEST_ASSERT_TRUE(s.hasTarget);
  TEST_ASSERT_EQUAL_FLOAT(20.0f, s.targetC);
  TEST_ASSERT_FALSE(s.hasRange);
  TEST_ASSERT_FALSE(s.hasRh);
  TEST_ASSERT_EQUAL_UINT32(1798122597u, s.reported);
  TEST_ASSERT_EQUAL_STRING("Mid-Peak", s.tariff);
}

static void test_parse_minimal_and_optional_fields() {
  BridgeState s;
  TEST_ASSERT_TRUE(parseBridgeStateJson(
      "{\"v\":1,\"ts\":1798137000,\"ok\":true,\"mode\":\"heat\",\"targetC\":21.5}", s));
  TEST_ASSERT_TRUE(s.hasTarget);
  TEST_ASSERT_EQUAL_HEX8(kModeBitHeat, s.modesMask);   // current mode is always offered
  TEST_ASSERT_FALSE(s.hasCurrent);
  TEST_ASSERT_FALSE(s.hasPrice);
  TEST_ASSERT_FALSE(s.hasOutdoor);
  TEST_ASSERT_EQUAL_STRING("", s.heatSource);
  TEST_ASSERT_EQUAL_UINT32(0, s.reported);
  TEST_ASSERT_EQUAL_FLOAT(5.0f, s.minC);
  TEST_ASSERT_EQUAL_FLOAT(35.0f, s.maxC);
}

static void test_parse_two_setpoint_mode() {
  BridgeState s;
  TEST_ASSERT_TRUE(parseBridgeStateJson(
      "{\"v\":1,\"ts\":1798137000,\"ok\":true,\"mode\":\"heat_cool\","
      "\"modes\":[\"off\",\"heat_cool\"],\"targetC\":null,\"lowC\":20,\"highC\":24.5}", s));
  TEST_ASSERT_EQUAL(static_cast<int>(Mode::kHeatCool), static_cast<int>(s.mode));
  TEST_ASSERT_TRUE(s.hasRange);
  TEST_ASSERT_FALSE(s.hasTarget);
  TEST_ASSERT_EQUAL_FLOAT(20.0f, s.lowC);
  TEST_ASSERT_EQUAL_FLOAT(24.5f, s.highC);
}

static void test_parse_unavailable_thermostat() {
  BridgeState s;
  TEST_ASSERT_TRUE(parseBridgeStateJson(
      "{\"v\":1,\"ts\":1798137000,\"ok\":false,\"mode\":null,\"targetC\":null}", s));
  TEST_ASSERT_FALSE(s.ok);
  TEST_ASSERT_FALSE(s.hasTarget);
}

static void test_parse_rejects_malformed() {
  BridgeState s;
  TEST_ASSERT_FALSE(parseBridgeStateJson(nullptr, s));
  TEST_ASSERT_FALSE(parseBridgeStateJson("", s));
  TEST_ASSERT_FALSE(parseBridgeStateJson("[1]", s));
  // wrong or missing version
  TEST_ASSERT_FALSE(parseBridgeStateJson("{\"v\":2,\"ts\":1,\"ok\":true,\"mode\":\"heat\"}", s));
  TEST_ASSERT_FALSE(parseBridgeStateJson("{\"ts\":1,\"ok\":true,\"mode\":\"heat\"}", s));
  // missing ts / ok
  TEST_ASSERT_FALSE(parseBridgeStateJson("{\"v\":1,\"ok\":true,\"mode\":\"heat\"}", s));
  TEST_ASSERT_FALSE(parseBridgeStateJson("{\"v\":1,\"ts\":1798137000,\"mode\":\"heat\"}", s));
  // available but no mode
  TEST_ASSERT_FALSE(parseBridgeStateJson("{\"v\":1,\"ts\":1798137000,\"ok\":true}", s));
  // a number that is not a number
  TEST_ASSERT_FALSE(parseBridgeStateJson(
      "{\"v\":1,\"ts\":1798137000,\"ok\":true,\"mode\":\"heat\",\"targetC\":\"warm\"}", s));
  TEST_ASSERT_FALSE(parseBridgeStateJson(
      "{\"v\":1,\"ts\":1798137000,\"ok\":true,\"mode\":\"heat\",\"targetC\":nan}", s));
  // a failed parse leaves a clean default, never a half-filled state
  TEST_ASSERT_FALSE(s.ok);
  TEST_ASSERT_FALSE(s.hasTarget);
}

static void test_parse_unknown_mode_is_shown_not_offered() {
  BridgeState s;
  TEST_ASSERT_TRUE(parseBridgeStateJson(
      "{\"v\":1,\"ts\":1798137000,\"ok\":true,\"mode\":\"dry\","
      "\"modes\":[\"off\",\"dry\",\"fan_only\",\"cool\"]}", s));
  TEST_ASSERT_EQUAL(static_cast<int>(Mode::kOther), static_cast<int>(s.mode));
  TEST_ASSERT_EQUAL_HEX8(kModeBitOff | kModeBitCool, s.modesMask);
}

static void test_parse_labels_are_bounded_ascii() {
  BridgeState s;
  TEST_ASSERT_TRUE(parseBridgeStateJson(
      "{\"v\":1,\"ts\":1798137000,\"ok\":true,\"mode\":\"heat\","
      "\"heatSource\":\"Thermopompe \xC3\xA9lectrique tr\xC3\xA8s longue\",\"tariff\":\"mode\"}", s));
  TEST_ASSERT_EQUAL_UINT(kLabelLen - 1, std::strlen(s.heatSource));
  for (const char* p = s.heatSource; *p; ++p) TEST_ASSERT_TRUE(*p >= 0x20 && *p < 0x7F);
  // a VALUE that spells a key name must not be read as that key
  TEST_ASSERT_EQUAL_STRING("mode", s.tariff);
  TEST_ASSERT_EQUAL(static_cast<int>(Mode::kHeat), static_cast<int>(s.mode));
}

// ------------------------------------------------------------- wire: cmd

static void test_command_json() {
  TEST_ASSERT_EQUAL_STRING("{\"type\":\"setpoint\",\"targetC\":20.50}", cmdSetpointJson(20.5f).c_str());
  TEST_ASSERT_EQUAL_STRING("{\"type\":\"setpoint\",\"lowC\":20.00,\"highC\":24.00}",
                           cmdRangeJson(20.0f, 24.0f).c_str());
  TEST_ASSERT_EQUAL_STRING("{\"type\":\"mode\",\"mode\":\"heat_cool\"}",
                           cmdModeJson(Mode::kHeatCool).c_str());
  TEST_ASSERT_EQUAL_STRING("", cmdModeJson(Mode::kOther).c_str());
}

// ------------------------------------------------------------------ link

static void test_link_states() {
  ThermostatMirror m;
  TEST_ASSERT_EQUAL(static_cast<int>(Link::kNeverSeen), static_cast<int>(m.link(at(1000))));
  TEST_ASSERT_FALSE(m.view(at(1000)).hasTarget);

  m.onBridgeState(heatState(20.0f), at(1000));
  TEST_ASSERT_EQUAL(static_cast<int>(Link::kOk), static_cast<int>(m.link(at(1000))));
  TEST_ASSERT_EQUAL(static_cast<int>(Link::kOk), static_cast<int>(m.link(at(151000))));
  // heartbeat missed for more than 150 s
  TEST_ASSERT_EQUAL(static_cast<int>(Link::kHaDown), static_cast<int>(m.link(at(151001))));

  BridgeState down = heatState(20.0f);
  down.ok = false;
  m.onBridgeState(down, at(200000));
  TEST_ASSERT_EQUAL(static_cast<int>(Link::kThermDown), static_cast<int>(m.link(at(200000))));
}

// A retained state delivered on connect looks fresh by arrival time. Its own
// timestamp says Home Assistant has been gone for an hour.
static void test_stale_retained_state_is_ha_down() {
  ThermostatMirror m;
  m.onBridgeState(heatState(20.0f, 1798137000u), at(5000, 1798137000u + 3600u));
  TEST_ASSERT_EQUAL(static_cast<int>(Link::kHaDown),
                    static_cast<int>(m.link(at(5000, 1798137000u + 3600u))));
  // with no clock yet we can only go by arrival
  TEST_ASSERT_EQUAL(static_cast<int>(Link::kOk), static_cast<int>(m.link(at(5000, 0))));
  // a small clock difference between the two machines is not an outage
  TEST_ASSERT_EQUAL(static_cast<int>(Link::kOk),
                    static_cast<int>(m.link(at(5000, 1798137000u - 20u))));
}

static void test_thermostat_report_age() {
  ThermostatMirror m;
  m.onBridgeState(heatState(20.0f), at(1000));
  TEST_ASSERT_EQUAL_UINT32(kAgeUnknown, m.view(at(1000, 0)).thermAgeS);
  TEST_ASSERT_EQUAL_UINT32(310, m.view(at(1000, 1798136990u + 310u)).thermAgeS);
}

// -------------------------------------------------- pending/confirm/revert

static void test_tap_is_pending_then_confirmed() {
  ThermostatMirror m;
  std::string cmd;
  m.onBridgeState(heatState(20.0f), at(0));
  TEST_ASSERT_FALSE(m.view(at(0)).pending);

  TEST_ASSERT_EQUAL(static_cast<int>(Refusal::kNone),
                    static_cast<int>(m.requestTarget(21.0f, at(1000))));
  View v = m.view(at(1000));
  TEST_ASSERT_TRUE(v.pending);
  TEST_ASSERT_EQUAL_FLOAT(21.0f, v.targetC);          // the panel shows the request
  TEST_ASSERT_FALSE(m.pollCommand(at(2000), cmd));    // still inside the quiet time
  TEST_ASSERT_TRUE(m.pollCommand(at(2500), cmd));
  TEST_ASSERT_EQUAL_STRING("{\"type\":\"setpoint\",\"targetC\":21.00}", cmd.c_str());
  TEST_ASSERT_FALSE(m.pollCommand(at(2600), cmd));    // sent once

  m.onBridgeState(heatState(21.0f), at(4000));
  v = m.view(at(4000));
  TEST_ASSERT_FALSE(v.pending);
  TEST_ASSERT_EQUAL_FLOAT(21.0f, v.targetC);
  TEST_ASSERT_EQUAL_STRING("", v.note);
}

static void test_taps_are_coalesced_into_one_command() {
  ThermostatMirror m;
  std::string cmd;
  m.onBridgeState(heatState(20.0f), at(0));
  m.requestTarget(20.5f, at(1000));
  TEST_ASSERT_FALSE(m.pollCommand(at(1400), cmd));
  m.requestTarget(21.0f, at(1500));
  TEST_ASSERT_FALSE(m.pollCommand(at(2600), cmd));    // 1.1 s after the last tap
  m.requestTarget(21.5f, at(2700));
  TEST_ASSERT_FALSE(m.pollCommand(at(4100), cmd));
  TEST_ASSERT_TRUE(m.pollCommand(at(4200), cmd));
  TEST_ASSERT_EQUAL_STRING("{\"type\":\"setpoint\",\"targetC\":21.50}", cmd.c_str());
}

// A heartbeat published before the command landed still carries the old
// target. That is not a refusal.
static void test_old_state_while_pending_does_not_revert() {
  ThermostatMirror m;
  std::string cmd;
  m.onBridgeState(heatState(20.0f), at(0));
  m.requestTarget(22.0f, at(1000));
  TEST_ASSERT_TRUE(m.pollCommand(at(2500), cmd));
  m.onBridgeState(heatState(20.0f), at(3000));
  m.tick(at(3000));
  View v = m.view(at(3000));
  TEST_ASSERT_TRUE(v.pending);
  TEST_ASSERT_EQUAL_FLOAT(22.0f, v.targetC);
  // a match that arrives BEFORE the command was sent is a coincidence, not
  // a confirmation of it
  ThermostatMirror m2;
  m2.onBridgeState(heatState(20.0f), at(0));
  m2.requestTarget(22.0f, at(1000));
  m2.onBridgeState(heatState(22.0f), at(1200));
  TEST_ASSERT_TRUE(m2.view(at(1200)).pending);
  TEST_ASSERT_FALSE(m2.pollCommand(at(2500), cmd));   // already there: nothing to send
  TEST_ASSERT_FALSE(m2.view(at(2500)).pending);
}

static void test_no_confirmation_reverts_with_a_note() {
  ThermostatMirror m;
  std::string cmd;
  m.onBridgeState(heatState(20.0f), at(0));
  m.requestTarget(22.0f, at(1000));
  TEST_ASSERT_TRUE(m.pollCommand(at(2500), cmd));
  // heartbeats keep the link up, the target never changes
  for (uint32_t t = 60000; t <= 92000; t += 16000) m.onBridgeState(heatState(20.0f), at(t));
  m.tick(at(92500));                                   // exactly 90 s after sending
  TEST_ASSERT_TRUE(m.view(at(92500)).pending);
  m.tick(at(92501));
  View v = m.view(at(92501));
  TEST_ASSERT_FALSE(v.pending);
  TEST_ASSERT_EQUAL_FLOAT(20.0f, v.targetC);           // back to the thermostat's value
  TEST_ASSERT_EQUAL_STRING("Thermostat did not take the change", v.note);
  // the note clears itself after a minute
  m.onBridgeState(heatState(20.0f), at(150000));
  m.tick(at(152501));
  TEST_ASSERT_EQUAL_STRING("Thermostat did not take the change", m.view(at(152501)).note);
  m.tick(at(152502));
  TEST_ASSERT_EQUAL_STRING("", m.view(at(152502)).note);
}

static void test_requests_are_refused_when_the_link_is_down() {
  ThermostatMirror m;
  TEST_ASSERT_EQUAL(static_cast<int>(Refusal::kLinkDown),
                    static_cast<int>(m.requestTarget(21.0f, at(0))));      // never seen
  m.onBridgeState(heatState(20.0f), at(0));
  TEST_ASSERT_EQUAL(static_cast<int>(Refusal::kLinkDown),
                    static_cast<int>(m.requestTarget(21.0f, at(200000)))); // heartbeat lost
  TEST_ASSERT_EQUAL(static_cast<int>(Refusal::kLinkDown),
                    static_cast<int>(m.requestMode(Mode::kOff, at(200000))));
  TEST_ASSERT_FALSE(m.view(at(200000)).pending);
  BridgeState down = heatState(20.0f);
  down.ok = false;
  m.onBridgeState(down, at(210000));
  TEST_ASSERT_EQUAL(static_cast<int>(Refusal::kLinkDown),
                    static_cast<int>(m.requestTarget(21.0f, at(210000))));
}

// The link drops between the tap and the send: nothing goes out, and the
// panel says so instead of leaving a request hanging.
static void test_link_lost_before_send_reverts() {
  Config c;
  c.coalesceMs = 1500;
  c.heartbeatTimeoutMs = 2000;
  ThermostatMirror m(c);
  std::string cmd;
  m.onBridgeState(heatState(20.0f), at(0));
  m.requestTarget(21.0f, at(1900));
  TEST_ASSERT_FALSE(m.pollCommand(at(3500), cmd));
  View v = m.view(at(3500));
  TEST_ASSERT_FALSE(v.pending);
  TEST_ASSERT_EQUAL_FLOAT(20.0f, v.targetC);
  TEST_ASSERT_EQUAL_STRING("Thermostat did not take the change", v.note);
}

static void test_setpoint_is_clamped_to_the_thermostat_limits() {
  ThermostatMirror m;
  std::string cmd;
  m.onBridgeState(heatState(20.0f), at(0));
  m.requestTarget(45.0f, at(1000));
  TEST_ASSERT_EQUAL_FLOAT(30.0f, m.view(at(1000)).targetC);
  TEST_ASSERT_TRUE(m.pollCommand(at(2500), cmd));
  TEST_ASSERT_EQUAL_STRING("{\"type\":\"setpoint\",\"targetC\":30.00}", cmd.c_str());
  m.requestTarget(-10.0f, at(3000));
  TEST_ASSERT_EQUAL_FLOAT(5.0f, m.view(at(3000)).targetC);
}

static void test_tapping_back_to_the_current_value_sends_nothing() {
  ThermostatMirror m;
  std::string cmd;
  m.onBridgeState(heatState(20.0f), at(0));
  m.requestTarget(20.5f, at(1000));
  m.requestTarget(20.0f, at(1300));
  TEST_ASSERT_FALSE(m.pollCommand(at(2800), cmd));
  TEST_ASSERT_FALSE(m.view(at(2800)).pending);
}

static void test_mode_change() {
  ThermostatMirror m;
  std::string cmd;
  m.onBridgeState(heatState(20.0f), at(0));
  // the thermostat lists off, heat, cool — not heat_cool
  TEST_ASSERT_EQUAL(static_cast<int>(Refusal::kUnsupported),
                    static_cast<int>(m.requestMode(Mode::kHeatCool, at(100))));
  TEST_ASSERT_EQUAL(static_cast<int>(Refusal::kUnsupported),
                    static_cast<int>(m.requestMode(Mode::kOther, at(100))));
  TEST_ASSERT_EQUAL(static_cast<int>(Refusal::kNone),
                    static_cast<int>(m.requestMode(Mode::kOff, at(100))));
  TEST_ASSERT_TRUE(m.view(at(100)).pending);
  TEST_ASSERT_EQUAL(static_cast<int>(Mode::kOff), static_cast<int>(m.view(at(100)).mode));
  TEST_ASSERT_TRUE(m.pollCommand(at(100), cmd));       // modes are not coalesced
  TEST_ASSERT_EQUAL_STRING("{\"type\":\"mode\",\"mode\":\"off\"}", cmd.c_str());

  BridgeState off = heatState(20.0f);
  off.mode = Mode::kOff;
  off.action = Action::kOff;
  m.onBridgeState(off, at(900));
  TEST_ASSERT_FALSE(m.view(at(900)).pending);
  TEST_ASSERT_EQUAL(static_cast<int>(Mode::kOff), static_cast<int>(m.view(at(900)).mode));

  // an unconfirmed mode change reverts like a setpoint does
  m.requestMode(Mode::kCool, at(1000));
  TEST_ASSERT_TRUE(m.pollCommand(at(1000), cmd));
  m.onBridgeState(off, at(60000));
  m.tick(at(91001));
  TEST_ASSERT_FALSE(m.view(at(91001)).pending);
  TEST_ASSERT_EQUAL(static_cast<int>(Mode::kOff), static_cast<int>(m.view(at(91001)).mode));
  TEST_ASSERT_EQUAL_STRING("Thermostat did not take the change", m.view(at(91001)).note);
}

static void test_two_setpoint_requests() {
  ThermostatMirror m;
  std::string cmd;
  BridgeState s;
  TEST_ASSERT_TRUE(parseBridgeStateJson(
      "{\"v\":1,\"ts\":1798137000,\"ok\":true,\"mode\":\"heat_cool\","
      "\"lowC\":20,\"highC\":24,\"minC\":10,\"maxC\":32}", s));
  m.onBridgeState(s, at(0));
  View v = m.view(at(0));
  TEST_ASSERT_FALSE(v.single);
  TEST_ASSERT_EQUAL_FLOAT(20.0f, v.lowC);
  TEST_ASSERT_EQUAL_FLOAT(24.0f, v.highC);
  // a single target makes no sense here, and a pair makes none in heat mode
  TEST_ASSERT_EQUAL(static_cast<int>(Refusal::kUnsupported),
                    static_cast<int>(m.requestTarget(21.0f, at(100))));
  TEST_ASSERT_EQUAL(static_cast<int>(Refusal::kUnsupported),
                    static_cast<int>(m.requestRange(25.0f, 21.0f, at(100))));
  TEST_ASSERT_EQUAL(static_cast<int>(Refusal::kNone),
                    static_cast<int>(m.requestRange(21.0f, 25.0f, at(100))));
  TEST_ASSERT_TRUE(m.pollCommand(at(1700), cmd));
  TEST_ASSERT_EQUAL_STRING("{\"type\":\"setpoint\",\"lowC\":21.00,\"highC\":25.00}", cmd.c_str());
  s.lowC = 21.0f; s.highC = 25.0f;
  m.onBridgeState(s, at(2500));
  TEST_ASSERT_FALSE(m.view(at(2500)).pending);

  ThermostatMirror heat;
  heat.onBridgeState(heatState(20.0f), at(0));
  TEST_ASSERT_EQUAL(static_cast<int>(Refusal::kUnsupported),
                    static_cast<int>(heat.requestRange(20.0f, 24.0f, at(100))));
}

// The millisecond clock wraps every 49.7 days; durations must survive it.
static void test_clock_wrap() {
  ThermostatMirror m;
  std::string cmd;
  const uint32_t t0 = 0xFFFFFF00u;
  m.onBridgeState(heatState(20.0f), at(t0));
  m.requestTarget(21.0f, at(t0 + 100));
  TEST_ASSERT_FALSE(m.pollCommand(at(t0 + 1000), cmd));     // wrapped, 0.9 s after the tap
  TEST_ASSERT_TRUE(m.pollCommand(at(t0 + 1700), cmd));
  TEST_ASSERT_EQUAL(static_cast<int>(Link::kOk), static_cast<int>(m.link(at(t0 + 60000))));
  m.onBridgeState(heatState(21.0f), at(t0 + 60000));
  TEST_ASSERT_FALSE(m.view(at(t0 + 60000)).pending);
}

// ---------------------------------------------------- old-contract mapping

static void test_legacy_setpoints() {
  View v;
  v.hasTarget = true; v.single = true; v.targetC = 20.0f; v.mode = Mode::kHeat;
  LegacySetpoints l = legacySetpoints(v, 1.5f);
  TEST_ASSERT_EQUAL_FLOAT(20.0f, l.heatC);
  TEST_ASSERT_EQUAL_FLOAT(21.5f, l.coolC);
  v.mode = Mode::kCool; v.targetC = 24.0f;
  l = legacySetpoints(v, 1.5f);
  TEST_ASSERT_EQUAL_FLOAT(22.5f, l.heatC);
  TEST_ASSERT_EQUAL_FLOAT(24.0f, l.coolC);
  v.single = false; v.lowC = 19.0f; v.highC = 25.0f;
  l = legacySetpoints(v, 1.5f);
  TEST_ASSERT_EQUAL_FLOAT(19.0f, l.heatC);
  TEST_ASSERT_EQUAL_FLOAT(25.0f, l.coolC);
  View none;
  l = legacySetpoints(none, 1.5f);
  TEST_ASSERT_TRUE(l.coolC - l.heatC >= 1.5f);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_parse_full_state);
  RUN_TEST(test_parse_payload_as_home_assistant_emits_it);
  RUN_TEST(test_parse_minimal_and_optional_fields);
  RUN_TEST(test_parse_two_setpoint_mode);
  RUN_TEST(test_parse_unavailable_thermostat);
  RUN_TEST(test_parse_rejects_malformed);
  RUN_TEST(test_parse_unknown_mode_is_shown_not_offered);
  RUN_TEST(test_parse_labels_are_bounded_ascii);
  RUN_TEST(test_command_json);
  RUN_TEST(test_link_states);
  RUN_TEST(test_stale_retained_state_is_ha_down);
  RUN_TEST(test_thermostat_report_age);
  RUN_TEST(test_tap_is_pending_then_confirmed);
  RUN_TEST(test_taps_are_coalesced_into_one_command);
  RUN_TEST(test_old_state_while_pending_does_not_revert);
  RUN_TEST(test_no_confirmation_reverts_with_a_note);
  RUN_TEST(test_requests_are_refused_when_the_link_is_down);
  RUN_TEST(test_link_lost_before_send_reverts);
  RUN_TEST(test_setpoint_is_clamped_to_the_thermostat_limits);
  RUN_TEST(test_tapping_back_to_the_current_value_sends_nothing);
  RUN_TEST(test_mode_change);
  RUN_TEST(test_two_setpoint_requests);
  RUN_TEST(test_clock_wrap);
  RUN_TEST(test_legacy_setpoints);
  return UNITY_END();
}
