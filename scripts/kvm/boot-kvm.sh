#!/bin/bash
# Canary KVM experiment (branch exp/kvm): the same QNX 8.0 x86_64 image as the
# Mac's boot-x86.sh, run with hardware virtualization on a Linux server.
# Install as ~/qnx-qemu/boot-kvm.sh on the server; run it in tmux session qemu-kvm.
#
# Image hand-off: the build is copied into $SRC (ifs.bin, disk-qemu,
# disk-qemu.vmdk, di.params, and build.date last). The image is copied into
# $DST only when build.date (the build mark) differs from the one of the last
# copy, so restarting QEMU without a new build keeps /data on the disk.
# ssh is forwarded from 127.0.0.1:2222 on the server only (reach it with
# ProxyJump), and the serial console is also logged to output/serial.log.
#
# Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
set -e
SRC=~/qnx-qemu/x86/src
DIR=~/qnx-qemu/x86
DST=$DIR/output
mkdir -p "$DST"
mark=$(cat "$SRC/build.date")
if [ "$mark" != "$(cat "$DST/.build_mark" 2>/dev/null)" ]; then
  echo "boot-kvm: new build $mark, copying image"
  for f in ifs.bin disk-qemu disk-qemu.vmdk di.params; do cp "$SRC/$f" "$DST/$f"; done
  echo "$mark" > "$DST/.build_mark"
else
  echo "boot-kvm: build $mark already copied, keeping disk"
fi
cd "$DIR"
exec qemu-system-x86_64 -enable-kvm -cpu host -smp 2 -m 1G \
  -drive file=output/disk-qemu.vmdk,if=ide,id=drv0 \
  -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22 \
  -device virtio-net-pci,netdev=net0,mac=52:54:00:f3:c0:22 \
  -pidfile output/qemu.pid -nographic \
  -kernel output/ifs.bin \
  -chardev stdio,id=con0,mux=on,signal=on,logfile=output/serial.log -serial chardev:con0 -mon chardev=con0 \
  -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0
