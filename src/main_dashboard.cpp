// SlyTherm dashboard hub entrypoint (#233 epic; #234 design).
//
// The controller board in front of a thermostat it does NOT own. Home
// Assistant owns the thermostat; this board mirrors it for the wall panels,
// fuses the room sensors, and passes taps on as requests. There is no furnace
// code in this image: no CT-485, no RS-485, no demand pipeline, no relays —
// suppression is this file never linking any of it (the same convention as
// the Remote and sniffer mains).
//
// All decisions live in lib/DashboardHub (host-tested). This file moves
// bytes: Wi-Fi, the broker, flash, the clock and the screen task.
//
// Tasks: Wi-Fi + MQTT + the hub run on the Arduino loop task (the hub is not
// thread-safe and PubSubClient is not either, so one task owns both). The
// wall UI runs in its own pinned task and only ever touches the UiModel,
// under gUiMux.
//
// Ships secretless: Wi-Fi comes from flash (already there on a board that ran
// the Controller firmware) or the on-glass setup; the broker from flash or
// mDNS. Settings saved by the Controller firmware on the same board are read
// from the same place, so room choices, calibration offsets and the screen
// lock survive the change of firmware.

#include <Arduino.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <time.h>

#include <esp_mac.h>
#include <esp_ota_ops.h>
#include <esp_timer.h>

#include <cstring>
#include <string>

#include "DashboardHub.h"
#include "DettsonConfig.h"
#include "HaMqtt.h"
#include "UiModel.h"
#include "boot_guard.h"
#include "coredump_server.h"
#include "mqtt_cfg.h"
#include "ota_client.h"  // no-op inlines unless -DSLYTHERM_OTA
#include "slytherm_ui.h"
#include "telnet_log.h"
#include "wifi_prov.h"
#ifdef SLYTHERM_SHT31
#include <Wire.h>
#endif

using namespace dettson;
using namespace dettson::ui;
namespace hm = dettson::hamqtt;

#ifndef SLYTHERM_FW_BUILD
#define SLYTHERM_FW_BUILD "0.0.0-dev"
#endif
#ifndef SLYTHERM_FW_VERSION
#define SLYTHERM_FW_VERSION "0.0.0-dev"
#endif

// No furnace behind this board: an update applies as soon as it is verified.
extern "C" bool otaSafeToReboot() { return true; }

namespace {

// Same flash namespace and keys as the Controller firmware (see file header).
constexpr const char* kNvsNamespace = "dettson";

UiModel gUi;
SemaphoreHandle_t gUiMux = nullptr;
bool gFirstRun = false;
Preferences gPrefs;
bool gClock24 = false;

dashboard_hub::Hub gHub;
WiFiClient gNet;
PubSubClient gMqtt(gNet);
char gCid[16] = {};
char gClientId[40] = {};

// Room switches flipped on the glass: the UI task queues the name, the loop
// task (which owns the hub) applies it.
QueueHandle_t gToggleQ = nullptr;
struct ToggleMsg { char name[dashboard_hub::kNameLen]; };

inline void L() { xSemaphoreTake(gUiMux, portMAX_DELAY); }
inline void U() { xSemaphoreGive(gUiMux); }

dashboard_hub::Clock now() {
  dashboard_hub::Clock c;
  c.ms = millis();
  c.s = static_cast<uint32_t>(esp_timer_get_time() / 1000000LL);
  const time_t t = time(nullptr);
  c.epoch = t > 1600000000 ? static_cast<uint32_t>(t) : 0;   // 0 = clock not set yet
  return c;
}

// ------------------------------------------------------------------ flash

void loadSettings() {
  { SensorParticipation::PersistBlob b;
    if (gPrefs.getBytes("part", &b, sizeof(b)) == sizeof(b)) gHub.participation().fromBlob(b); }
  { SensorCalibration::PersistBlob b;
    if (gPrefs.getBytes("sofs", &b, sizeof(b)) == sizeof(b)) gHub.calibration().fromBlob(b); }
}

void saveSettingsIfChanged() {
  if (gHub.takeParticipationDirty()) {
    SensorParticipation::PersistBlob b;
    gHub.participation().toBlob(b);
    gPrefs.putBytes("part", &b, sizeof(b));
  }
  if (gHub.takeCalibrationDirty()) {
    SensorCalibration::PersistBlob b;
    gHub.calibration().toBlob(b);
    gPrefs.putBytes("sofs", &b, sizeof(b));
  }
}

// ----------------------------------------------------------------- broker

uint32_t gLastDiscoverMs = 0, gLastConnectTryMs = 0, gFallbackSinceMs = 0;
uint8_t gBrokerRung = 0, gRungFails = 0;   // 0 = configured broker, 1 = standby
constexpr uint32_t kConnMinMs = 5000, kConnMaxMs = 60000;
uint32_t gConnRetryMs = kConnMinMs;
char gOtaStateCache[192] = {};

void onMessage(char* topic, uint8_t* payload, unsigned int len) {
  static char buf[2560];
  if (len >= sizeof(buf)) return;
  memcpy(buf, payload, len);
  buf[len] = '\0';

  if (gHub.onMessage(topic, buf, now())) return;
  if (strcmp(topic, hm::topic::kStateGraph) == 0) { slytherm_ui::ingestGraphSeries(buf); return; }
  if (strcmp(topic, hm::topic::kCmdOtaCheck) == 0) { ota::requestCheck(); return; }
  if (strcmp(topic, hm::topic::kCmdOtaApply) == 0) { ota::requestApply(strcmp(buf, "force") == 0); return; }
  if (strcmp(topic, "slytherm/cmd/ota_mirror") == 0) {
    ota::setMirror(strcmp(buf, "clear") == 0 ? "" : buf);
    return;
  }
  if (strcmp(topic, hm::topic::kCmdLockClear) == 0) {
    // Forgotten-PIN recovery. The empty retained message that follows deletes
    // the retained command so it does not fire again on the next connect.
    if (hm::parseLockClearCommand(buf).ok) {
      L(); gUi.clearUserPin(); U();
      gMqtt.publish(hm::topic::kCmdLockClear, "", true);
      Serial.println("[lock] user PIN cleared via slytherm/cmd/lock_clear");
    }
  }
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
    if (n > 0) { ip = MDNS.address(0); pt = 1883; }
  }
  if (n <= 0) {
    const IPAddress hip = MDNS.queryHost("homeassistant");
    if (hip != IPAddress(0, 0, 0, 0)) { ip = hip; pt = 1883; n = 1; }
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

  char host[64] = {}, user[48] = {}, pass[64] = {};
  uint16_t port = 1883;
  mqtt_cfg::current(host, sizeof(host), &port, user, sizeof(user), pass, sizeof(pass));
  if (gBrokerRung == 1) {
    strlcpy(host, dettson::kMqttFallbackHost, sizeof(host));
    port = dettson::kMqttFallbackPort;
  }
  gMqtt.setServer(host, port);
  Serial.printf("[mqtt] connecting to %s:%u as \"%s\" (rung %u)...\n", host, port, gClientId,
                gBrokerRung);
  if (gMqtt.connect(gClientId, user[0] ? user : nullptr, pass[0] ? pass : nullptr,
                    hm::topic::kAvailability, 0, true, "offline")) {
    for (const std::string& t : dashboard_hub::Hub::subscriptions()) gMqtt.subscribe(t.c_str());
    gMqtt.subscribe(hm::topic::kCmdOtaCheck);
    gMqtt.subscribe(hm::topic::kCmdOtaApply);
    gMqtt.subscribe("slytherm/cmd/ota_mirror");
    gMqtt.subscribe(hm::topic::kCmdLockClear);
    gMqtt.subscribe(hm::topic::kStateGraph);
    gHub.onConnect(now());   // availability, status, discovery, the cutover cleanup, state
    gMqtt.publish("slytherm/boot", boot_guard::statusJson(millis() / 1000u).c_str(), true);
    gOtaStateCache[0] = 0;
    ota::noteSelfTestPass();   // a broker session is the post-update self-test
    gConnRetryMs = kConnMinMs;
    gRungFails = 0;
    if (gBrokerRung == 1) gFallbackSinceMs = nowMs;
    Serial.println("[mqtt] connected");
  } else {
    gConnRetryMs = gConnRetryMs + gConnRetryMs / 2;
    if (gConnRetryMs > kConnMaxMs) gConnRetryMs = kConnMaxMs;
    Serial.printf("[mqtt] connect failed, state=%d, rung=%u\n", gMqtt.state(), gBrokerRung);
    if (++gRungFails >= dettson::kBrokerFailsPerRung) {
      gRungFails = 0;
      gBrokerRung ^= 1;
      gConnRetryMs = kConnMinMs;
    }
  }
}

// On the standby broker, go back to the configured one only once it answers.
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
    Serial.println("[mqtt] primary broker answering, failing back");
    gBrokerRung = 0;
    gRungFails = 0;
    gMqtt.disconnect();
  }
}

// Send what the hub has queued. Bounded per pass so the loop keeps turning
// during the burst after a connect.
void drainHub() {
  dashboard_hub::OutMsg m;
  for (int i = 0; i < 24 && gMqtt.connected(); ++i) {
    if (!gHub.popOut(m)) return;
    gMqtt.publish(m.topic.c_str(), reinterpret_cast<const uint8_t*>(m.payload.data()),
                  m.payload.size(), m.retain);
  }
}

void publishOtaState(uint32_t nowMs) {
  static uint32_t sLastMs = 0;
  if (nowMs - sLastMs < 1000) return;
  sLastMs = nowMs;
  const ota::Status os = ota::status();
  const std::string j = hm::otaStateJson(ota::toString(os.state), os.progressPct,
                                         SLYTHERM_FW_VERSION, os.available, os.error);
  if (strncmp(gOtaStateCache, j.c_str(), sizeof(gOtaStateCache) - 1) == 0) return;
  strlcpy(gOtaStateCache, j.c_str(), sizeof(gOtaStateCache));
  gMqtt.publish(hm::topic::kStateOta, j.c_str());
}

// ------------------------------------------------------------ panel <-> hub

// Taps and switches from this board's own screen. Returns true if anything
// was applied (the model is refreshed at once so the request shows).
bool pumpPanel() {
  bool any = false;
  UiIntent its[8];
  int n = 0;
  L();
  while (n < 8 && gUi.popIntent(its[n])) ++n;
  U();
  for (int i = 0; i < n; ++i) {
    any = true;
    if (gHub.onPanelIntent(its[i], now())) continue;
    if (its[i].type == IntentType::kOtaCheck) ota::requestCheck();
    else if (its[i].type == IntentType::kOtaApply) ota::requestApply();
  }
  ToggleMsg t;
  while (gToggleQ && xQueueReceive(gToggleQ, &t, 0) == pdTRUE) {
    gHub.toggleParticipation(t.name, now());
    any = true;
  }
  return any;
}

#ifdef SLYTHERM_SHT31
// On-board SHT31-D (0x44) on the panel's I2C bus: the fallback reading used
// only when no room sensor reports. Two-phase and non-blocking, CRC-checked;
// the same read as the Controller firmware's (#163). The plenum probe that
// firmware also read (0x45) belongs to a furnace this board no longer runs.
uint8_t sht31Crc(const uint8_t* d, int n) {
  uint8_t c = 0xFF;
  for (int i = 0; i < n; ++i) {
    c ^= d[i];
    for (int b = 0; b < 8; ++b)
      c = (c & 0x80) ? static_cast<uint8_t>((c << 1) ^ 0x31) : static_cast<uint8_t>(c << 1);
  }
  return c;
}

void pollLocalSensor(uint32_t nowMs) {
  static uint32_t sLastMs = 0, sIssuedMs = 0;
  static bool sMeasuring = false;
  constexpr uint8_t kAddr = 0x44;
  if (!sMeasuring) {
    if (nowMs - sLastMs < 15000) return;
    Wire.beginTransmission(kAddr);
    Wire.write(0x24); Wire.write(0x00);   // single shot, no clock stretch
    if (Wire.endTransmission() != 0) { sLastMs = nowMs; return; }   // not fitted: try later
    sIssuedMs = nowMs; sMeasuring = true;
    return;
  }
  if (nowMs - sIssuedMs < 20) return;
  sMeasuring = false; sLastMs = nowMs;
  uint8_t b[6];
  if (Wire.requestFrom(kAddr, static_cast<uint8_t>(6)) != 6) return;
  for (uint8_t i = 0; i < 6; ++i) b[i] = static_cast<uint8_t>(Wire.read());
  if (sht31Crc(b, 2) != b[2]) return;
  const uint16_t raw = static_cast<uint16_t>((b[0] << 8) | b[1]);
  gHub.feedLocal(-45.0f + 175.0f * static_cast<float>(raw) / 65535.0f, now());
}
#endif

volatile bool gUiUp = false;

void uiTask(void*) {
  slytherm_ui::begin(&gUi, gUiMux, /*reducedUi=*/boot_guard::reducedUi(), gFirstRun);
  gUiUp = true;
  for (;;) {
    slytherm_ui::service();
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

}  // namespace

// ---- extern "C" hooks the shared UI expects ----
// Furnace-only features (fan, smart setpoints, the RS-485 listener, furnace
// pages) are hidden in dashboard mode; their hooks exist so the shared UI
// links, and do nothing.
extern "C" void uiToggleClock24() { gClock24 = !gClock24; gPrefs.putBool("clk24", gClock24); }
extern "C" bool uiClock24() { return gClock24; }
extern "C" void uiToggleSensor(const char* name) {
  if (!gToggleQ || !name) return;
  ToggleMsg t = {};
  strlcpy(t.name, name, sizeof(t.name));
  xQueueSend(gToggleQ, &t, 0);   // never block the UI task
}
extern "C" uint8_t uiFanMode() { return 0; }
extern "C" void uiSetFanMode(uint8_t) {}
extern "C" uint32_t uiFanCircMin() { return 0; }
extern "C" uint8_t uiFanCircPct() { return 0; }
extern "C" void uiSetFanCirculate(uint32_t, uint8_t) {}
extern "C" bool uiSmartRecovery() { return false; }
extern "C" void uiSetSmartRecovery(bool) {}
extern "C" void uiSniffStart() {}
extern "C" void uiSniffStop() {}
extern "C" bool uiSniffActive() { return false; }
extern "C" uint32_t uiSniffFrames() { return 0; }
extern "C" int uiSniffLines(char[10][56]) { return 0; }
extern "C" int  uiFurnacePageCount() { return 0; }
extern "C" void uiFurnacePageName(int, char* out, size_t n) { if (out && n) out[0] = '\0'; }
extern "C" void uiFurnacePageText(int, char* out, size_t n) { if (out && n) out[0] = '\0'; }
extern "C" void uiClearReducedMode() { boot_guard::clearLatch(); ESP.restart(); }
extern "C" void uiNoteTouch() {}

void setup() {
  Serial.begin(115200);
  delay(1500);   // let the native USB serial link come up before the first print
  Serial.println();
  Serial.println("=== SlyTherm dashboard hub boot ===");
  Serial.println("fw " SLYTHERM_FW_BUILD);

  boot_guard::begin("bootg");

  gPrefs.begin(kNvsNamespace, false);
  gClock24 = gPrefs.getBool("clk24", false);

  { const esp_partition_t* run = esp_ota_get_running_partition();
    const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);
    Serial.printf("[boot] OTA %s: running=%s next=%s\n",
                  next ? "capable" : "NOT capable (single-app table)",
                  run ? run->label : "?", next ? next->label : "none"); }
  ota::bootValidate();

  gUiMux = xSemaphoreCreateMutex();
  gToggleQ = xQueueCreate(4, sizeof(ToggleMsg));
  gUi.setHasBus(false);
  // A reboot must never be a way round the screen lock.
  { UiModel::LockPersistBlob lb;
    if (gPrefs.getBytes("lock", &lb, sizeof(lb)) == sizeof(lb))
      gUi.restoreLock(&lb, millis() / 1000); }

  loadSettings();
  { uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);   // WiFi.macAddress() reads zeros until Wi-Fi has started
    snprintf(gCid, sizeof(gCid), "%02x%02x%02x", mac[3], mac[4], mac[5]);
    snprintf(gClientId, sizeof(gClientId), "slytherm-hub-%s", gCid); }
  gHub.setIdentity(gCid, SLYTHERM_FW_VERSION);
  // The model is never shown empty-handed: thermostat "not seen yet", no rooms.
  L(); gHub.fillModel(gUi, now()); U();

  telnet_log::begin();

  const bool haveWifiCfg = wifi_prov::begin("", "");
  gFirstRun = !haveWifiCfg;
  if (gFirstRun) Serial.println("[wifi] no saved network, starting the on-glass setup");

  gMqtt.setBufferSize(2560);
  gMqtt.setCallback(onMessage);
  mqtt_cfg::begin("", 0, "", "");
  Serial.printf("[mqtt] client id: %s\n", gClientId);

  xTaskCreatePinnedToCore(uiTask, "ui", 24576, nullptr, 1, nullptr, 0);
  ota::begin();
}

void loop() {
  const uint32_t nowMs = millis();
  wifi_prov::service(nowMs);
  telnet_log::poll();
  coredump_server::poll();

  static bool sNtpUp = false;
  if (!sNtpUp && wifi_prov::connected()) {
    sNtpUp = true;
    configTzTime("EST5EDT,M3.2.0,M11.1.0", "pool.ntp.org", "time.nist.gov");
  }

  if (wifi_prov::connected()) {
    discoverBroker(nowMs);
    if (mqtt_cfg::takeDirty()) gMqtt.disconnect();
    if (gMqtt.connected()) {
      gMqtt.loop();
      drainHub();
      publishOtaState(nowMs);
    } else {
      tryConnect(nowMs);
    }
    serviceBrokerLadder(nowMs);
  }
  mqtt_cfg::setConnected(gMqtt.connected());

#ifdef SLYTHERM_SHT31
  if (gUiUp) pollLocalSensor(nowMs);   // the UI port brings the I2C bus up
#endif

  bool refresh = pumpPanel();

  static uint32_t sLastTickMs = 0;
  const bool second = nowMs - sLastTickMs >= 1000;
  if (second) {
    sLastTickMs = nowMs;
    gHub.tick(now());
    refresh = true;
  }
  if (refresh) {
    saveSettingsIfChanged();
    L();
    gHub.fillModel(gUi, now());
    U();
  }

  if (second) {
    L();
    gUi.setLinkHealth(wifi_prov::connected(), gMqtt.connected(), false,
                      wifi_prov::connected() ? static_cast<int8_t>(WiFi.RSSI()) : 0);
    struct tm ti;
    if (getLocalTime(&ti, 0)) {
      char c[24];
      strftime(c, sizeof(c), gClock24 ? "%a  %H:%M" : "%a  %I:%M %p", &ti);
      gUi.setClock(c);
    }
#ifdef SLYTHERM_OTA
    { const ota::Status os = ota::status();
      using O = ui::DisplayState::OtaUi;
      O u = O::kIdle;
      switch (os.state) {
        case ota::State::kChecking:        u = O::kChecking; break;
        case ota::State::kUpToDate:        u = O::kUpToDate; break;
        case ota::State::kUpdateAvailable: u = O::kUpdateAvailable; break;
        case ota::State::kDownloading:     u = O::kDownloading; break;
        case ota::State::kVerifying:       u = O::kVerifying; break;
        case ota::State::kStaged:          u = O::kStaged; break;
        case ota::State::kRebooting:       u = O::kRebooting; break;
        case ota::State::kFailed:
        case ota::State::kRolledBack:      u = O::kFailed; break;
        default: break;
      }
      gUi.setOta(u, os.progressPct, os.available); }
#endif
    gUi.tick(nowMs / 1000);
    static UiModel::LockPersistBlob sShadowLock{};
    UiModel::LockPersistBlob lb;
    gUi.saveLock(&lb);
    U();
    if (memcmp(&lb, &sShadowLock, sizeof(lb)) != 0) {
      sShadowLock = lb;
      gPrefs.putBytes("lock", &lb, sizeof(lb));
    }
    boot_guard::healthyTick(nowMs);
  }

  static uint32_t sLastBeatMs = 0;
  if (nowMs - sLastBeatMs >= 5000) {
    sLastBeatMs = nowMs;
    const dettson::FusedTemp f = gHub.fused();
    telnet_log::logf("alive t=%lus heap=%u wifi=%s mqtt=%s rooms=%u house=%.1f%s therm=%s",
                     static_cast<unsigned long>(nowMs / 1000),
                     static_cast<unsigned>(ESP.getFreeHeap()),
                     wifi_prov::connected() ? "OK" : "FAIL", gMqtt.connected() ? "OK" : "FAIL",
                     static_cast<unsigned>(gHub.roomCount()), static_cast<double>(f.value),
                     f.valid ? "" : "(none)",
                     thermostat_mirror::toString(gHub.mirror().link(
                         thermostat_mirror::Now{nowMs, now().epoch})));
  }
  delay(2);
}
