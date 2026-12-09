#!/usr/bin/env python3
"""Generate the codelab markdown from its template, so that every code block
in the text is the code in codelab/code/, which is what we build and test.

A line of the form

    <!-- include FILE -->
    <!-- include FILE#START -->
    <!-- include FILE#START#END -->

becomes a fenced code block with FILE (relative to codelab/code/), or with the
lines from the first one matching the regular expression START to the first
one after it matching END (default: a line that is just "}"). An END of the
form "after:REGEX" ends at the first "}" line after a line matching REGEX.

Usage: codelab/build.py            writes codelab/<id>.md
       codelab/build.py --check    fails if that file is out of date

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
import pathlib
import re
import sys

HERE = pathlib.Path(__file__).resolve().parent
TEMPLATE = HERE / "src" / "supervise-untrusted-process-qnx.md"
OUT = HERE / "supervise-untrusted-process-qnx.md"
INCLUDE = re.compile(r"^<!-- include (\S+?)(?:#(.+?))?(?:#(.+?))? -->$")
LANG = {".c": "c", ".h": "c", ".sh": "bash", "": "makefile"}


def extract(path, start, end):
    lines = (HERE / "code" / path).read_text().splitlines()
    if start is None:
        return lines
    i = next(n for n, l in enumerate(lines) if re.search(start, l))
    k = i
    if end and end.startswith("after:"):
        k = next(n for n in range(i + 1, len(lines)) if re.search(end[6:], lines[n]))
        end = None
    end_re = re.compile(end or r"^}$")
    j = next(n for n in range(k + 1, len(lines)) if end_re.search(lines[n]))
    return lines[i : j + 1]


def render():
    out = []
    for line in TEMPLATE.read_text().splitlines():
        m = INCLUDE.match(line)
        if not m:
            out.append(line)
            continue
        path, start, end = m.groups()
        lang = LANG.get(pathlib.Path(path).suffix, "")
        out.append("```" + lang)
        out.extend(extract(path, start, end))
        out.append("```")
    return "\n".join(out) + "\n"


if __name__ == "__main__":
    text = render()
    if "--check" in sys.argv:
        if not OUT.exists() or OUT.read_text() != text:
            sys.exit(f"{OUT.name} is out of date: run codelab/build.py")
        print(f"{OUT.name} is up to date")
    else:
        OUT.write_text(text)
        print(f"wrote {OUT.relative_to(HERE.parent)}")
