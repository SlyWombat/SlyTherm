"""Replay the curated real-furnace captures through tools/ct485_decode.py.

The captures in captures/curated/ are cut verbatim from five months of traffic
on a real Dettson Chinook (docs/17-ct485-field-report.md). The CT-485 mode is
frozen and nobody here has a furnace to test against any more, so these files
are the remaining ground truth: each test pins one thing the field report
claims, against the bytes that showed it.

Run: python3 -m pytest tools/ -q
"""
from pathlib import Path

import pytest

import ct485_decode as d

CURATED = Path(__file__).parent.parent / "captures" / "curated"

# file -> number of frames it holds
CAPTURES = {
    "heat-call-oem-2026-10-17.log": 114,
    "idle-polling-oem-coordinator-2026-10-17.log": 23,
    "furnace-menu-pages-2026-10-18.log": 6,
    "cool-call-oem-2026-10-18.log": 24,
    "fault-push-hpc-lpc-2026-07-09.log": 16,
    "fault-push-and-reform-2026-08-22.log": 46,
    "coordinator-handover-2026-08-27.log": 95,
    "slytherm-transmit-2026-08-08.log": 248,
    "idle-polling-furnace-coordinator-2026-07-09.log": 17,
    "slytherm-go-live-2026-07-12.log": 81,
}

SET_CONTROL, SET_CONTROL_RESP = 0x03, 0x83
HEAT, COOL, FAN, HUM, BUSY = 0x64, 0x65, 0x66, 0x63, 0x61
DATAFLOW = 0x80
FURNACE_ID = bytes.fromhex("A50EDC928948B831")   # device ID, node type 02
STAT_ID = bytes.fromhex("0C01628A71E9")          # OEM thermostat, node type 01


def load(name: str) -> list[d.Frame]:
    return d.read_capture(str(CURATED / name))


def is_body(f: d.Frame) -> bool:
    """The 17-byte network body (device ID + session id) that rides under
    every message type. Marked by the dataflow bit where headers were logged,
    recognised by shape where they were not."""
    if f.packet_num & DATAFLOW:
        return True
    p = f.payload
    return len(p) == 17 and p[0] in (0x00, 0x06) and (
        p[1:9] == FURNACE_ID or p[3:9] == STAT_ID)


# ---------------------------------------------------------------------------
# Every file reads clean
# ---------------------------------------------------------------------------

@pytest.mark.parametrize("name,count", sorted(CAPTURES.items()))
def test_capture_reads_clean(name, count):
    stats = d.CaptureStats()
    frames = d.read_capture(str(CURATED / name), stats=stats)
    assert len(frames) == count
    assert stats.garbage_bytes == 0
    # continuation lines rebuilt every payload to its declared length
    assert [f for f in frames if f.truncated] == []
    for f in frames:
        assert d.fletcher_ok(f.raw)


def test_every_curated_file_is_listed():
    on_disk = {p.name for p in CURATED.glob("*.log")}
    assert on_disk == set(CAPTURES)


# ---------------------------------------------------------------------------
# What the OEM thermostat sends (arrangement B, full headers)
# ---------------------------------------------------------------------------

HEAT_CALL_PCT = ([100] * 15 + [95, 90, 90, 90, 85, 80, 80, 75, 75, 70, 70,
                               65, 65, 60, 60, 60, 60, 55, 55, 55]
                 + [40] * 11 + [0])


def test_heat_call_modulates_down_in_five_point_steps():
    frames = load("heat-call-oem-2026-10-17.log")
    heat = [f for f in frames if f.msg_type == SET_CONTROL and f.payload[0] == HEAT]
    assert [f.payload[3] / 2 for f in heat] == HEAT_CALL_PCT
    # demand byte is percent x 2; the refresh timer is 0x60 on every frame
    assert {f.payload[2] for f in frames} == {0x60}
    # variant A layout: <cmd> 00 <timer> <value>, four bytes, nothing after
    assert {len(f.payload) for f in frames} == {4}


def test_send_param_is_the_command_only_under_send_method_1():
    frames = load("heat-call-oem-2026-10-17.log")
    reqs = [f for f in frames if f.msg_type == SET_CONTROL]
    heat = [f for f in reqs if f.payload[0] == HEAT]
    hum = [f for f in reqs if f.payload[0] == HUM]
    assert len(heat) == 47 and len(hum) == 10
    assert {(f.send_method, f.param_hi) for f in heat} == {(0x01, HEAT)}
    # under send method 02 the byte is the TARGET node type (02 = furnace),
    # and payload[0] is still the command (#209)
    assert {(f.send_method, f.param_hi) for f in hum} == {(0x02, 0x02)}


def test_thermostat_transmits_from_ff_and_only_node_type_tells_who_sent():
    frames = load("heat-call-oem-2026-10-17.log")
    reqs = [f for f in frames if f.msg_type == SET_CONTROL]
    assert {(f.src, f.dst, f.src_node_type) for f in reqs} == {(0xFF, 0x02, 0x01)}
    echoes = [f for f in frames if f.msg_type == SET_CONTROL_RESP]
    assert {(f.src, f.dst, f.src_node_type) for f in echoes} == {(0x02, 0xFF, 0x02)}


def test_every_command_is_echoed_byte_for_byte():
    frames = load("heat-call-oem-2026-10-17.log")
    assert len(frames) % 2 == 0
    for req, echo in zip(frames[0::2], frames[1::2]):
        assert req.msg_type == SET_CONTROL and echo.msg_type == SET_CONTROL_RESP
        assert echo.payload == req.payload


def test_cooling_is_on_at_30_percent_or_off():
    frames = load("cool-call-oem-2026-10-18.log")
    cool = [f for f in frames if f.msg_type == SET_CONTROL and not is_body(f)
            and f.payload[0] == COOL]
    assert [f.payload[3] for f in cool] == [0x3C, 0x3C, 0x00]   # 30 %, 30 %, off
    assert {f.payload[2] for f in cool} == {0x60}


def test_subsystem_busy_travels_furnace_to_thermostat():
    frames = load("cool-call-oem-2026-10-18.log")
    busy = [f for f in frames if f.msg_type == SET_CONTROL and not is_body(f)
            and f.payload[0] == BUSY]
    assert len(busy) == 1
    f = busy[0]
    assert (f.src, f.dst, f.src_node_type) == (0x02, 0xFF, 0x02)
    assert (f.send_method, f.param_hi) == (0x02, 0x01)   # routed to node type 01
    assert f.payload == bytes.fromhex("61006000")


def test_coordinator_node_type_is_a5_and_polls_carry_the_dataflow_bit():
    frames = load("idle-polling-oem-coordinator-2026-10-17.log")
    polls = [f for f in frames if f.msg_type == 0x00]
    assert len(polls) == 20
    assert all(f.packet_num & DATAFLOW for f in polls)
    assert all(len(f.payload) == 17 for f in polls)
    from_ff = [f for f in frames if f.src == 0xFF]
    assert {f.src_node_type for f in from_ff} == {0xA5}
    assert {f.src_node_type for f in frames if f.src == 0x02} == {0x02}
    # the coordinator's poll body carries the OEM thermostat's own device ID
    assert all(f.payload[3:9] == STAT_ID for f in polls if f.src == 0xFF)


def test_user_menu_pages_are_text():
    frames = load("furnace-menu-pages-2026-10-18.log")
    reqs = [f for f in frames if f.msg_type == 0x41]
    pages = [f for f in frames if f.msg_type == 0xC1]
    assert [f.payload[1] for f in reqs] == [f.payload[1] for f in pages]
    assert sorted(f.payload[1] for f in pages) == [0, 1, 2]
    for f in reqs:
        assert f.payload == bytes((0x01, f.payload[1], 0, 0, 0, 0xF0))
    by_page = {f.payload[1]: f.payload for f in pages}
    assert all(p[:6] == bytes((0x01, n, 0, 0, 0, 0xF0)) for n, p in by_page.items())
    assert b"STATUS 1" in by_page[0] and b"FAULT HIST" in by_page[0]   # menu list
    assert b"STATUS 1" in by_page[1]
    assert b"STATUS 2" in by_page[2] and b"MODE" in by_page[2]
    assert max(len(p) for p in by_page.values()) > 100   # needs the gap allowance


# ---------------------------------------------------------------------------
# Fault push (Set Diagnostics 0x05), arrangement A, no header fields
# ---------------------------------------------------------------------------

def fault_pushes(frames):
    """(codeA, codeB, text) for each real push; ('clear') for an all-clear."""
    out = []
    for f in frames:
        p = f.payload
        if f.msg_type != 0x05 or is_body(f) or len(p) < 4 or p[0] != 0x02:
            continue
        out.append("clear" if p[1:4] == b"\0\0\0" else (p[1], p[2], p[4:4 + p[3]].decode("ascii")))
    return out


def test_pressure_switch_faults_are_pushed_then_cleared():
    frames = load("fault-push-hpc-lpc-2026-07-09.log")
    assert fault_pushes(frames) == [
        (0x00, 0x57, "HPC OPEN"), "clear", (0x00, 0x45, "LPC OPEN"), "clear"]
    # the furnace (coordinator at FF in this arrangement) pushes to node 01
    assert {(f.src, f.dst) for f in frames if f.msg_type == 0x05 and not is_body(f)} == {(0xFF, 0x01)}


def test_reversed_polarity_uses_the_other_code_slot():
    frames = load("fault-push-and-reform-2026-08-22.log")
    pushes = fault_pushes(frames)
    assert (0x26, 0x00, "REVERSED PLTY") in pushes
    assert "clear" in pushes


def test_network_body_rides_under_every_message_type():
    frames = load("fault-push-and-reform-2026-08-22.log")
    bodies = [f for f in frames if is_body(f)]
    assert len({f.msg_type for f in bodies}) >= 8
    # so a decoder gated on message type alone reads these as content (#204)


# ---------------------------------------------------------------------------
# Re-form: the coordinator role moves from the furnace to the OEM thermostat
# ---------------------------------------------------------------------------

def test_handover_assigns_address_2_to_the_furnace():
    frames = load("coordinator-handover-2026-08-27.log")
    set_addr = [f for f in frames if f.msg_type == 0x7A]
    assert len(set_addr) == 1
    p = set_addr[0].payload
    assert p[0] == 0x02 and p[2:10] == FURNACE_ID and p[10] == 0x02   # node type
    at = frames.index(set_addr[0])

    def route(part, commands):
        return {(f.src, f.dst) for f in part
                if f.msg_type == SET_CONTROL and not is_body(f)
                and f.payload[0] in commands}

    demand_cmds = (0x62, HUM, HEAT, COOL, FAN)
    assert route(frames[:at], demand_cmds) == {(0x01, 0xFF)}    # arrangement A
    assert route(frames[at:], demand_cmds) == {(0xFF, 0x02)}    # arrangement B
    # SUBSYSTEM_BUSY is furnace to thermostat in both; only the addresses move
    assert route(frames[:at], (BUSY,)) == {(0xFF, 0x01)}
    assert route(frames[at:], (BUSY,)) == {(0x02, 0xFF)}


def test_unnamed_message_types_appear_in_a_reform():
    frames = load("coordinator-handover-2026-08-27.log")
    types = {f.base_msg_type for f in frames}
    assert {0x10, 0x14, 0x7D} <= types
    ident = [f for f in frames if b"DETTSON 105K V3" in f.payload]
    assert ident and all(len(f.payload) == 131 for f in ident)
    assert {f.base_msg_type for f in ident} <= {0x10, 0x7D}


def test_idle_polling_under_a_furnace_coordinator():
    frames = load("idle-polling-furnace-coordinator-2026-07-09.log")
    polls = [f for f in frames if f.msg_type == 0x00]
    assert polls and all(len(f.payload) == 17 for f in polls)
    # the furnace polls from FF with its own device ID in the body
    assert all(f.payload[1:9] == FURNACE_ID for f in polls if f.src == 0xFF)
    # header fields were not logged yet: they read as zero, not as data
    assert {f.packet_num for f in frames} == {0}


# ---------------------------------------------------------------------------
# SlyTherm transmitting (arrangement A, node 01)
# ---------------------------------------------------------------------------

def test_slytherm_demands_were_accepted_and_echoed():
    frames = load("slytherm-transmit-2026-08-08.log")
    tx = [f for f in frames if f.tx]
    assert len(tx) == 124 and len(frames) == 248
    for f in tx:
        assert (f.src, f.dst, f.subnet, f.src_node_type) == (0x01, 0xFF, 0x02, 0x01)
        assert f.msg_type == SET_CONTROL and f.send_method == 0x01
        assert f.param_hi == f.payload[0]
        assert f.payload[2] == 0x60
    assert bytes.fromhex("6500603C") in {f.payload for f in tx}   # cool 30 %
    # each transmitted demand is followed at once by the coordinator's echo
    for sent, echo in zip(frames[0::2], frames[1::2]):
        assert sent.tx and not echo.tx
        assert echo.msg_type == SET_CONTROL_RESP and (echo.src, echo.dst) == (0xFF, 0x01)
        assert echo.payload == sent.payload


def test_zero_fan_demand_storm_is_in_the_record():
    frames = load("slytherm-transmit-2026-08-08.log")
    fan_zero = [f for f in frames if f.tx and f.payload == bytes.fromhex("6600600000")]
    assert len(fan_zero) == 77      # 30 minutes; fixed in v1.4.4 (#185)


def test_go_live_no_echo_until_the_subnet_fix():
    frames = load("slytherm-go-live-2026-07-12.log")
    first_echo = next(i for i, f in enumerate(frames) if f.msg_type == SET_CONTROL_RESP)
    # the frame just before the first echo is the first demand that was accepted
    before, after = frames[:first_echo - 1], frames[first_echo - 1:]

    ignored = [f for f in before if f.tx and f.msg_type == SET_CONTROL]
    assert len(ignored) == 25                     # demands the coordinator dropped
    assert all(f.tx for f in before)              # nothing came back at all
    assert sum(1 for f in before if f.msg_type == 0x00) == 21   # yet we were polled

    sent = [f for f in after if f.tx and f.msg_type == SET_CONTROL]
    echoes = [f for f in after if f.msg_type == SET_CONTROL_RESP]
    assert len(echoes) == 17
    assert len(sent) == 18      # the last one's echo falls just past the window
    for demand, echo in zip(after[0::2], after[1::2]):
        assert demand.tx and echo.msg_type == SET_CONTROL_RESP
        assert echo.payload == demand.payload
    assert {f.subnet for f in sent} == {0x02}     # subnet V1
