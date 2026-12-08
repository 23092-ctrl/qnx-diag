#!/usr/bin/env bash
# Copies qnx-diag and the demo service to the QNX VM and starts the ECU (log: /tmp/qnx-diag.log).
#   scripts/start-ecu.sh [extra qnx-diag options]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SSH=(ssh -o LogLevel=ERROR -p 2222 root@localhost)
for i in $(seq 1 30); do "${SSH[@]}" -o BatchMode=yes -o ConnectTimeout=2 true 2>/dev/null && break; sleep 2; done
"${SSH[@]}" 'slay -f -s KILL qnx-diag >/dev/null 2>&1; slay -f -s KILL brake_monitor >/dev/null 2>&1;
	for i in 1 2 3 4 5 6 7 8 9 10; do pidin -f n | grep -q -e qnx-diag -e brake_monitor || break; sleep 0.2; done; true'
# Upload under new names, then rename: a running or just-exited binary cannot be overwritten.
scp -q -o LogLevel=ERROR -P 2222 "$ROOT"/build/qnx-diag root@localhost:/tmp/qnx-diag.new
scp -q -o LogLevel=ERROR -P 2222 "$ROOT"/build/brake_monitor root@localhost:/tmp/brake_monitor.new
scp -q -o LogLevel=ERROR -P 2222 "$ROOT"/build/faultinject root@localhost:/tmp/faultinject.new
"${SSH[@]}" 'cd /tmp && for f in qnx-diag brake_monitor faultinject; do mv -f $f.new $f; done'
"${SSH[@]}" "nohup /tmp/qnx-diag -v 'QNXDIAGDEMO000001' -s 'brake_monitor:9A0011:/tmp/brake_monitor' $* \
	> /tmp/qnx-diag.log 2>&1 & sleep 1; cat /tmp/qnx-diag.log"
