# Devpost submission: qnx-diag

- **Project name:** qnx-diag
- **Elevator pitch:** Vehicle diagnostics for QNX ECUs: a UDS-over-DoIP server that turns a crashed process into a fault code in under a millisecond, checked by the industry's standard tools.
- **Category:** Automotive & Mobility
- **Repository:** https://github.com/23092-ctrl/qnx-diag
- **Video:** https://youtu.be/ChsJALdolNw
- **Built with:** qnx, c, uds, doip, python, wireshark, qemu

---

## Inspiration

Every computer in a vehicle has to answer diagnostic testers: on the production line, in the
workshop, and remotely before an over-the-air update. The standard is UDS (ISO 14229-1), carried
over Ethernet by DoIP (ISO 13400-2). QNX runs in more than 275 million vehicles, and in a
software-defined vehicle more and more functions are processes on a QNX computer. When one of
them crashes, that is a vehicle fault: it has to become a fault code a technician can read,
with the right status, and be repairable through the same diagnostic session. Every
manufacturer builds or buys that layer. I wanted to show what it looks like when it is built on
what QNX gives you for free.

## What it does

qnx-diag is a diagnostic server for QNX ECUs that diagnoses the QNX system itself.

- **DoIP (ISO 13400-2):** vehicle identification (plain, by EID, by VIN), entity status, power
  mode, routing activation with the alive check, diagnostic messages with acknowledgements,
  generic NACKs.
- **UDS (ISO 14229-1):** sessions with the S3 timeout, security access with attempt counter and
  lockout, read and write data by identifier, read and clear DTCs, ECU reset, a self-test
  routine, tester present, DTC setting control, negative responses and suppressPosRsp.
- **Fault codes from QNX:** when a supervised process terminates, its DTC is set with status
  0x2F (failed, pending, confirmed). An ECU reset restarts the process; the DTC then stays
  confirmed but no longer failing (0x2E) until cleared, as ISO 14229 specifies. Clearing a
  fault that is still present sets it again at once.
- **Live QNX data:** OS release, uptime, free memory, process count, CPU load, service state.

The demo: a workshop tester finds the vehicle, reads live data, then the brake monitor crashes.
QNX notifies qnx-diag, the fault code appears, the technician is refused a reset until they
unlock the ECU with seed and key, the reset restarts the service, the self-test passes and the
fault memory is cleared.

## How we built it (and where QNX is used)

| QNX feature | Use | Where |
|---|---|---|
| `procmgr_event_notify_add(PROCMGR_EVENT_PROCESS_DEATH)`, pulse registered with `MsgRegisterEvent(SYSMGR_COID)` | procnto tells qnx-diag the moment any process dies | `src/qnx_sys.c` |
| `SCHED_FIFO` thread blocked in `MsgReceivePulse` | sets the DTC as soon as the pulse arrives | `src/qnx_sys.c`, `src/main.c` |
| `devctl(DCMD_PROC_TIDSTATUS)` on `/proc/1/as`, syspage `num_cpu` | CPU load from procnto's idle threads | `src/qnx_sys.c` |
| `stat("/proc")` | free system memory (QNX reports it as the size) | `src/qnx_sys.c` |
| `posix_spawn`, `waitpid`, `sysmgr_reboot()` | service restart on soft reset; hard reset | `src/qnx_sys.c`, `src/uds.c` |
| `qcc` (`gcc_ntox86_64`), `mkqnximage`, QEMU | toolchain and target | `Makefile`, `scripts/` |

About 1,200 lines of C for the server (1,250 with the demo service and the fault injector), no dependencies beyond QNX's libc and libsocket.

## Results (QNX 8.0 in QEMU with KVM, laptop)

- **20 / 20 conformance tests** with two widely used open-source testers, udsoncan (ISO 14229)
  and python-doipclient (ISO 13400): discovery, routing activation and alive check, malformed
  headers, every UDS service, 10 negative response codes, S3 timeout, security lockout, the DTC
  lifecycle, DTC setting control, CPU load under real load.
- **Wireshark's own DoIP and UDS dissectors decode the session with 0 malformed frames and 0
  errors** (capture in `docs/demo-session.pcap`).
- **Fuzzed: 17.8 million inputs** to the DoIP and UDS code under AddressSanitizer and
  UndefinedBehaviorSanitizer, **0 crashes, 0 errors**; 94.9 % of `uds.c` lines covered.
- **Fault to DTC: 0.84 ms median** (SIGKILL, measured on QNX's monotonic clock, max 1.0 ms);
  ~24 ms for a SIGSEGV, because QNX writes the core dump first; ~0.1 ms from procnto's
  notification to the DTC.

## Challenges

- **Doing it the QNX way.** The first version checked for deaths in the network loop's 100 ms
  poll timeout. Moving it to a real-time thread blocked on procnto's pulse took the delay from
  up to 100 ms to about 0.1 ms after the notification.
- **Following the standard, not just the happy path.** The standard testers exposed what I had
  missed, such as the DoIP alive check before refusing a second connection.
- **Proving conformance without capture rights.** A small relay records the session as a pcap
  so Wireshark can decode it.

## Accomplishments

A QNX ECU that a workshop's standard tools understand, and that knows its own faults in under a
millisecond; conformance shown by third-party testers and Wireshark, not only by my own tests.

## What we learned

QNX already has the hard parts of ECU self-diagnosis: the process manager knows when anything
dies, and message passing delivers it to a real-time thread without polling.

## What's next

UDS 0x29 certificate authentication and DoIP over TLS; flashing services (0x34/0x36/0x37) for
over-the-air updates; DTC snapshots and persistence across reboots; a CAN / ISO-TP transport;
supervising with QNX's High Availability Manager.

## Limits (stated plainly)

The seed/key algorithm is a public demo algorithm; no flashing; no CAN; DTCs are not kept across
reboots; measured in a VM, not on vehicle hardware.

## Notes for the judges

- Solo project, written during the submission period; MIT licensed.
- I also submitted **QNX Maritime Supervisor** (Robotics & Medical). The two projects share no
  code; this one is an automotive diagnostic server, the other a real-time safety supervisor for
  a boat.
- Built with Claude Code (Anthropic's Claude), directed, reviewed and tested by me. Video
  narration: Piper TTS with the public-domain LJ Speech voice.
