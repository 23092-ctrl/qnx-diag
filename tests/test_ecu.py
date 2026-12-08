"""Conformance tests of the QNX ECU against standard open-source testers: doipclient (ISO 13400-2)
and udsoncan (ISO 14229-1). The ECU runs on QNX 8.0 in QEMU (scripts/run-qemu.sh and
scripts/start-ecu.sh); these tests run on the host and reach it at 127.0.0.1:13400.

    .venv/bin/python -m pytest tests/ -v
"""
import socket
import struct
import subprocess
import threading
import time

import pytest
import udsoncan
from doipclient import DoIPClient
from doipclient.connectors import DoIPClientUDSConnector
from udsoncan.client import Client
from udsoncan.exceptions import NegativeResponseException

ECU, ECU_ADDR, VIN = "127.0.0.1", 0x1001, "QNXDIAGDEMO000001"
DTC_BRAKE = 0x9A0011


def key_for(level, seed, params=None):
    """The demo seed/key algorithm (src/uds.c, uds_key_for_seed)."""
    s = struct.unpack(">L", seed)[0] ^ 0x5A3C96E1
    return struct.pack(">L", ((s << 7) | (s >> 25)) & 0xFFFFFFFF)


def qnx(cmd):
    """Runs a shell command on the QNX target. (slay exits with the number of processes it
    signalled, so exit codes are not checked.)"""
    return subprocess.run(["ssh", "-o", "LogLevel=ERROR", "-p", "2222", "root@localhost", cmd],
                          capture_output=True, text=True).stdout


CONFIG = dict(udsoncan.configs.default_client_config)
CONFIG["security_algo"] = key_for
CONFIG["data_identifiers"] = {
    0xF190: udsoncan.AsciiCodec(17), 0xF189: udsoncan.AsciiCodec(12), 0xF18C: udsoncan.AsciiCodec(8),
    0xF198: udsoncan.AsciiCodec(10), 0xF186: ">B", 0x0100: ">L", 0x0101: ">L", 0x0102: ">H",
    0x0103: ">B", 0x0104: udsoncan.AsciiCodec(16), 0x0110: ">B", 0x0111: ">H",
    0x1234: ">B",  # not supported by the ECU: for the requestOutOfRange test
}


@pytest.fixture
def uds():
    doip = DoIPClient(ECU, ECU_ADDR)
    with Client(DoIPClientUDSConnector(doip), config=CONFIG) as c:
        yield c
        c.change_session(1)
    doip.close()


def nrc(fn, *args):
    with pytest.raises(NegativeResponseException) as e:
        fn(*args)
    return e.value.response.code


def did(c, d):
    v = c.read_data_by_identifier(d).service_data.values[d]
    return v[0] if isinstance(v, tuple) else v


def dtcs(c, mask=0xFF):
    return {d.id: d.status.get_byte_as_int() for d in c.get_dtc_by_status_mask(mask).service_data.dtcs}


def restore_brake(c):
    """Back to a healthy ECU: service running, no DTC."""
    if not did(c, 0x0110) & 1:
        c.change_session(3)
        c.unlock_security_access(1)
        c.ecu_reset(3)
        time.sleep(0.4)
    c.clear_dtc(0xFFFFFF)


# ---- DoIP (ISO 13400-2) ---------------------------------------------------------------------------

def test_vehicle_identification_over_udp():
    addr, ann = DoIPClient.get_entity(ecu_ip_address=ECU)
    assert ann.vin == VIN and ann.logical_address == ECU_ADDR


def test_identification_by_vin_and_eid():
    _, ann = DoIPClient.get_entity(ecu_ip_address=ECU, vin=VIN)
    assert ann.logical_address == ECU_ADDR
    _, ann = DoIPClient.get_entity(ecu_ip_address=ECU, eid=b"\x02\x00\x00\x00\x10\x01")
    assert ann.vin == VIN


def test_entity_status_and_power_mode():
    doip = DoIPClient(ECU, ECU_ADDR)
    st = doip.request_entity_status()
    assert st.max_concurrent_sockets == 4 and st.currently_open_sockets >= 1
    assert doip.request_diagnostic_power_mode().diagnostic_power_mode == 1
    doip.close()


def doip_msg(ptype, payload=b""):
    return bytes([2, 0xFD]) + struct.pack(">HL", ptype, len(payload)) + payload


def test_routing_refused_while_the_first_tester_answers_alive_checks():
    first = socket.create_connection((ECU, 13400), timeout=3)
    first.sendall(doip_msg(0x0005, struct.pack(">HBL", 0x0E00, 0, 0)))
    assert first.recv(64)[12] == 0x10  # routing activated

    result = {}
    def second():
        try:
            DoIPClient(ECU, ECU_ADDR, client_logical_address=0x0E00)
        except ConnectionRefusedError as e:
            result["refused"] = str(e)
    t = threading.Thread(target=second)
    t.start()
    req = first.recv(64)  # the ECU asks the first tester whether it is still there
    assert req[2:4] == b"\x00\x07"
    first.sendall(doip_msg(0x0008, struct.pack(">H", 0x0E00)))
    t.join(3)
    assert "refused" in result  # 0x03: source address already active
    first.close()


def test_bad_header_gets_a_generic_nack_and_close():
    s = socket.create_connection((ECU, 13400), timeout=2)
    s.sendall(bytes([0x02, 0x00, 0x80, 0x01, 0, 0, 0, 0]))  # inverse version byte wrong
    reply = s.recv(64)
    assert reply[2:4] == b"\x00\x00" and reply[8] == 0x00  # generic NACK, incorrect pattern
    assert s.recv(64) == b""  # then the ECU closes the socket
    s.close()


def test_diagnostic_message_to_an_unknown_target_is_nacked():
    doip = DoIPClient(ECU, ECU_ADDR)
    doip._ecu_logical_address = 0x2222
    with pytest.raises(IOError, match="0x03|UnknownTargetAddress|negative"):
        doip.send_diagnostic(bytes([0x3E, 0x00]))
    doip.close()


# ---- UDS (ISO 14229-1) ----------------------------------------------------------------------------

def test_identification_and_live_qnx_data(uds):
    assert did(uds, 0xF190) == VIN
    assert did(uds, 0xF189) == "qnx-diag 1.0"
    assert did(uds, 0x0104).startswith("QNX 8.0")
    assert did(uds, 0x0100) > 0          # uptime, s
    assert did(uds, 0x0101) > 32         # free memory, MiB (stat("/proc"))
    assert did(uds, 0x0102) > 5          # processes in /proc
    assert 0 <= did(uds, 0x0103) <= 100  # CPU load from procnto's idle threads


def test_cpu_load_follows_real_load(uds):
    pids = qnx("for i in 1 2; do on -p 5 sh -c 'while :; do :; done' >/dev/null 2>&1 & echo $!; done").split()
    try:
        time.sleep(2.5)
        assert did(uds, 0x0103) >= 80  # two busy loops on the VM's two CPUs
    finally:
        qnx("kill -9 " + " ".join(pids))
    time.sleep(2.5)
    assert did(uds, 0x0103) < 50


def test_unknown_did_and_tester_present(uds):
    assert nrc(uds.read_data_by_identifier, 0x1234) == 0x31  # requestOutOfRange
    assert uds.tester_present().positive


def test_raw_negative_responses():
    doip = DoIPClient(ECU, ECU_ADDR)
    doip.send_diagnostic(bytes([0xBA]))
    assert doip.receive_diagnostic() == bytes([0x7F, 0xBA, 0x11])  # serviceNotSupported
    doip.send_diagnostic(bytes([0x10]))
    assert doip.receive_diagnostic() == bytes([0x7F, 0x10, 0x13])  # incorrectMessageLength
    doip.send_diagnostic(bytes([0x10, 0x09]))
    assert doip.receive_diagnostic() == bytes([0x7F, 0x10, 0x12])  # subFunctionNotSupported
    doip.send_diagnostic(bytes([0x3E, 0x80]))                      # suppressPosRspMsgIndicationBit
    with pytest.raises(TimeoutError):
        doip.receive_diagnostic(timeout=0.5)
    doip.close()


def test_sessions_and_s3_timeout(uds):
    assert did(uds, 0xF186) == 1
    uds.change_session(3)
    assert did(uds, 0xF186) == 3
    time.sleep(5.5)  # no request for longer than S3 (5 s)
    assert did(uds, 0xF186) == 1


def test_write_needs_extended_session_and_security(uds):
    assert nrc(uds.write_data_by_identifier, 0xF198, "WS-0042   ") == 0x7F  # not in this session
    uds.change_session(3)
    assert nrc(uds.write_data_by_identifier, 0xF198, "WS-0042   ") == 0x33  # securityAccessDenied
    uds.unlock_security_access(1)
    uds.write_data_by_identifier(0xF198, "WS-0042   ")
    assert did(uds, 0xF198) == "WS-0042   "


def test_wrong_keys_lock_out_security_access():
    doip = DoIPClient(ECU, ECU_ADDR)
    doip.send_diagnostic(bytes([0x10, 0x03])); doip.receive_diagnostic()
    codes = []
    for _ in range(3):
        doip.send_diagnostic(bytes([0x27, 0x01])); doip.receive_diagnostic()
        doip.send_diagnostic(bytes([0x27, 0x02, 0, 0, 0, 0]))
        codes.append(doip.receive_diagnostic()[2])
    assert codes == [0x35, 0x35, 0x36]  # invalidKey, invalidKey, exceededNumberOfAttempts
    doip.send_diagnostic(bytes([0x27, 0x01]))
    assert doip.receive_diagnostic()[2] == 0x37  # requiredTimeDelayNotExpired
    doip.close()
    time.sleep(10.5)  # let the lockout expire for the other tests


def test_routing_taken_over_from_a_tester_that_no_longer_answers():
    stale = DoIPClient(ECU, ECU_ADDR)  # never reads again: cannot answer the alive check
    t = time.monotonic()
    fresh = DoIPClient(ECU, ECU_ADDR)
    assert 0.4 < time.monotonic() - t < 2  # waited for T_TCP_Alive_Check (500 ms)
    fresh.close()
    stale.close()


def test_dtc_set_when_a_supervised_process_dies(uds):
    restore_brake(uds)
    assert dtcs(uds) == {} and did(uds, 0x0110) & 1
    qnx("slay -s SEGV brake_monitor")
    time.sleep(0.3)
    assert did(uds, 0x0110) & 1 == 0
    assert dtcs(uds) == {DTC_BRAKE: 0x2F}  # testFailed, thisCycle, pending, confirmed, sinceClear
    assert uds.get_number_of_dtc_by_status_mask(0x01).service_data.dtc_count == 1


def test_soft_reset_restarts_the_service_and_keeps_the_dtc_confirmed(uds):
    qnx("slay -s SEGV brake_monitor 2>/dev/null; true")
    time.sleep(0.3)
    uds.change_session(3)
    assert nrc(uds.ecu_reset, 3) == 0x33  # locked
    uds.unlock_security_access(1)
    restarts = did(uds, 0x0111)
    uds.ecu_reset(3)
    time.sleep(0.4)
    assert did(uds, 0x0110) & 1
    assert did(uds, 0x0111) == restarts + 1
    assert dtcs(uds)[DTC_BRAKE] == 0x2E  # no longer failing, still confirmed
    assert did(uds, 0xF186) == 1         # a reset ends the extended session
    uds.clear_dtc(0xFFFFFF)
    assert dtcs(uds) == {}


def test_clear_keeps_a_fault_that_is_still_present(uds):
    qnx("slay -s SEGV brake_monitor")
    time.sleep(0.3)
    uds.clear_dtc(0xFFFFFF)
    assert DTC_BRAKE in dtcs(uds)  # the service is still down: detected again
    restore_brake(uds)
    assert dtcs(uds) == {}


def test_dtc_setting_off_suppresses_new_dtcs(uds):
    restore_brake(uds)
    uds.change_session(3)
    uds.control_dtc_setting(2)  # off, e.g. during reprogramming
    qnx("slay -s SEGV brake_monitor")
    time.sleep(0.3)
    assert dtcs(uds) == {}
    uds.unlock_security_access(1)
    uds.ecu_reset(3)  # also turns DTC setting back on with the default session
    time.sleep(0.4)
    assert did(uds, 0x0110) & 1


def test_self_test_routine(uds):
    restore_brake(uds)
    assert uds.start_routine(0x0201).service_data.routine_status_record == b"\x00"
    qnx("slay -s SEGV brake_monitor")
    time.sleep(0.3)
    assert uds.start_routine(0x0201).service_data.routine_status_record == b"\x01"  # a service down
    assert uds.get_routine_result(0x0201).service_data.routine_status_record == b"\x01"
    restore_brake(uds)


def test_hard_reset_is_refused_unless_enabled(uds):
    uds.change_session(3)
    uds.unlock_security_access(1)
    assert nrc(uds.ecu_reset, 1) == 0x22  # conditionsNotCorrect: started without -R
