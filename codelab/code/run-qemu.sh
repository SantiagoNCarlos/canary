#!/usr/bin/env bash
# Boot the QNX 8.0 image that mkqnximage built in the current directory.
# With KVM (a Linux PC) QEMU runs the guest at near native speed; without it
# (for example inside a virtual machine) it emulates the CPU in software (TCG).
# The guest's ssh port is forwarded to 127.0.0.1:2222. Quit QEMU with ctrl-a x.
#
# Usage: run-qemu.sh [image-directory]
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
cd "${1:-.}"
[ -f output/ifs.bin ] || { echo "run-qemu: no output/ifs.bin here, run mkqnximage first" >&2; exit 1; }
if [ -w /dev/kvm ]; then
    accel=(-enable-kvm -cpu host)
    echo "run-qemu: using KVM"
else
    # In software emulation, the guest's OpenSSL crashes sshd on some hosts when
    # the virtual CPU offers AVX2 (seen under QEMU 8.2 in an x86_64 VM on Apple
    # silicon), so we leave it out.
    accel=(-cpu max,-avx2)
    echo "run-qemu: no KVM, using software emulation (slower, but fine for this codelab)"
fi
exec qemu-system-x86_64 "${accel[@]}" -smp 2 -m 1G \
    -drive file=output/disk-qemu.vmdk,if=ide \
    -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22 -device virtio-net-pci,netdev=net0 \
    -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
    -kernel output/ifs.bin -nographic -serial mon:stdio
