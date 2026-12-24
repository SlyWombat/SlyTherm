// Replay of the curated real-furnace captures (captures/curated/) through the
// FIRMWARE decoder. The CT-485 mode is frozen and there is no furnace left to
// test against (docs/17-ct485-field-report.md), so these files are the ground
// truth that remains: every assertion here is a claim of the field report,
// checked against the bytes that showed it.
//
// The files hold the controller's own log lines, verbatim:
//   <iso time> [ct485]    <ms> SS>DD tTT lN [snXX smXX spXX ntXX pkXX] <16 bytes>
//   <iso time> [ct485+]   <ms> <n> <24 more bytes>        continuation
//   <iso time> [ct485-tx] ...                             a frame WE sent
// Lines captured before 2026-09-04 have no sn/sm/sp/nt/pk fields (#204).
// tools/test_capture_replay.py replays the same files through the PC decoder.
#include <unity.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "Ct485Core.h"
#include "Ct485Parser.h"

using namespace ct485;

void setUp() {}
void tearDown() {}

// ------------------------------------------------------------------ loader

struct Captured {
  Frame f;
  bool tx = false;        // a [ct485-tx] line
  bool hasHeader = false; // sn/sm/sp/nt/pk were logged
  unsigned declared = 0;  // the lN field
};

static bool isHexByte(const std::string& t) {
  return t.size() == 2 && std::isxdigit(static_cast<unsigned char>(t[0])) &&
         std::isxdigit(static_cast<unsigned char>(t[1]));
}

static uint8_t hexByte(const std::string& t) {
  return static_cast<uint8_t>(std::strtoul(t.c_str(), nullptr, 16));
}

static std::vector<std::string> split(const char* s) {
  std::vector<std::string> out;
  std::string cur;
  for (; *s; ++s) {
    if (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
      if (!cur.empty()) { out.push_back(cur); cur.clear(); }
    } else {
      cur.push_back(*s);
    }
  }
  if (!cur.empty()) out.push_back(cur);
  return out;
}

static void appendBytes(Captured& c, const std::vector<std::string>& tok, size_t from) {
  for (size_t i = from; i < tok.size(); ++i) {
    if (!isHexByte(tok[i])) continue;
    TEST_ASSERT_TRUE_MESSAGE(c.f.payloadLen < kMaxPayload, "payload overflow");
    c.f.payload[c.f.payloadLen++] = hexByte(tok[i]);
  }
}

static std::vector<Captured> load(const char* name) {
  static const char* roots[] = {"captures/curated/", "../captures/curated/",
                                "../../captures/curated/"};
  FILE* fp = nullptr;
  if (const char* env = std::getenv("SLYTHERM_CAPTURES")) {
    fp = std::fopen((std::string(env) + "/" + name).c_str(), "r");
  }
  for (size_t i = 0; !fp && i < sizeof(roots) / sizeof(roots[0]); ++i) {
    fp = std::fopen((std::string(roots[i]) + name).c_str(), "r");
  }
  TEST_ASSERT_NOT_NULL_MESSAGE(fp, name);

  std::vector<Captured> out;
  std::string lastMs;
  char line[512];
  while (std::fgets(line, sizeof(line), fp)) {
    if (line[0] == '#') continue;
    const char* frameTag = std::strstr(line, "[ct485] ");
    const char* txTag = std::strstr(line, "[ct485-tx] ");
    const char* contTag = std::strstr(line, "[ct485+] ");
    if (!contTag) contTag = std::strstr(line, "[ct485+tx] ");
    if (contTag) {
      const std::vector<std::string> tok = split(std::strchr(contTag, ']') + 1);
      // <ms> <n> <bytes...>
      if (tok.size() >= 3 && !out.empty() && tok[0] == lastMs) appendBytes(out.back(), tok, 2);
      continue;
    }
    const char* tag = frameTag ? frameTag : txTag;
    if (!tag) continue;
    const std::vector<std::string> tok = split(std::strchr(tag, ']') + 1);
    // <ms> SS>DD tTT lN [sn sm sp nt pk] <bytes...>
    TEST_ASSERT_TRUE_MESSAGE(tok.size() >= 4, line);
    Captured c;
    c.tx = (txTag != nullptr);
    lastMs = tok[0];
    c.f.src = hexByte(tok[1].substr(0, 2));
    c.f.dst = hexByte(tok[1].substr(3, 2));
    c.f.msgType = hexByte(tok[2].substr(1));
    c.declared = static_cast<unsigned>(std::strtoul(tok[3].c_str() + 1, nullptr, 10));
    size_t i = 4;
    for (; i < tok.size() && tok[i].size() == 4; ++i) {
      const std::string key = tok[i].substr(0, 2);
      const uint8_t v = hexByte(tok[i].substr(2));
      c.hasHeader = true;
      if (key == "sn") c.f.subnet = v;
      else if (key == "sm") c.f.sendMethod = v;
      else if (key == "sp") c.f.sendParamHi = v;
      else if (key == "nt") c.f.srcNodeType = v;
      else if (key == "pk") c.f.packetNum = v;
    }
    appendBytes(c, tok, i);
    out.push_back(c);
  }
  std::fclose(fp);
  for (const Captured& c : out) {
    TEST_ASSERT_EQUAL_UINT_MESSAGE(c.declared, c.f.payloadLen, "payload shorter than declared");
  }
  return out;
}

static bool isRequest(const Captured& c, MsgType t) {
  return c.f.msgType == static_cast<uint8_t>(t);
}

// ------------------------------------------------------------------- tests

// The OEM thermostat's heat call on 2026-10-17: 100 % for the first quarter
// hour, then down in five-point steps as the room closes on the setpoint.
static void test_heat_call_modulation_sequence() {
  static const float expected[] = {
      100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100,
      95,  90,  90,  90,  85,  80,  80,  75,  75,  70,  70,  65,  65,  60,  60,
      60,  60,  55,  55,  55,  40,  40,  40,  40,  40,  40,  40,  40,  40,  40,
      40,  0};
  const std::vector<Captured> cap = load("heat-call-oem-2026-10-17.log");
  TEST_ASSERT_EQUAL_UINT(114, cap.size());

  size_t n = 0, hum = 0;
  for (const Captured& c : cap) {
    if (!isRequest(c, MsgType::kSetControlCmd)) continue;
    const SetControlDecode d = decodeSetControl(c.f);
    TEST_ASSERT_TRUE(d.isSetControl);
    TEST_ASSERT_FALSE(d.isDataflow);
    TEST_ASSERT_TRUE(d.hasCommand);
    TEST_ASSERT_TRUE(d.isDemand);
    TEST_ASSERT_TRUE(d.varA.valid);
    TEST_ASSERT_EQUAL_HEX8(0x60, d.varA.timerRaw);   // the OEM's refresh timer
    TEST_ASSERT_FALSE(d.varA.outOfRange);
    if (d.commandCode == static_cast<uint8_t>(Command::kHeatDemand)) {
      TEST_ASSERT_TRUE(n < sizeof(expected) / sizeof(expected[0]));
      TEST_ASSERT_EQUAL_FLOAT(expected[n], d.varA.demandPct);
      // sent by priority: the header repeats the command code
      TEST_ASSERT_TRUE(d.sendParamMatches);
      TEST_ASSERT_FALSE(d.routedByNodeType);
      ++n;
    } else {
      // HUM_DEMAND goes by node type: sendParamHi is the TARGET (02 = furnace)
      // and payload[0] is still the command (#209).
      TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(Command::kHumDemand), d.commandCode);
      TEST_ASSERT_TRUE(d.routedByNodeType);
      TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(NodeType::kGasFurnace), d.targetNodeType);
      TEST_ASSERT_FALSE(d.sendParamMatches);
      ++hum;
    }
  }
  TEST_ASSERT_EQUAL_UINT(sizeof(expected) / sizeof(expected[0]), n);
  TEST_ASSERT_EQUAL_UINT(10, hum);
}

// A cooling call is 30 % or off. The same capture keeps the 17-byte network
// bodies that ride under t03/t83 with the dataflow bit set: they must decode
// to NO command and NO demand (#204 read 94 % of received t03 as demands).
static void test_cool_call_and_no_phantom_demands() {
  const std::vector<Captured> cap = load("cool-call-oem-2026-10-18.log");
  TEST_ASSERT_EQUAL_UINT(24, cap.size());

  std::vector<float> cool;
  size_t bodies = 0, busy = 0;
  for (const Captured& c : cap) {
    const SetControlDecode d = decodeSetControl(c.f);
    TEST_ASSERT_TRUE(d.isSetControl);
    if (c.f.packetNum & kPktNumDataflowBit) {
      TEST_ASSERT_TRUE(d.isDataflow);
      TEST_ASSERT_FALSE(d.hasCommand);
      TEST_ASSERT_FALSE(d.isDemand);
      TEST_ASSERT_FALSE(d.varA.valid);
      TEST_ASSERT_FALSE(d.varB.valid);
      ++bodies;
      continue;
    }
    TEST_ASSERT_FALSE(d.isDataflow);
    if (!isRequest(c, MsgType::kSetControlCmd)) continue;
    if (d.hasCommand && d.commandCode == static_cast<uint8_t>(Command::kCoolDemand)) {
      TEST_ASSERT_TRUE(d.varA.valid);
      cool.push_back(d.varA.demandPct);
    } else if (d.hasCommand && d.commandCode == static_cast<uint8_t>(Command::kSubsystemBusy)) {
      // furnace -> thermostat, routed to node type 01; not a demand
      TEST_ASSERT_EQUAL_HEX8(0x02, c.f.src);
      TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(NodeType::kGasFurnace), c.f.srcNodeType);
      TEST_ASSERT_TRUE(d.routedByNodeType);
      TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(NodeType::kThermostat), d.targetNodeType);
      TEST_ASSERT_FALSE(d.isDemand);
      TEST_ASSERT_FALSE(d.varA.valid);
      ++busy;
    }
  }
  TEST_ASSERT_EQUAL_UINT(12, bodies);
  TEST_ASSERT_EQUAL_UINT(1, busy);
  TEST_ASSERT_EQUAL_UINT(3, cool.size());
  TEST_ASSERT_EQUAL_FLOAT(30.0f, cool[0]);
  TEST_ASSERT_EQUAL_FLOAT(30.0f, cool[1]);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, cool[2]);
}

// #205: the coordinator's node type on the wire is 0xA5, and the constant
// must say so. Every poll carries the dataflow bit.
static void test_coordinator_node_type_and_polls() {
  const std::vector<Captured> cap = load("idle-polling-oem-coordinator-2026-10-17.log");
  TEST_ASSERT_EQUAL_UINT(23, cap.size());
  size_t fromCoordinator = 0, polls = 0;
  for (const Captured& c : cap) {
    TEST_ASSERT_TRUE(c.hasHeader);
    if (c.f.src == kAddrCoordinator) {
      TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(NodeType::kCoordinator), c.f.srcNodeType);
      ++fromCoordinator;
    } else {
      TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(NodeType::kGasFurnace), c.f.srcNodeType);
    }
    if (c.f.msgType == static_cast<uint8_t>(MsgType::kR2R)) {
      TEST_ASSERT_TRUE(c.f.packetNum & kPktNumDataflowBit);
      TEST_ASSERT_EQUAL_UINT8(17, c.f.payloadLen);
      ++polls;
    }
  }
  TEST_ASSERT_EQUAL_UINT(20, polls);
  TEST_ASSERT_TRUE(fromCoordinator > 0);
}

// The furnace's status pages, as it sent them. These are up to 239 payload
// bytes and arrive in bursts, which is what the framer's gap allowance is for.
static void test_furnace_menu_pages_decode() {
  const std::vector<Captured> cap = load("furnace-menu-pages-2026-10-18.log");
  TEST_ASSERT_EQUAL_UINT(6, cap.size());
  bool sawList = false, sawStatus1 = false, sawStatus2 = false;
  for (const Captured& c : cap) {
    if (c.f.msgType != 0xC1) continue;
    const UserMenuPage p = decodeUserMenuPage(c.f);
    TEST_ASSERT_TRUE(p.ok);
    TEST_ASSERT_TRUE(p.complete);
    if (p.page == 0) {
      sawList = true;
      TEST_ASSERT_EQUAL_UINT(7, p.menuTitles.size());
      TEST_ASSERT_EQUAL_STRING("STATUS 1", p.menuTitles.front().c_str());
      TEST_ASSERT_EQUAL_STRING("SETUP", p.menuTitles.back().c_str());
    } else if (p.page == 1) {
      sawStatus1 = true;
      TEST_ASSERT_EQUAL_STRING("STATUS 1", p.title.c_str());
      TEST_ASSERT_TRUE(p.rows.size() >= 5);
    } else if (p.page == 2) {
      sawStatus2 = true;
      TEST_ASSERT_EQUAL_STRING("STATUS 2", p.title.c_str());
      bool modeAc = false;
      for (const MenuRow& r : p.rows) {
        if (r.label == "MODE" && r.value == "AC") modeAc = true;
      }
      TEST_ASSERT_TRUE_MESSAGE(modeAc, "Status 2 should read MODE = AC during a cooling call");
    }
  }
  TEST_ASSERT_TRUE(sawList && sawStatus1 && sawStatus2);
}

// Faults are pushed on Set Diagnostics (0x05): 4-byte prefix then ASCII, and
// an all-clear afterwards. Captured before header logging, so the network
// bodies under the same type are told apart by shape (payload[0] is 02 only
// on a real push).
static std::vector<DiagnosticsPush> pushes(const std::vector<Captured>& cap) {
  std::vector<DiagnosticsPush> out;
  for (const Captured& c : cap) {
    if (c.f.msgType != static_cast<uint8_t>(MsgType::kSetDiagnostics)) continue;
    if (c.f.payloadLen < 4 || c.f.payload[0] != 0x02) continue;
    out.push_back(decodeDiagnosticsPush(c.f));
  }
  return out;
}

static void test_fault_pushes_decode() {
  const std::vector<DiagnosticsPush> a = pushes(load("fault-push-hpc-lpc-2026-07-09.log"));
  TEST_ASSERT_EQUAL_UINT(4, a.size());
  TEST_ASSERT_TRUE(a[0].ok);
  TEST_ASSERT_EQUAL_STRING("HPC OPEN", a[0].text);
  TEST_ASSERT_EQUAL_HEX8(0x00, a[0].codeA);
  TEST_ASSERT_EQUAL_HEX8(0x57, a[0].codeB);
  TEST_ASSERT_FALSE(a[0].cleared);
  TEST_ASSERT_TRUE(a[1].cleared);
  TEST_ASSERT_EQUAL_STRING("LPC OPEN", a[2].text);
  TEST_ASSERT_EQUAL_HEX8(0x45, a[2].codeB);
  TEST_ASSERT_TRUE(a[3].cleared);

  const std::vector<DiagnosticsPush> b = pushes(load("fault-push-and-reform-2026-08-22.log"));
  bool reversed = false, cleared = false;
  for (const DiagnosticsPush& d : b) {
    if (std::strcmp(d.text, "REVERSED PLTY") == 0) {
      reversed = true;
      TEST_ASSERT_EQUAL_HEX8(0x26, d.codeA);   // the OTHER code slot
      TEST_ASSERT_EQUAL_HEX8(0x00, d.codeB);
      TEST_ASSERT_FALSE(d.truncated);
    }
    if (d.cleared) cleared = true;
  }
  TEST_ASSERT_TRUE(reversed && cleared);
}

// SlyTherm's own demands on 2026-08-08, as node 01 on subnet V1, each echoed
// by the coordinator one line later with the same payload.
static void test_slytherm_transmissions_and_echoes() {
  const std::vector<Captured> cap = load("slytherm-transmit-2026-08-08.log");
  TEST_ASSERT_EQUAL_UINT(248, cap.size());
  size_t cool30 = 0;
  for (size_t i = 0; i + 1 < cap.size(); i += 2) {
    const Captured& sent = cap[i];
    const Captured& echo = cap[i + 1];
    TEST_ASSERT_TRUE(sent.tx);
    TEST_ASSERT_FALSE(echo.tx);
    TEST_ASSERT_EQUAL_HEX8(kAddrThermostat, sent.f.src);
    TEST_ASSERT_EQUAL_HEX8(kAddrCoordinator, sent.f.dst);
    TEST_ASSERT_EQUAL_HEX8(kSubnetV1, sent.f.subnet);
    const SetControlDecode d = decodeSetControl(sent.f);
    TEST_ASSERT_TRUE(d.hasCommand);
    TEST_ASSERT_TRUE(d.sendParamMatches);
    TEST_ASSERT_TRUE(d.varA.valid);
    TEST_ASSERT_EQUAL_HEX8(0x60, d.varA.timerRaw);
    if (d.commandCode == static_cast<uint8_t>(Command::kCoolDemand) && d.varA.demandPct == 30.0f) {
      ++cool30;
    }
    TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(MsgType::kSetControlCmd) | kResponseFlag,
                           echo.f.msgType);
    TEST_ASSERT_EQUAL_UINT8(sent.f.payloadLen, echo.f.payloadLen);
    TEST_ASSERT_EQUAL_MEMORY(sent.f.payload, echo.f.payload, sent.f.payloadLen);
  }
  TEST_ASSERT_EQUAL_UINT(5, cool30);
}

// Every curated file loads, and every payload reaches its declared length.
static void test_all_captures_load() {
  static const struct { const char* name; size_t frames; } files[] = {
      {"heat-call-oem-2026-10-17.log", 114},
      {"idle-polling-oem-coordinator-2026-10-17.log", 23},
      {"furnace-menu-pages-2026-10-18.log", 6},
      {"cool-call-oem-2026-10-18.log", 24},
      {"fault-push-hpc-lpc-2026-07-09.log", 16},
      {"fault-push-and-reform-2026-08-22.log", 46},
      {"coordinator-handover-2026-08-27.log", 95},
      {"slytherm-transmit-2026-08-08.log", 248},
      {"idle-polling-furnace-coordinator-2026-07-09.log", 17},
      {"slytherm-go-live-2026-07-12.log", 81},
  };
  for (const auto& f : files) {
    TEST_ASSERT_EQUAL_UINT_MESSAGE(f.frames, load(f.name).size(), f.name);
  }
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_all_captures_load);
  RUN_TEST(test_heat_call_modulation_sequence);
  RUN_TEST(test_cool_call_and_no_phantom_demands);
  RUN_TEST(test_coordinator_node_type_and_polls);
  RUN_TEST(test_furnace_menu_pages_decode);
  RUN_TEST(test_fault_pushes_decode);
  RUN_TEST(test_slytherm_transmissions_and_echoes);
  return UNITY_END();
}
