#!/bin/sh
# test_kick.sh - /dev/canary/kick reaches the plant, with and without a
# duration (regression test of the bug of a41ab73, fixed in 973d752: every
# kick written without a duration was refused with EINVAL, because QNX's
# strtol() sets EINVAL when there is nothing to convert).
#
# For each write it checks:
#   - the write succeeds (or fails, for the invalid ones);
#   - the plant got it: plant_sim's "last_kick=<force>@<tick>" in
#     /dev/canary/status changes to the force written, with a newer tick;
#   - the duration the plant applies: plant_sim's own slog2 line
#     "plant: kick <force> N for <ms> ms" (100 ms is the default).
# Run as root on the target: sh /data/canary/scripts/test_kick.sh
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
fail=0
check() { if [ "$1" = 0 ]; then echo "PASS: $2"; else echo "FAIL: $2"; fail=1; fi; }
last_kick() { sed -n 's/^plant:.* last_kick=\([^ ]*\).*/\1/p' /dev/canary/status | head -n 1; }
plant_log_n() { slog2info 2>/dev/null | grep -c "plant: kick $1 N for $2 ms"; }

# kick <text written> <expected force %.2f> <expected ms>
kick_ok() {
    before=$(last_kick); n0=$(plant_log_n "$2" "$3")
    echo "$1" > /dev/canary/kick; r=$?
    check $r "write \"$1\" accepted"
    sleep 0.5
    after=$(last_kick)
    f=${after%@*}; t=${after#*@}; t0=${before#*@}
    [ "$f" = "+$2" ] && [ "$t" -gt "${t0:-0}" ] 2>/dev/null
    check $? "\"$1\": the plant got it (last_kick $before -> $after)"
    sleep 0.5   # slog2 is buffered
    [ "$(plant_log_n "$2" "$3")" -gt "$n0" ]
    check $? "\"$1\": the plant applies $2 N for $3 ms"
    sleep 2     # let the controller recover
}

kick_refused() {
    before=$(last_kick)
    (echo "$1" > /dev/canary/kick) 2>/dev/null; r=$?
    [ $r -ne 0 ]; check $? "write \"$1\" refused"
    sleep 0.5
    [ "$(last_kick)" = "$before" ]; check $? "\"$1\": the plant got nothing"
}

sh $DIR/scripts/canary_stop.sh >/dev/null
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
sleep 3
[ -n "$(last_kick)" ]; check $? "plant status shows last_kick"

kick_ok "16" 16.00 100        # what every demo and test writes (the a41ab73 bug)
# with a duration: smaller impulses than the demo kick's 1.6 N s (16 N x 100 ms);
# 12 N for 300 ms makes the pole fall
kick_ok "4 300" 4.00 300
kick_ok "  5   250  " 5.00 250  # extra blanks
kick_refused "abc"
kick_refused "16 abc"
kick_refused "16 6000"        # longer than 5 s
kick_refused "5000"           # beyond CANARY_KICK_F_MAX

grep -q "flags=.*CRASHED" /dev/canary/status; [ $? -ne 0 ]; check $? "the plant never CRASHED"
sh $DIR/scripts/canary_stop.sh >/dev/null
[ $fail -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $fail
