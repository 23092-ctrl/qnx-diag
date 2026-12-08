"""Measures, on the QNX target, the time from a fault (a signal sent by faultinject) to the DTC
being set by qnx-diag, both on QNX's CLOCK_MONOTONIC. Between runs, the service is restarted
the way a workshop tester would: extended session, security access, ECUReset softReset.

    .venv/bin/python scripts/measure_latency.py [runs] [signal]    (default 20, 11 = SIGSEGV)
"""
import re
import statistics
import struct
import subprocess
import sys
import time

import udsoncan
from doipclient import DoIPClient
from doipclient.connectors import DoIPClientUDSConnector
from udsoncan.client import Client

runs = int(sys.argv[1]) if len(sys.argv) > 1 else 20
sig = sys.argv[2] if len(sys.argv) > 2 else "11"
qnx = lambda c: subprocess.run(["ssh", "-o", "LogLevel=ERROR", "-p", "2222", "root@localhost", c],
                               capture_output=True, text=True).stdout


def key_for(level, seed, params=None):
    s = struct.unpack(">L", seed)[0] ^ 0x5A3C96E1
    return struct.pack(">L", ((s << 7) | (s >> 25)) & 0xFFFFFFFF)


cfg = dict(udsoncan.configs.default_client_config, security_algo=key_for)


def restart_service():
    doip = DoIPClient("127.0.0.1", 0x1001)
    with Client(DoIPClientUDSConnector(doip), config=cfg) as c:
        c.change_session(3)
        c.unlock_security_access(1)
        c.ecu_reset(3)
        time.sleep(0.4)
        c.clear_dtc(0xFFFFFF)
    doip.close()


restart_service()  # start from a healthy ECU
print(f"signal {sig} to brake_monitor, {runs} runs; times on QNX CLOCK_MONOTONIC", flush=True)
total, after_notify = [], []
for i in range(runs):
    out = qnx(f"/tmp/faultinject brake_monitor {sig}; sleep 0.3; tail -2 /tmp/qnx-diag.log")
    t_sig = int(re.search(r"sent to .* at t=(\d+) ns", out).group(1))
    m = re.search(r"set at t=(\d+) ns \(([\d.]+) us after", out)
    total.append((int(m.group(1)) - t_sig) / 1e6)
    after_notify.append(float(m.group(2)))
    print(f"  run {i + 1:2d}: fault -> DTC {total[-1]:6.2f} ms   (notification -> DTC {after_notify[-1]:6.1f} us)",
          flush=True)
    restart_service()

def summary(xs, unit):
    xs = sorted(xs)
    return (f"median {statistics.median(xs):.2f} {unit}, min {xs[0]:.2f}, "
            f"p95 {xs[int(0.95 * (len(xs) - 1))]:.2f}, max {xs[-1]:.2f}")

print(f"  fault -> DTC set:                 {summary(total, 'ms')}")
print(f"  death notification -> DTC set:    {summary(after_notify, 'us')}")
