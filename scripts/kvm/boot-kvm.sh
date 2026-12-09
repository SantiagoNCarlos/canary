#!/bin/bash
# boot-kvm.sh: run Canary's QNX 8.0 x86_64 image (scripts/mkimage.sh) under
# QEMU with KVM on a Linux x86_64 host. QEMU stays in the foreground: run it in
# tmux, e.g. tmux new -d -s qemu-kvm scripts/kvm/boot-kvm.sh
#
#   SRC  where the image is: ifs.bin, disk-qemu, disk-qemu.vmdk, di.params and
#        build.date (directly in $SRC, or in $SRC/build/ as mkqnximage leaves
#        it). Default ~/qnx-qemu/x86/src, the hand-off directory when the image
#        is built on another machine (copy build.date last). On the machine
#        that built it: SRC=~/canary-image/output
#   DIR  QEMU's working copy (default ~/qnx-qemu/x86); the image is copied into
#        $DIR/output only when build.date changes, so a restart without a new
#        build keeps /data on the disk.
# ssh is forwarded from 127.0.0.1:2222 on the server only (reach it with
# ProxyJump), and the serial console is also logged to output/serial.log.
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -e
SRC=${SRC:-~/qnx-qemu/x86/src}
DIR=${DIR:-~/qnx-qemu/x86}
DST=$DIR/output
mkdir -p "$DST"
if [ -f "$SRC/build.date" ]; then mark=$(cat "$SRC/build.date"); else mark=$(cat "$SRC/build/build.date"); fi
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
