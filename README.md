# qnx-diag

**Vehicle diagnostics for QNX ECUs: a UDS (ISO 14229-1) diagnostic server over DoIP
(ISO 13400-2), running on QNX 8.0, that diagnoses the QNX system itself.** When a critical
process dies, QNX tells the diagnostic server, which sets a fault code (DTC) in under a
millisecond; a workshop tester reads it, unlocks the ECU, restarts the service and clears the
fault, with the same standard tools it uses on any car.

Built for the QNX Global Hackathon 2026, category **Automotive & Mobility**.

**Demo video (2 min):** https://youtu.be/ChsJALdolNw

**Codelab (45 min):** [know within a millisecond that a process died](codelab/README.md): the death
notification at the heart of this project, step by step, with its QNX 8 trap and measurements.

## The problem

Every ECU in a vehicle must answer diagnostic testers: on the production line, in the workshop,
and remotely for over-the-air updates. The standard is UDS (ISO 14229-1), carried over Ethernet
by DoIP (ISO 13400-2) in modern vehicles. Software-defined vehicles run more and more of their
functions as processes on central computers, and QNX runs in more than 275 million vehicles
([QNX, 2026](https://finviz.com/news/254993/qnx-embedded-technology-now-powering-more-than-275-million-vehicles-on-the-road)).
A process crash there is a vehicle fault: it must become a fault code that a technician can read, with
the right status, and it must be fixable through the same diagnostic session.

qnx-diag is that diagnostic server, built on what QNX provides: the process manager tells it
the instant a supervised process dies, a real-time thread turns that into a DTC, and live system
data come straight from QNX.

## What it does

| | |
|---|---|
| **DoIP** (ISO 13400-2), UDP and TCP 13400 | Vehicle identification (plain, by EID, by VIN), entity status, diagnostic power mode, routing activation with alive check, diagnostic messages with positive/negative acknowledgement, generic NACKs |
| **UDS** (ISO 14229-1) | Sessions (0x10) with S3 timeout, security access (0x27) with attempt counter and lockout, read/write data by identifier (0x22/0x2E), read/clear DTCs (0x19/0x14), ECU reset (0x11), routine control (0x31), tester present (0x3E), control DTC setting (0x85), negative responses and suppressPosRsp |
| **Fault codes from QNX** | A supervised process that terminates sets its DTC (status 0x2F: testFailed, pending, confirmed). After a reset restarts it, the DTC stays confirmed but no longer failing (0x2E) until cleared, as ISO 14229 specifies. Clearing a fault that is still present sets it again at once |
| **Live QNX data** | OS release, uptime, free memory, process count, CPU load, state of supervised services, restart count |

### Where QNX is used

| What | How | Where |
|---|---|---|
| Process death → DTC | `procmgr_event_notify_add(PROCMGR_EVENT_PROCESS_DEATH)` with a registered pulse (`MsgRegisterEvent` on `SYSMGR_COID`); a `SCHED_FIFO` thread blocked in `MsgReceivePulse` sets the DTC the moment it arrives | `src/qnx_sys.c` (`qnx_monitor_start`, `monitor_thread`), `src/main.c` (`on_process_death`) |
| CPU load | Running time of procnto's idle threads (one per CPU) via `devctl(DCMD_PROC_TIDSTATUS)` on `/proc/1/as`, CPU count from the syspage | `src/qnx_sys.c` (`idle_ns`, `qnx_sys_tick`) |
| Free memory | On QNX, `stat("/proc")` reports free system memory as the size | `src/qnx_sys.c` (`qnx_free_mem_mib`) |
| Service restart | `posix_spawn` and reaping with `waitpid`; ECUReset softReset restarts what is down | `src/qnx_sys.c`, `src/uds.c` (`uds_tick`) |
| ECUReset hardReset | `sysmgr_reboot()`, only when started with `-R` | `src/uds.c` |
| Toolchain and target | `qcc` (`gcc_ntox86_64`), QNX 8.0 in QEMU made with `mkqnximage` | `Makefile`, `scripts/run-qemu.sh` |

## Results

All measured on QNX 8.0 (x86_64) in QEMU with KVM, on a laptop.

**Conformance with standard testers.** `tests/test_ecu.py` drives the ECU with two widely used
open-source testers, [doipclient](https://github.com/jacobschaer/python-doipclient) (ISO
13400-2) and [udsoncan](https://github.com/pylessard/python-udsoncan) (ISO 14229-1): **20 tests,
all passing**. They cover discovery, routing activation (including taking over an address whose
tester no longer answers the alive check, and refusing it while it does), malformed DoIP headers,
unknown target addresses, every UDS service above, negative response codes (0x11, 0x12, 0x13,
0x22, 0x31, 0x33, 0x35, 0x36, 0x37, 0x7F), suppressPosRsp, the S3 timeout, the security lockout,
the DTC lifecycle, DTC setting control, and a CPU-load reading that follows real load.

**Wireshark decodes it.** `scripts/doip_recorder.py` relays a tester session unchanged and
writes it as a pcap (so no capture rights are needed); Wireshark's own DoIP and UDS dissectors
decode all of it: 59 frames, 56 DoIP, 40 UDS, **0 malformed, 0 errors**, including
`Report DTC by Status Mask ... 0x9a0011:0x2f` and `ECU Reset (NRC: Security Access Denied)`.
The capture is in `docs/demo-session.pcap`, the decoded list in `docs/demo-session.txt`.

**Fuzzing.** The DoIP and UDS code is fuzzed on the host with libFuzzer, AddressSanitizer and
UndefinedBehaviorSanitizer (`fuzz/`, `make fuzz`): the real `src/main.c` DoIP functions and
`src/uds.c`, with only the QNX system calls replaced by stand-ins (`fuzz/stubs.c`). The DoIP
target feeds arbitrary bytes through a real socket pair to `handle_tcp()` and `handle_udp()`; the
UDS target sends sequences of requests, including a valid security unlock so the code behind
the lock is reached too. **17.8 million inputs (3.9 M DoIP, 13.9 M UDS), 0 crashes and 0
sanitizer errors.** Coverage of the corpus: DoIP parsing functions 93-100 % of lines (the alive
check, which needs two connections, is not reached); `uds.c` 94.9 % of lines, 100 % of functions.

**Fault to DTC.** `scripts/measure_latency.py` sends a signal to the supervised process with
`faultinject` and compares the time with the DTC timestamp logged by qnx-diag, both on QNX's
`CLOCK_MONOTONIC`; 20 runs each:

| Fault | Fault → DTC set (median) | Max | Death notification → DTC set (median) |
|---|---|---|---|
| Process killed (SIGKILL) | **0.88 ms** | 1.22 ms | 107 µs |
| Process crashes (SIGSEGV) | 23.9 ms | 26.6 ms | 108 µs |

A crashing process takes longer to die because QNX first writes its core file (the `dumper`
service); once procnto reports the death, the DTC is set in about 0.1 ms. An earlier version
checked for deaths in the network loop's 100 ms timeout; the dedicated thread removed that wait.

## Demo

`scripts/demo_tester.py` is a workshop session, with the same tools:

```
1. Find the vehicle on the network (DoIP, UDP 13400)
   VIN QNXDIAGDEMO000001, ECU logical address 0x1001
2. Connect and read live data from the QNX ECU (UDS 0x22)
   software qnx-diag 1.0, QNX 8.0.0, up 351 s
   free memory 866 MiB, 19 processes, CPU 0 %
   brake_monitor running: yes   fault codes: none
3. On the ECU, the brake monitor crashes (SIGSEGV)
   brake_monitor running: no   fault codes (UDS 0x19): 0x9A0011 status 0x2F
4. The technician tries to repair without unlocking
   ECU reset refused: SecurityAccessDenied
5. Unlock with seed and key (UDS 0x27), then reset (UDS 0x11)
   security unlocked
   brake_monitor running: yes, restarts 1   fault codes: 0x9A0011 status 0x2E
6. Self-test (UDS 0x31), then clear the fault memory (UDS 0x14)
   self-test: passed
   fault codes: none
```

## Build and run

Tested with **QNX SDP 8.0** (non-commercial QNX Everywhere license), target **x86_64 in QEMU**
with KVM, toolchain **qcc / GCC 12.2.0 (`gcc_ntox86_64`)**, on an Arch Linux host (Ubuntu
22.04/24.04 are QNX's supported hosts). Python 3.10+ on the host for the tester.

```bash
# 1. Build for QNX
bash
source ~/qnx800/qnxsdp-env.sh
make                                   # build/qnx-diag, build/brake_monitor, build/faultinject

# 2. A QNX 8.0 VM (once), booted with DoIP forwarded to 127.0.0.1:13400
mkdir -p ~/qnx-vm && (cd ~/qnx-vm && mkqnximage --type=qemu --arch=x86_64 --hostname=boat \
    --ip=dhcp --ssh-ident=$HOME/.ssh/id_ed25519.pub)
scripts/run-qemu.sh

# 3. Start the ECU on QNX: qnx-diag supervising brake_monitor (DTC 0x9A0011)
scripts/start-ecu.sh

# 4. Tester on the host
python3 -m venv .venv && .venv/bin/pip install udsoncan doipclient pytest
.venv/bin/python scripts/demo_tester.py
.venv/bin/python -m pytest tests/ -v
.venv/bin/python scripts/measure_latency.py 20 9
```

`qnx-diag [-v VIN] [-a logical-address] [-R] [-s name:dtc:command]...`: `-s` supervises a
process and gives its DTC, e.g. `-s "brake_monitor:9A0011:/tmp/brake_monitor"`; `-R` lets
ECUReset hardReset reboot QNX.

### Data identifiers and routine

| DID | Content | | DID | Content |
|---|---|---|---|---|
| F190 | VIN | | 0100 | uptime, s |
| F189 | software version | | 0101 | free memory, MiB |
| F18C | ECU serial (hostname) | | 0102 | number of processes |
| F186 | active session | | 0103 | CPU load, % |
| F198 | repair shop code (writable: extended session + security) | | 0104 | OS release |
| | | | 0110 | supervised services running (bit mask) |
| | | | 0111 | service restarts |

Routine 0x0201 (self-test): bit 0 a supervised service is down, bit 1 free memory below 32 MiB,
bit 2 /tmp not writable; 0 = passed.

## Limits

- **Security:** the seed/key algorithm (`uds_key_for_seed` in `src/uds.c`) is a public demo
  algorithm; a production ECU uses its manufacturer's secret algorithm or certificate-based
  authentication (UDS 0x29), and DoIP over TLS (ISO 13400-2:2019, port 3496). Neither is here.
- **Scope:** no flashing (0x34/0x36/0x37), no periodic DIDs, no CAN / ISO-TP transport, no DTC
  snapshot or extended data, DTCs not kept across reboots; one ECU address per server.
- **Measured in a VM**, not on vehicle hardware.

## Layout

| Path | Contents |
|---|---|
| `src/main.c` | DoIP transport (UDP and TCP), main loop |
| `src/uds.c` | UDS services, sessions, security, DTC memory |
| `src/qnx_sys.c` | QNX layer: death notification thread, CPU, memory, processes, service start |
| `src/brake_monitor.c` | Stand-in critical service (10 ms periodic task, SCHED_FIFO 40) |
| `src/faultinject.c` | Sends a signal by process name and prints the time (for latency) |
| `scripts/run-qemu.sh`, `scripts/start-ecu.sh` | QNX VM with DoIP forwarded; deploy and start the ECU |
| `scripts/demo_tester.py` | Workshop session with doipclient and udsoncan |
| `codelab/` | Codelab: know within a millisecond that a process died (tested on QNX 8.0) |
| `scripts/measure_latency.py` | Fault → DTC timing |
| `scripts/doip_recorder.py` | Relay that records a session as a pcap for Wireshark |
| `tests/test_ecu.py` | 20 conformance tests |
| `fuzz/` | libFuzzer targets (DoIP, UDS), QNX stand-ins, seed corpora |
| `docs/` | Wireshark capture of the demo session and its decoded list |

## License and credits

MIT. Built with Claude Code (Anthropic's Claude), directed, reviewed and tested by the author.
The testers are [udsoncan](https://github.com/pylessard/python-udsoncan) and
[python-doipclient](https://github.com/jacobschaer/python-doipclient), used unchanged.
