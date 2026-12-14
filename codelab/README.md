# Codelab: Supervising an Untrusted Process with Deadlines on QNX 8.0

[supervise-untrusted-process-qnx.md](supervise-untrusted-process-qnx.md) is a one-hour codelab, in
the format of the [QNX Codelabs](https://qnx.github.io/codelabs/). The reader builds a small
supervisor that asks an untrusted worker process for a command every 100 ms and applies a safe
command when the answer is late. Then they reproduce, on their own QEMU, the two problems I found
while building Canary: the priority inheritance trap and a `TimerTimeout()` deadline that does not
hold against a worker that cannot run. Finally, they fix both the way Canary does. The code has
nothing from Canary and runs on a plain QNX 8.0 image built with `mkqnximage`.

**Read it online:** <https://santiagoncarlos.github.io/canary/supervise-untrusted-process-qnx/>

## Files

| Path | What |
| --- | --- |
| `supervise-untrusted-process-qnx.md` | the codelab, generated: do not edit it by hand |
| `src/supervise-untrusted-process-qnx.md` | its source text |
| `build.py` | puts the code from `code/` into the text (`build.py --check` tells whether it is up to date) |
| `code/` | the final programs (`worker.c`, `supervisor.c`, `busy.c`, `common.h`), `run-qemu.sh` and a `Makefile` |
| `code/solutions/step3`, `step4`, `step5` | `supervisor.c` as it stands at the end of those steps |
| `img/` | the figures; `figures.py` draws the four diagrams (`host/.venv/bin/python codelab/figures.py`), and `canary-demo.gif` is a copy of `docs/media/dashboard_demo.gif`, because `claat` only takes images from inside `codelab/` |

Every code block in the codelab comes from `code/`, so the text always shows the code that was
built and tested. After changing the code or the text, run `codelab/build.py`.

## How it was validated

The codelab was followed from scratch, using only its text, on a QNX 8.0 image built with
`mkqnximage`. The files were taken from the code blocks and changed with the edits each step
describes, and at each step the outputs were checked against the text. This was done twice:
under QEMU with KVM on a Linux PC, and under QEMU's software emulation inside an x86_64 Linux VM
on a Mac with Apple silicon. At the end of step 8, the edited `supervisor.c` matches
`code/supervisor.c` line for line.

## Publishing

The QNX Codelabs site renders codelabs with `claat`:

```sh
claat export -f html -o docs codelab/supervise-untrusted-process-qnx.md
```

This writes `docs/supervise-untrusted-process-qnx/`, which GitHub Pages serves from the `docs`
folder of `main`, at <https://santiagoncarlos.github.io/canary/supervise-untrusted-process-qnx/>.
Run it again after every change to the codelab, and commit the result. To look at it locally,
run `python3 -m http.server -d docs` and open
<http://localhost:8000/supervise-untrusted-process-qnx/>.

claat reads anything in angle brackets inside inline code as an HTML tag and drops it. So a line
such as `#include <stdatomic.h>` goes in a fenced code block, never in the running text.

To contribute it to `qnx/codelabs`, the markdown goes in
`markdown/supervise-untrusted-process-qnx/` there.
