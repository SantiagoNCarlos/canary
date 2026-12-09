#!/bin/sh
# platform_stamp.sh <stamp-file> <profile>: write the profile name into the
# stamp only when it changed, so make regenerates common/params.h exactly when
# PLATFORM changes (see the Makefile).
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
stamp=$1
profile=$2
mkdir -p "$(dirname "$stamp")"
if [ "$(cat "$stamp" 2>/dev/null)" != "$profile" ]; then
    echo "$profile" > "$stamp"
fi
