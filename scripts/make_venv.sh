#!/usr/bin/env bash
# make host: create a Python venv without needing sudo. Ubuntu's python3 may
# ship without ensurepip (python3-venv not installed), so fall back to a
# --without-pip venv bootstrapped with get-pip.py.
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
venv="$1"; req="$2"
if [ ! -x "$venv/bin/python" ]; then
    if ! python3 -m venv "$venv" 2>/dev/null; then
        rm -rf "$venv"
        python3 -m venv --without-pip "$venv"
    fi
fi
if ! "$venv/bin/python" -m pip --version >/dev/null 2>&1; then
    tmp=$(mktemp -d)
    curl -fsSL https://bootstrap.pypa.io/get-pip.py -o "$tmp/get-pip.py"
    "$venv/bin/python" "$tmp/get-pip.py" -q
    rm -rf "$tmp"
fi
"$venv/bin/python" -m pip install -q -r "$req"
