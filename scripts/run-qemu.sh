#!/usr/bin/env bash
# Boots the QNX 8.0 image made by mkqnximage, with the DoIP port forwarded: a tester on the host
# reaches the ECU at 127.0.0.1:13400 (UDP and TCP). ssh -p 2222 root@localhost.
#
#   scripts/run-qemu.sh [vm-dir]     (default ~/qnx-vm)
set -euo pipefail
VM=${1:-$HOME/qnx-vm}
cd "$VM"
kvm=(-cpu max)
[ -w /dev/kvm ] && kvm=(-enable-kvm -cpu host)
qemu-system-x86_64 "${kvm[@]}" -smp 2 -m 1G \
	-kernel output/ifs.bin -drive file=output/disk-qemu.vmdk,if=ide,id=drv0 \
	-netdev user,id=net0,hostfwd=tcp::2222-:22,hostfwd=tcp:127.0.0.1:13400-:13400,hostfwd=udp:127.0.0.1:13400-:13400 \
	-device virtio-net-pci,netdev=net0 \
	-display none -serial file:"$VM/console.log" -pidfile "$VM/qemu.pid" -daemonize
echo "QNX VM started (pid $(cat "$VM/qemu.pid")); DoIP on 127.0.0.1:13400, ssh -p 2222 root@localhost"
