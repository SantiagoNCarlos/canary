#!/usr/bin/env bash
# make image: ENV-4. Build the QNX 8.0 x86_64 QEMU image Canary runs on, from
# scratch or over an existing mkqnximage project, with every option it needs:
#
#   --unpriv-prio=21   procnto -P 21: unprivileged processes (ctrl_ai) cannot
#                      go above priority 20 (ISO-1; extension in image/local/)
#   --secpol=open --policy=image/secpol/canary.pol
#                      security policies, secpolgenerate in open mode (ISO-3)
#   --users=...canary_ai...
#                      the dedicated unprivileged user of the AI, uid 1001
#                      (the 3rd user of the list; the default image calls it user1)
#   --ssh-ident=<key>  root login over ssh with your key (every make target uses it)
#   snippet            post_start.custom starts Canary at boot when
#                      /data/canary/autostart exists (AUTOSTART=1 make deploy)
#
# Usage: [IMAGE_DIR=~/canary-image] [SSH_IDENT=~/.ssh/id_ed25519.pub] scripts/mkimage.sh
# The image ends up in $IMAGE_DIR/output (ifs.bin, disk-qemu, disk-qemu.vmdk,
# di.params, build/build.date). Boot it with scripts/kvm/boot-kvm.sh. /data is
# a fresh partition on every new image: run make deploy and make secpol again.
#
# mkqnximage: https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/m/mkqnximage.html
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
cd "$(dirname "$0")/.."
REPO=$PWD
IMAGE_DIR="${IMAGE_DIR:-$HOME/canary-image}"
QNX_SDP="${QNX_SDP:-$HOME/qnx800}"
if [ -z "${QNX_HOST:-}" ]; then
    # shellcheck disable=SC1091
    . "$QNX_SDP/qnxsdp-env.sh" >/dev/null
fi
command -v mkqnximage >/dev/null || { echo "mkqnximage not found: source <SDP>/qnxsdp-env.sh" >&2; exit 1; }

if [ -z "${SSH_IDENT:-}" ]; then
    for k in "$HOME/.ssh/id_ed25519.pub" "$HOME/.ssh/id_rsa.pub" "$HOME/.ssh/id_ecdsa.pub"; do
        [ -f "$k" ] && { SSH_IDENT=$k; break; }
    done
fi
[ -f "${SSH_IDENT:-}" ] || { echo "no ssh public key: set SSH_IDENT=<key>.pub (ssh-keygen -t ed25519)" >&2; exit 1; }

mkdir -p "$IMAGE_DIR/local/snippets"
cd "$IMAGE_DIR"
FORCE=
if [ -f local/options ]; then
    # an existing local/options only knows the options it was created with
    grep -q OPT_UNPRIV_PRIO local/options ||
        printf "OPT_UNPRIV_PRIO='default'\nDEF_OPT_UNPRIV_PRIO='default'\n" >> local/options
else
    # a new project: mkqnximage wants an empty directory, local/ is ours
    FORCE=--force
fi
cp -r "$REPO/image/local/opt_defaults" "$REPO/image/local/opt_scripts" local/
snip=local/snippets/post_start.custom
if ! grep -q "Canary (ENV-4)" "$snip" 2>/dev/null; then
    cat "$REPO/image/snippets/post_start.canary" >> "$snip"
fi

mkqnximage $FORCE --type=qemu --arch=x86_64 --cpu=2 --ram=1G --hostname=qnx-x86 \
    --ssh-ident="$SSH_IDENT" \
    --users='root:qnxuser:canary_ai:user2:user3:user4:user5:user6' \
    --secpol=open --policy="$REPO/image/secpol/canary.pol" \
    --unpriv-prio=21

# checks: the options really reached the build
ok=1
grep -q "procnto.* -P 21" output/build/ifs.build || { echo "FAIL: procnto -P 21 missing" >&2; ok=0; }
grep -q "^canary_ai:x:1001:1001:" output/build/passwd || { echo "FAIL: canary_ai is not uid 1001" >&2; ok=0; }
grep -q "secpolgenerate" output/build/ifs.build || { echo "FAIL: secpolgenerate missing" >&2; ok=0; }
grep -q "Canary (ENV-4)" output/build/post_startup.sh || { echo "FAIL: autostart snippet missing" >&2; ok=0; }
[ $ok = 1 ] || exit 1
echo "image: $IMAGE_DIR/output (build $(cat output/build/build.date))"
echo "boot it: SRC=$IMAGE_DIR/output scripts/kvm/boot-kvm.sh (see image/README.md)"
