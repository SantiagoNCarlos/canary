#!/usr/bin/env bash
# make demo [N=3]: TST-2. Runs target/scripts/canary_demo.sh (the video's
# sequence, brief section 6) N times in a row on $CANARY_TARGET and, after
# each run, scene 7 on the host: the newest black box dump must verify
# (host/bbverify.py, with the slog2 anchors), and a copy with one changed
# byte must be reported as broken. Output in build/demo/. Last line: DEMO: PASS
# only if every run passed.
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -uo pipefail
. "$(dirname "$0")/qnx_env.sh"
cd "$(dirname "$0")/.."
require_target
require_deployed
N="${N:-1}"
PY="${PY:-python3}"
out=build/demo; mkdir -p "$out"
ok=0
for i in $(seq 1 "$N"); do
    echo "=== demo run $i/$N"
    qssh 300 "sh $CANARY_DIR/scripts/canary_demo.sh </dev/null 2>&1" > "$out/run_$i.txt"
    grep -E "^(PASS|FAIL)" "$out/run_$i.txt"
    run_ok=0
    tail -n 1 "$out/run_$i.txt" | grep -q '^PASS' && run_ok=1
    # scene 7: verify the newest dump, then detect one changed byte in a copy
    dump=$(sed -n 's/^bbdump: //p' "$out/run_$i.txt")
    if [ -n "$dump" ] && qscp 60 "$CANARY_TARGET:$dump" "$out/dump_$i.bin"; then
        qssh 30 "slog2info -b canary_blackbox 2>/dev/null | grep 'anchor seq'" > "$out/anchors_$i.txt"
        if $PY host/bbverify.py --anchors "$out/anchors_$i.txt" "$out/dump_$i.bin" > "$out/verify_$i.txt"; then
            echo "PASS: black box dump verifies ($(grep -E '^chain|^anchors' "$out/verify_$i.txt" | tr '\n' ' '))"
        else
            echo "FAIL: black box dump does not verify"; run_ok=0
        fi
        cp "$out/dump_$i.bin" "$out/dump_${i}_tampered.bin"
        size=$(stat -c %s "$out/dump_${i}_tampered.bin")
        # flip one byte in the middle of the dump (a record field, not the header)
        $PY -c 'import sys; p, o = sys.argv[1], int(sys.argv[2]); b = bytearray(open(p, "rb").read()); b[o] ^= 0x01; open(p, "wb").write(b)' \
            "$out/dump_${i}_tampered.bin" $((size / 2))
        if $PY host/bbverify.py "$out/dump_${i}_tampered.bin" > "$out/verify_${i}_tampered.txt"; then
            echo "FAIL: a changed byte was not detected"; run_ok=0
        else
            echo "PASS: a changed byte is detected ($(grep -m1 'CHAIN BROKEN' "$out/verify_${i}_tampered.txt" | cut -c1-120))"
        fi
    else
        echo "FAIL: no black box dump to verify"; run_ok=0
    fi
    if [ $run_ok = 1 ]; then echo "run $i: PASS"; ok=$((ok + 1)); else echo "run $i: FAIL"; fi
    if batch_stop "$i" $((i - ok)); then N=$i; break; fi   # smoke run and fail-fast (qnx_env.sh)
done
echo "$ok/$N runs passed"
if [ "$ok" = "$N" ]; then echo "DEMO: PASS"; exit 0; fi
echo "DEMO: FAIL"; exit 1
