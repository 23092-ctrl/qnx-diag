"""A workshop tester session against the QNX ECU, with standard open-source tools: doipclient
(ISO 13400-2) and udsoncan (ISO 14229-1). Used for the demo video and the Wireshark capture.

    .venv/bin/python scripts/demo_tester.py [--ecu 127.0.0.1] [--pause 1.2]
"""
import argparse
import logging
import struct
import subprocess
import time

import udsoncan
from doipclient import DoIPClient
from doipclient.connectors import DoIPClientUDSConnector
from udsoncan.client import Client
from udsoncan.exceptions import NegativeResponseException

B, G, R, Y, D, N = "\033[1m", "\033[32m", "\033[31m", "\033[33m", "\033[2m", "\033[0m"


def key_for(level, seed, params=None):
    s = struct.unpack(">L", seed)[0] ^ 0x5A3C96E1
    return struct.pack(">L", ((s << 7) | (s >> 25)) & 0xFFFFFFFF)


CONFIG = dict(udsoncan.configs.default_client_config)
CONFIG["security_algo"] = key_for
CONFIG["data_identifiers"] = {
    0xF190: udsoncan.AsciiCodec(17), 0xF189: udsoncan.AsciiCodec(12), 0xF198: udsoncan.AsciiCodec(10),
    0x0100: ">L", 0x0101: ">L", 0x0102: ">H", 0x0103: ">B", 0x0104: udsoncan.AsciiCodec(16),
    0x0110: ">B", 0x0111: ">H",
}


def main():
    logging.disable(logging.CRITICAL)  # udsoncan logs refusals; the demo shows them itself
    ap = argparse.ArgumentParser()
    ap.add_argument("--ecu", default="127.0.0.1")
    ap.add_argument("--pause", type=float, default=1.2)
    a = ap.parse_args()

    def step(text):
        time.sleep(a.pause)
        print(f"\n{B}{text}{N}", flush=True)

    def did(c, d):
        v = c.read_data_by_identifier(d).service_data.values[d]
        return v[0] if isinstance(v, tuple) else v

    def dtcs(c):
        r = c.get_dtc_by_status_mask(0xFF).service_data.dtcs
        return ", ".join(f"{R}0x{x.id:06X}{N} status 0x{x.status.get_byte_as_int():02X}" for x in r) or f"{G}none{N}"

    step("1. Find the vehicle on the network (DoIP, UDP 13400)")
    _, ann = DoIPClient.get_entity(ecu_ip_address=a.ecu)
    print(f"   VIN {ann.vin}, ECU logical address 0x{ann.logical_address:04X}")

    doip = DoIPClient(a.ecu, ann.logical_address)
    with Client(DoIPClientUDSConnector(doip), config=CONFIG) as c:
        step("2. Connect and read live data from the QNX ECU (UDS 0x22)")
        print(f"   software {did(c, 0xF189)}, {did(c, 0x0104).strip()}, up {did(c, 0x0100)} s")
        print(f"   free memory {did(c, 0x0101)} MiB, {did(c, 0x0102)} processes, CPU {did(c, 0x0103)} %")
        print(f"   brake_monitor running: {'yes' if did(c, 0x0110) & 1 else 'no'}   fault codes: {dtcs(c)}")

        step("3. On the ECU, the brake monitor crashes (SIGSEGV)")
        subprocess.run(["ssh", "-o", "LogLevel=ERROR", "-p", "2222", "root@localhost",
                        "slay -s SEGV brake_monitor"], capture_output=True)
        time.sleep(0.3)
        print(f"   {D}QNX notifies the diagnostic server of the process death{N}")
        print(f"   brake_monitor running: {R}no{N}   fault codes (UDS 0x19): {dtcs(c)}")

        step("4. The technician tries to repair without unlocking")
        try:
            c.change_session(3)
            c.ecu_reset(3)
        except NegativeResponseException as e:
            print(f"   ECU reset refused: {Y}{e.response.code_name}{N}")

        step("5. Unlock with seed and key (UDS 0x27), then reset (UDS 0x11)")
        c.unlock_security_access(1)
        print(f"   {G}security unlocked{N}")
        c.ecu_reset(3)
        time.sleep(0.5)
        print(f"   brake_monitor running: {G}{'yes' if did(c, 0x0110) & 1 else 'no'}{N}, "
              f"restarts {did(c, 0x0111)}   fault codes: {dtcs(c)}")
        print(f"   {D}0x2E: no longer failing, still confirmed until cleared{N}")

        step("6. Self-test (UDS 0x31), then clear the fault memory (UDS 0x14)")
        r = c.start_routine(0x0201).service_data.routine_status_record
        verdict = f"{G}passed{N}" if r == bytes([0]) else f"{R}failed 0x{r.hex()}{N}"
        print(f"   self-test: {verdict}")
        c.clear_dtc(0xFFFFFF)
        print(f"   fault codes: {dtcs(c)}")
    doip.close()
    time.sleep(a.pause)


if __name__ == "__main__":
    main()
