# Codelab: know within a millisecond that a process died, on QNX 8.0

*Written December 2026 for the QNX Global Hackathon. Every command and output below was run on
QNX SDP 8.0 (x86_64) in QEMU on a Linux laptop.*

In a car, a robot or a medical device, a critical service that crashes must be noticed at once:
to switch to a backup, go to a safe state, or record a diagnostic trouble code. Polling a
process list every 100 ms is slow and wasteful. QNX's **process manager** can instead send you a
**pulse** the moment any process ends. You will:

- subscribe to process deaths with `procmgr_event_notify_add()`, and meet the QNX 8 rule that
  makes this silently fail if you skip one call (`MsgRegisterEvent()` on `SYSMGR_COID`);
- find out *which* process ended, including the zombie case that fools `kill(pid, 0)`;
- measure it: about **0.5 ms** from the fatal signal to your code knowing, and find out why a
  segmentation fault takes **40 times longer** than `kill -9` on a stock image.

> **A series of three QNX 8.0 codelabs**, each standalone, all run in QEMU with no hardware:
>
> | # | Codelab | QNX features |
> |---|---|---|
> | 1 | [A real-time watchdog](https://github.com/23092-ctrl/qnx-maritime-supervisor/tree/main/codelab) | pulses, message passing, a resource manager, priorities |
> | 2 | **Know within a millisecond that a process died** (this one) | process-manager events, registered events, `/proc`, zombies, `dumper` |
> | 3 | [Your first PCI driver](https://github.com/23092-ctrl/qnx-virtio-console/tree/main/codelab) | `libpci`, DMA memory, virtqueues, interrupts as pulses |

Time: about 45 minutes, most of it the one-time setup.

| Step | Time | You will learn |
|---|---|---|
| [0. A QNX target in QEMU](#step-0-a-qnx-target-in-qemu) | 20 min | Build and boot a QNX 8.0 image, no root, no hardware |
| [1. A pulse for every death](#step-1-a-pulse-for-every-death) | 10 min | `procmgr_event_notify_add`, `MsgRegisterEvent`, `SYSMGR_COID`, `MsgReceivePulse` |
| [2. Which one died?](#step-2-which-one-died) | 10 min | `/proc/<pid>/exefile`, `DCMD_PROC_INFO`, zombies, real-time priority |
| [3. Where do 22 ms go?](#step-3-where-do-22-ms-go) | 5 min | `dumper`, and what a crash costs before anyone knows |
| [Exercises](#exercises) | open | Restart the service; measure under load; turn deaths into diagnostic codes |

```mermaid
flowchart LR
    V["victim<br/>(critical service)"] -- "killed / crashes" --> P["process manager<br/>(procnto)"]
    P -- "pulse: a process ended" --> W["02_watch<br/>SCHED_FIFO, blocked in MsgReceivePulse"]
    W -- "checks its list" --> R["victim (pid ...) ended<br/>+ timestamp"]
```

## What you need

- A Linux host (Ubuntu 22.04/24.04 are officially supported; this was written on Arch Linux)
  with QEMU (`qemu-system-x86_64`); `/dev/kvm` access makes it fast.
- A free non-commercial QNX license from [QNX Everywhere](https://qnx.software/en/developers/get-started/qnx-everywhere),
  and **QNX SDP 8.0** installed with the QNX Software Center (default location `~/qnx800`).
- The code: [`codelab/`](.) in this repository.

| File | What it is |
|---|---|
| [`01_death.c`](01_death.c) | Step 1: print a line for every process that ends |
| [`02_watch.c`](02_watch.c) | Step 2: watch processes by name, report which one ended and when |
| [`victim.c`](victim.c) | A stand-in critical service: a 10 ms periodic task at priority 30 |
| [`crash.c`](crash.c) | Sends a signal to a process by name and prints when, on the same clock |
| [`load-test.sh`](load-test.sh) | Exercise 2: kills the victim while busy loops fill the CPUs |

## Step 0: a QNX target in QEMU

Load the SDP environment (the script is written for **bash**; from zsh, run `bash` first), and
build a QEMU image with `mkqnximage`, which ships with the SDP:

```bash
bash
source ~/qnx800/qnxsdp-env.sh
mkdir -p ~/qnx-vm && cd ~/qnx-vm
mkqnximage --type=qemu --arch=x86_64 --hostname=boat --ip=dhcp \
           --ssh-ident=$HOME/.ssh/id_ed25519.pub
```

`mkqnximage --run` would boot it with a network bridge, which needs root.
[`scripts/run-qemu.sh`](../scripts/run-qemu.sh) boots the same image with QEMU's user-mode
networking instead, with ssh forwarded to port 2222:

```bash
cd ~/projects/qnx-diag                  # wherever you cloned this repository
scripts/run-qemu.sh
sleep 10 && ssh -p 2222 root@localhost uname -a
# QNX boat 8.0.0 2026/10/30-09:10:05EDT x86pc x86_64
cd codelab && make                      # 01_death, 02_watch, crash, victim
scp -P 2222 01_death 02_watch crash victim load-test.sh root@localhost:/tmp/
ssh -p 2222 root@localhost
```

The rest runs on QNX, in that ssh session, in `/tmp`.

> **Checkpoint:** `uname -a` prints `QNX ... 8.0.0` and `make` prints four `qcc` lines with no
> warnings. If ssh is refused, wait: `~/qnx-vm/console.log` ends with `Startup complete` when
> QNX is up.

## Step 1: a pulse for every death

[`01_death.c`](01_death.c) asks the process manager for a pulse whenever any process ends:

```c
int chid = ChannelCreate(_NTO_CHF_PRIVATE);
int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
struct sigevent ev;
SIGEV_PULSE_INIT(&ev, coid, 10, 1, 0);           /* a pulse, priority 10, code 1 */

SIGEV_MAKE_UPDATEABLE(&ev);
MsgRegisterEvent(&ev, SYSMGR_COID);               /* QNX 8: see below */
procmgr_event_notify_add(PROCMGR_EVENT_PROCESS_DEATH, &ev);

for (;;) {
    MsgReceivePulse(chid, &p, sizeof p, NULL);    /* sleeps until a process ends */
    printf("... a process ended\n");
}
```

A **pulse** is a tiny message that never blocks its sender, so the process manager can send it
without waiting for you. Your thread costs nothing until one arrives.

**`MsgRegisterEvent()` is the QNX 8 part.** A process registers the events a server may
deliver to it, so that a buggy or compromised server cannot send it arbitrary pulses or
signals (QNX calls these *secure events*). You register the event *for* the server that will deliver it; the process
manager is reached through the special connection `SYSMGR_COID`. Run it and start a few commands:

```
# ./01_death > d1.txt &  (then: sleep 0.5; ls; sleep 0.2; uname; sleep 0.3)
# cat d1.txt
waiting for processes to end
[  341.218 s] pulse 1: a process ended
[  341.224 s] pulse 2: a process ended
[  341.431 s] pulse 3: a process ended
[  341.437 s] pulse 4: a process ended
[  341.743 s] pulse 5: a process ended
```

Five commands, five pulses. Now the same with registration skipped (`-n`):

```
# ./01_death -n > d2.txt &  (then the same commands)
# cat d2.txt
waiting for processes to end (event NOT registered)
```

Nothing, and **no error**: `procmgr_event_notify_add()` succeeded, and the pulses are simply
never delivered. This is the trap: code written without that call compiles, runs, reports no
error, and never notices a single death.

> **Checkpoint:** one pulse per command with `./01_death`, none with `-n`. Stop it with
> `slay 01_death`.

## Step 2: which one died?

The pulse carries no pid: it says *a* process ended. [`02_watch.c`](02_watch.c) keeps a list
of names, finds their pids, and on every pulse checks which of them is gone.

**Finding a process by name.** On QNX, `/proc/<pid>/exefile` holds the path of the program a
process runs. `find()` reads it for every pid in `/proc` and compares the last component.

**Is it still alive?** The obvious test, `kill(pid, 0)`, is wrong here. A process that ended
but whose parent has not yet collected its exit status (with `wait()`) is a **zombie**: it
still has its pid, and `kill(pid, 0)` still succeeds on it. We checked:

```
# sh -c "./victim & echo \$! > /tmp/vp; exec sleep 4" &      # a parent that never waits
# kill -9 $(cat /tmp/vp); kill -0 $(cat /tmp/vp) && echo "still succeeds"
still succeeds
# pidin -p $(cat /tmp/vp) -F "%a %N"
 1933335 (Zombie)
```

So `alive()` asks the process manager instead, through `/proc`:

```c
int fd = open("/proc/<pid>/as", O_RDONLY);        /* fails once the process is gone */
procfs_info info;
devctl(fd, DCMD_PROC_INFO, &info, sizeof info, NULL);
return !(info.flags & _NTO_PF_ZOMBIE);
```

`02_watch` also runs at **real-time priority** (`SCHED_FIFO`, 40 by default, `-p` to change),
and its pulse carries the same priority, so the check does not wait behind ordinary work.

Run it with a victim. `(./victim &)` starts it detached from your shell; `crash` sends it a
signal and prints the time on `CLOCK_MONOTONIC`, the clock `02_watch` uses:

```
# (./victim &)
# ./02_watch victim > w.txt &
# ./crash victim 9          (then restart it: (./victim &), and repeat; then signal 11)
# cat w.txt
```

```
signal 9 sent to victim (pid 1523734) at t=356421765290 ns
signal 9 sent to victim (pid 1564694) at t=357250791914 ns
signal 9 sent to victim (pid 1601558) at t=358076672209 ns
signal 11 sent to victim (pid 1638422) at t=358902910024 ns
signal 11 sent to victim (pid 1675286) at t=359728704421 ns
signal 11 sent to victim (pid 1712150) at t=360553193339 ns
watching victim: running
victim (pid 1523734) ended: detected at t=356422154431 ns
victim is running again (pid 1564694)
victim (pid 1564694) ended: detected at t=357251337408 ns
...
victim (pid 1638422) ended: detected at t=358933364094 ns
...
```

Subtract the two times:

| Signal | Detected after (3 runs) |
|---|---|
| `SIGKILL` (9) | **0.39, 0.55, 0.58 ms** |
| `SIGSEGV` (11), a crash | **30.5, 25.1, 22.5 ms** |

Half a millisecond from `kill -9` to your code knowing which service died. And a crash takes
about 40 times longer. Why?

> **Checkpoint:** one `ended` line per signal, a fraction of a millisecond after it for
> `SIGKILL`. The zombie test above also prints `ended` in `02_watch`, while `kill -0` still
> succeeds.

## Step 3: where do 22 ms go?

A process killed by `SIGSEGV` does not end at once on a stock QNX image: **`dumper`** is
running, and it writes a core file of the process (for post-mortem debugging) before the
process is allowed to finish dying:

```
# pidin -p dumper arg
  159756 dumper -U 30:30 -d /data/var/dumper -M 1000 -D cores
# ls -la /data/var/dumper
-rw-r-----   1 root 30   1658880 2026-12-09 07:00 victim.core
```

Stop it, crash the victim three times again, and restart `dumper` with the same arguments:

```
# slay dumper
# ./crash victim 11    (three times, restarting the victim in between)
# dumper -U 30:30 -d /data/var/dumper -M 1000 -D cores
```

| `SIGSEGV` (3 runs each) | Detected after |
|---|---|
| with `dumper` (1.6 MB core file each time) | 22.5, 22.8, 22.1 ms |
| without `dumper` | **0.48, 0.44, 0.48 ms** |

The 22 ms were the core file. That is a design choice, not a defect: the core file is what lets
you debug a field crash later. But if a safety reaction depends on noticing the death, know
the cost: budget for it in your reaction time, or, if you do not need core files of that
service, configure `dumper` accordingly (see its options in the QNX documentation).

These numbers come from a VM on a laptop (QEMU with KVM, 2 virtual CPUs). Expect different
absolute values on your machine; the comparisons are what this step shows.

## What you built

A watcher that sleeps until the process manager tells it something ended, then names the dead
service within about half a millisecond: no polling loop, no signal handler, no being the
parent of what you watch. You also met two traps: the unregistered event that fails silently,
and the zombie that `kill(pid, 0)` reports alive.

## Exercises

### Exercise 1: restart it (10 min)

When `victim` ends, start it again from `02_watch` with `posix_spawn()`, and log how long the
service was down: from the detection time to the moment the new process is found by `find()`.

Hint: since `02_watch` is then the new victim's parent, collect its exit status with
`waitpid(pid, &status, WNOHANG)` on each pulse, or it stays a zombie when it dies. `WIFSIGNALED()`
and `WTERMSIG()` then also tell you *how* it died, which the pulse alone cannot.

### Exercise 2: under load (10 min)

[`load-test.sh`](load-test.sh) fills the CPUs with four busy loops at priority 10 and kills
`victim` three times, restarting it in between. Copy it to `/tmp` and run it with the watcher at
priority 40, then at 10, the same priority as the load:

```
# (./victim &)
# ./02_watch -p 40 victim > L40.txt &
# on -p 63 sh load-test.sh            # 63: the script keeps control of the machine
# slay 02_watch; cat L40.txt
```

Predict first: at priority 10, is the detection just slower, or is something worse happening?

<details><summary>What we measured</summary>

| Watcher priority | `SIGKILL` detected after, under load |
|---|---|
| 40 (above the load) | 1.07, 1.33, 0.88 ms |
| 10 (same as the load) | 5.7 ms, then **the next two deaths were never reported** |

At priority 10 the watcher waits for round-robin time slices behind the busy loops. By the time
it ran again, the second and third victims had been started *and* killed: it only ever saw the
fourth one running. Late is bad; missed is worse. A real supervisor runs above everything it
supervises.
</details>

### Exercise 3: a diagnostic trouble code

In a vehicle, a dead service becomes a **DTC** that a workshop tester reads over the network.
[The full project](../README.md) does exactly that: the same death pulse, in a `SCHED_FIFO`
thread (`qnx_monitor_start()` and `monitor_thread()` in [`src/qnx_sys.c`](../src/qnx_sys.c)),
sets a DTC that a tester on the host reads with UDS (ISO 14229) over DoIP (ISO 13400):

```bash
scripts/start-ecu.sh                    # on the host: deploys and starts qnx-diag on QNX
.venv/bin/python scripts/demo_tester.py # reads DTCs, kills brake_monitor, reads them again
```

## Troubleshooting

| Symptom | Fix |
|---|---|
| `qcc: command not found` after sourcing | Source `qnxsdp-env.sh` from **bash**, not zsh |
| `01_death` prints nothing when processes end | The event is not registered: `MsgRegisterEvent(&ev, SYSMGR_COID)` before `procmgr_event_notify_add()` |
| `02_watch` never reports a death you can see in `pidin` as `(Zombie)` | You are testing with `kill(pid, 0)`; use `DCMD_PROC_INFO` and `_NTO_PF_ZOMBIE` as in `alive()` |
| `watching victim: not running yet` | Start `victim` first, or wait: `02_watch` finds it on the next pulse |
| `SIGSEGV` detection takes tens of ms | That is `dumper` writing a core file: step 3 |
| You stopped `dumper` and want it back | `dumper -U 30:30 -d /data/var/dumper -M 1000 -D cores` (the arguments `pidin -p dumper arg` showed) |

## References

QNX 8.0 documentation: `procmgr_event_notify_add()`, `MsgRegisterEvent()` and the *secure
events* it belongs to, `SIGEV_PULSE_INIT()`, `MsgReceivePulse()`, `/proc` and `DCMD_PROC_INFO`
(*The /proc filesystem*), and `dumper`.
