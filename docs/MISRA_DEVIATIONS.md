# MISRA C:2012 compliance and deviation record

This record covers the C code of Canary's safety core. It follows the form of a DO-178C / MISRA
Compliance:2020 deviation record: the rule set Canary claims, how it is checked, what was fixed, and each
remaining deviation with its rule, location, justification and risk.

Canary is a hackathon prototype, not certified software. This record states honestly where the code
stands against the guideline. It is not a compliance claim for a certified product.

## 1. Scope

**In scope (the safety core).** These are the components whose failure can put a wrong command on the
plant, or hide that it happened:

| Component | Files |
| --- | --- |
| Supervisor (10 ms loop, AI caller threads, eval thread, HAM notifier) | `target/supervisor/*.c`, `sup.h` |
| Blame rules, plant model, black-box format, hashes, model format | `common/rules.c`, `cartpole.c`, `canary_bb.c`, `sha256.c`, `crc.c`, `cnry.c` and their headers |
| Verified controller | `target/ctrl_safe/main.c` |
| Actuator, plant simulator | `target/actuator_drv/main.c`, `target/plant_sim/main.c` |
| Model lifecycle and resource manager | `target/model_mgr/*.c` |
| Black-box writer | `target/blackbox/main.c` |
| Shared runtime library | `target/lib/*.c` |

**Out of scope, with the reason:**

| Component | Why it is outside MISRA |
| --- | --- |
| `target/ctrl_ai` (the AI controller) | The architecture treats it as untrusted: it runs unprivileged, at a lower priority, and its output is checked every tick (rules V1–V4) before it can reach the plant. Its correctness is not relied on, so making it compliant adds no assurance. Hardening it would also make a weaker test of the supervisor, which has to survive a hostile AI (see `target/tools/hostile_ai.c`). |
| `target/telemetry`, `target/tools/*` | Telemetry is one-way output with no authority over the plant. The tools are test and probe programs that are never part of a deployed system. |
| Host side: `host/dashboard`, `host/train`, `host/bbverify.py`, `scripts/` | Python and shell, which MISRA C does not cover. They run on the development host, not on the target. The black-box verifier is checked by its own tests (`make test`). |
| `firmware/` | Gated, optional hardware path. It is not built in the default configuration. |

## 2. The rule subset Canary claims

| Category (MISRA C:2012 Amd. 2) | Canary's position |
| --- | --- |
| **Mandatory** | All of them apply, with no deviation allowed. The only one the tools reported is 17.3, and it is enforced by the compiler (section 4). |
| **Required** | All of them apply. Each finding is either fixed or listed as a deviation in section 5. |
| **Advisory** | Not enforced. The counts are in section 6 for information only. |

Directives (Dir 4.x) were not checked by tool. Dir 4.1 (run-time failures) is the subject of the
code review in `docs/evidence/2026-12-02_code_review.md`.

## 3. How it is checked

The check is `make analyze` (`scripts/static_analysis.sh`). Its output goes to `build/analysis/`.

- **cppcheck 2.13 with the MISRA C:2012 addon** (`misra.py`), over every file in section 1, run with
  `--std=c11 --inconclusive`.
  - cppcheck does not parse the QNX SDP headers. It gets the project headers, and a generated stub
    header (`build/analysis/cppcheck_qnx.h`) with the real values of the SDP macros the code uses,
    taken from `qcc -dM -E`.
  - Findings inside that stub are suppressed, because they are not in Canary's code. Before the
    suppression they were 26 hits of rule 21.1.
- **gcc warnings**, with qcc (gcc 12.2) and the real QNX headers: `-Wall -Wextra -Wconversion
  -Wshadow -Wcast-qual -Wpointer-arith -Wstrict-prototypes`.
- **gcc -fanalyzer**, with the host gcc 13 against the same QNX headers. qcc's gcc 12.2 accepts
  `-fanalyzer` but does not run the analyzer.

**Tool limitations (they affect what "0 findings" would mean):**

- cppcheck does not know the types declared in the SDP headers (`io_write_t`, `struct _msg_info`,
  `struct sigevent`…). It reports them as `misra-config`, and it cannot check essential-type rules
  on expressions that use them. Those expressions are therefore not checked, rather than
  compliant. The residual `misra-config` messages are listed in `build/analysis/cppcheck.txt`.
- The addon only reports rule numbers. The rule texts are licensed and are not in the repository.

## 4. Mandatory rule 17.3: enforced by the build

cppcheck reports 24 hits of rule 17.3 ("a function shall not be declared implicitly"). Every one
was checked by hand. They are calls to functions it cannot see declared, because they come from
headers it does not read:

- the `<stdatomic.h>` generic functions: `atomic_load`, `atomic_load_explicit`,
  `atomic_compare_exchange_strong`, `atomic_exchange`;
- the QNX kernel and library calls: `MsgSendPulse`, `MsgReceivePulse`, `TimerTimeout`,
  `ConnectClientInfo`, `SchedSet`, `resmgr_attach`, `ham_connect`, `slog2_register`,
  `secpol_posix_spawnattr_settypeid`;
- POSIX calls: `timer_create`, `timer_settime`, `ftruncate`, `fchmod`, `kill`.

All of them are declared in the headers the code includes. The build now makes this a compiler
guarantee: `WARN` in the Makefile has `-Werror=implicit-function-declaration`, so an implicit
declaration fails the build. **Status: no real violation; enforced.**

## 5. Required rules: fixes and deviations

### 5.1 Fixed in this block

These fixes need no deviation. The 7.2 and 7.3 changes are lexical only: all 24 stripped target
binaries were byte-identical before and after them.

| Rule | What | Fix | Hits |
| --- | --- | --- | --- |
| 7.2 | `u` suffix on unsigned constants | SHA-256 round constants written as `0x...u` | 9 → 0 |
| 7.3 | Lowercase `l` in literal suffixes | `ULL`, `UL`, `LL` | 22 → 0 |
| 10.1 | Signed shift counts | Shift counts cast to `unsigned` (SHA-256 `rotr`, violation bit masks). One hit left, D-10.1 below | 6 → 1 |
| 10.2 | Character arithmetic | `"abc"[rule - 1]` instead of `'a' + rule - 1` in the rollback log | 1 → 0 |
| 13.1 | Side effect in an initializer list | `++tries` moved out of the initializer (`model_mgr` warm-up) | 1 → 0 |
| 15.7 | `if … else if` without a final `else` | Final `else` with a comment | 5 → 0 |
| 16.3 | `switch` clause without `break` | `default: …; break;` | 2 → 0 |
| 21.7 | `atof`/`atoi` | `strtod`/`strtol` (plant_sim's test options) | 3 → 0 |
| 22.8 / 22.9 | `errno` not cleared before, or not tested after, `strtod`/`strtol`/`strtoull` | `errno = 0` before each call and a test right after (supervisor runmask; model_mgr kick and pid parsing; plant_sim options). **This fix introduced a bug, found by the regression and fixed in `759a0e0`:** QNX's `strtol()` sets `EINVAL` when there is nothing to convert, so a kick written without a duration was refused. The duration is now converted only when present, and `test_kick.sh` covers it. | 4 → 0 |
| 21.1 | Reserved identifiers `#define`d | Suppressed: all 26 hits were in the generated SDP stub header, not in Canary's code | 26 → 0 |

The same pass fixed the cheap `-Wconversion` and `-Wsign-conversion` warnings, with explicit casts:
- `status.c`: `uint64` to `double`, in text formatting;
- `rt.c`: the pulse priority and code are `short` fields;
- `model_mgr`: resource-manager byte counts, bounded by the buffer.

That removed 21 warnings.

### 5.2 Deviations

Each entry gives the rule, the locations, why the code stays as it is, and the residual risk. "Loop"
means the 10 ms control loop of the supervisor.

**D-7.1: octal constants** (12 hits)
- **Where:** file modes:
  - `model_mgr/main.c:85-90` (`S_IFNAM | 0444`…), `:288` (0644);
  - `blackbox/main.c:165`, `:202-203` (0600, 0700);
  - `lib/ipc.c:120` (0644);
  - `supervisor/main.c:770` (0600).
- **Justification:** POSIX permission bits are written in octal by universal convention, and
  reviewers check them in that form. Spelling them with `S_IRUSR | S_IWUSR …` hides the
  permission that the security review (ISO-2) checks.
- **Risk:** low. The only octal literals are permission arguments.

**D-8.6: more than one external definition of `main`** (6 hits)
- **Where:** one `main` per program.
- **Justification:** false positive. The analysis runs every program in one cppcheck call, and each
  program is linked separately.
- **Risk:** none.

**D-10.1, D-10.3, D-10.4, D-10.8: the essential type model** (1, 25, 154, 15 hits)
- **Where:** all over the core, mostly in `supervisor/main.c`, `model_mgr/main.c`, `common/cnry.c`,
  `lib/status.c` and `blackbox/main.c`. The patterns:
  - comparison results (`int`) stored in `int` flags (10.3);
  - `uint64_t` tick counts compared or combined with `int` constants (10.4);
  - casts of composite expressions, such as `(time_t)(ns / 1000000000ULL)` in `rt.c` and the
    histogram bins in `canary_shm.h` (10.8).
- The 10.1 hit left is `ham_notify.c:89`: `slot | ((k + 1) << 8)`, with `slot` < 4 and `k` < 3.
- **Justification:**
  - The values are bounded by construction: slots < 4, histogram bins < 141, tick counts < 2^63.
    The gcc `-Wconversion -Wsign-conversion` pass over the same files is now clean, so no implicit
    conversion changes a value.
  - Rewriting every expression to MISRA's essential types would touch code that is proven by the
    regression suite, for no change in behavior.
  - Some casts added for `-Wconversion` appear here as new 10.8 hits. The two checkers want
    opposite things on these lines, and I chose the compiler's.
- **Risk:** low. Overflow and sign errors are covered by `-Wconversion`, by the review (no
  out-of-range conversion found, R-report "Numbers") and by the unit tests of the rules.

**D-11.3: cast between pointers to different object types** (5 hits)
- **Where:**
  - `ctrl_safe/main.c:76`, `actuator_drv/main.c:79`, `plant_sim/main.c:205,220`,
    `supervisor/main.c:854`;
  - the received message buffer (a union, `ipc_rxbuf_t`) is cast to the message struct.
- **Justification:** this is how QNX message passing is used. `MsgReceive` fills one buffer, and
  the header's `type` field selects the struct. The buffer is a union that holds every message
  type, so alignment is right. Since the review fix R15, every server checks `info.msglen` against
  the struct's size before the cast (`ipc_refuse_short`), so the struct is never read past the
  bytes received.
- **Risk:** low. Short messages are refused with `EBADMSG` before any field is read.

**D-11.8: cast removes `const` or `volatile`** (8 hits; the same lines are gcc's 32
`-Wcast-qual` warnings)
- **Where:** `canary_shm.h:269,275`, `canary_bb.c:75,78,82`, `blackbox/main.c:245,310`,
  `model_mgr/main.c:285`.
- **Justification:**
  - Most hits are `atomic_load_explicit` on fields of a `const` view of a read-only shared-memory
    mapping. C11's `atomic_load` takes a non-const pointer, although it does not write; C17
    (DR 459) fixed this by allowing `const`. On x86-64 an atomic load is a plain `mov`, so the
    read-only mapping is never written.
  - `model_mgr:285` is the `argv` array that `posix_spawn` takes as `char *const[]`, built from
    string literals.
- **Risk:** low. A write through these pointers would fault on the read-only mapping (`PROT_READ`),
  not corrupt the data.

**D-14.4: controlling expression not essentially Boolean** (70 hits)
- **Where:** `if (atomic_load(&flag))`, `if (e)` on error codes, and `while (!atomic_load(&stop))`.
- **Justification:**
  - C11 has no essentially Boolean type in the core's flag fields: they are `_Atomic int`, which
    `atomic_compare_exchange` and the shared-memory layout need.
  - The error-code idiom (`if (e) return e;`) is the POSIX convention throughout the code.
- **Risk:** low.

**D-15.6: body of `if`/`for`/`while` not a compound statement** (136 hits)
- **Where:** single-statement bodies all over the core (`if (x) return -1;`).
- **Justification:** style only. Every unbraced body is a single statement on the same line, and
  `-Wmisleading-indentation` (part of `-Wall`) is clean. Adding braces to 136 places in code that
  the regression suite has proven is the "refactor only for style" this project does not do.
  New code uses braces.
- **Risk:** low.

**D-17.1: `<stdarg.h>`** (3 hits)
- **Where:** `lib/status.c:25-28`, the `put()` helper that formats the `/dev/canary/status` text.
- **Justification:** the status text is formatted by model_mgr's resource manager, outside the
  loop. Its output size is bounded by the buffer, and `vsnprintf` truncates. gcc's `-Wformat`
  checks every format string through the `format` attribute.
- **Risk:** low. It is not in the loop and not on a control path.

**D-17.7: return value of a non-void function discarded** (124 hits)
- **Where:** each flagged call was checked.
  - `memcpy`, `memset` (50): the return value is the destination pointer, which carries no
    information.
  - `snprintf` (34): into fixed buffers; truncation is the intended bound (version names are
    checked by `valid_ver` before).
  - `fprintf`, `printf` (29): start-up diagnostics, and plant_sim's test trajectory output.
  - `fclose` (3): of `/proc` files opened read-only.
  - `log_init` (6): if slog2 registration fails, the process runs without logs; the control path
    does not depend on them.
  - `ham_ext_attach` (1): it logs its own failure, and the instance then runs without a HAM
    restart. This is the documented fail-soft behavior: when such an instance dies, the
    supervisor's calls to it fail with ESRCH or EBADF, which rule V1 treats as a fault in that
    same tick.
- **Fixed during triage:** cppcheck cannot see calls into SDP functions, so the unchecked calls
  around the 17.7 hits were reviewed by hand. Two of them mattered, and both are fixed:
  - `model_mgr`'s `pthread_create` of the hang killer, the kill path of review finding R1, was not
    checked. model_mgr now fails closed at start-up.
  - The hang killer's `rt_set_fifo` was not checked either. It now logs the failure.
- **Justification:**
  - Every call that can change the control outcome has its result checked: `MsgSend` through
    `ipc_send_deadline`, `TimerTimeout`, `MsgReceive`, `timer_*`, `shm_open`/`mmap`, `posix_spawn*`
    (checked since R19), `name_attach`, and the `pthread_create` of every thread.
  - Casting each discarded value to `(void)` was left out, as a style-only change.
- **Risk:** low.

**D-18.7: flexible array member** (1 hit)
- **Where:** `canary_bb.h:77`, `canary_bb_rec_t rec[]`, the record ring in the black box's
  shared memory.
- **Justification:**
  - The ring is a shared-memory object whose size is fixed at creation (`BB_SHM_SIZE(n)`).
  - The supervisor writes it, and the blackbox process and `bbverify.py` read it. A flexible
    member is the portable way to describe that layout.
  - There is no dynamic allocation: `n` is set once and checked by `bb_valid` before any access.
- **Risk:** low.

**D-21.5: `<signal.h>`** (2 hits)
- **Where:** `lib/rt.c:20` (`struct sigevent`, `SIGEV_PULSE_INIT`); `model_mgr/main.c:54`
  (`kill`, `SIGKILL`).
- **Justification:**
  - On QNX, `struct sigevent` from `<signal.h>` is how a timer delivers a pulse. No signal handler
    is installed anywhere in the core.
  - model_mgr sends `SIGKILL` to a hung or failed AI instance. That is the documented way to end
    another process (R1, R11).
- **Risk:** low. No asynchronous handler runs, so no signal-safety issue exists.

**D-21.6: `<stdio.h>`** (11 hits)
- **Where:** one include per program: `snprintf` for names and the status text, and `fprintf` for
  start-up errors before slog2 is registered.
- **Justification:**
  - The project's real-time rules ban `printf` in the loop, and the loop uses only slog2.
  - `snprintf` into a fixed buffer is bounded.
  - Stdio output happens only at start-up, in tools, or in the status text.
- **Risk:** low.

**D-21.10: `<time.h>`** (2 hits)
- **Where:** `lib/rt.h:10`, `supervisor/ai_call.c:38`.
- **Justification:** the loop's time base is `clock_gettime(CLOCK_MONOTONIC)` plus POSIX timers
  (`timer_create`, `timer_settime` with `TIMER_ABSTIME`). Those are the QNX real-time timing APIs,
  and they come from `<time.h>`. No wall-clock or locale-dependent function is used.
- **Risk:** low.

**D-2.2: dead code** (1 hit)
- **Where:** `model_mgr/main.c:562`, `SIGRTMIN + CANARY_FAULT_RT_OPEN_ACT`.
- **Justification:** the constant is 0, so the addition has no effect. It is kept on purpose: the
  fault table is indexed by name, and the first entry reads the same way as the others.
- **Risk:** none.

**D-7.4: string literal assigned to a non-const object** (1 hit)
- **Where:** `blackbox/main.c:229`, `char pend_name[64] = "";`.
- **Justification:** false positive. That line initializes an array; it does not point at a
  literal.
- **Risk:** none.

**D-misra-config: residual "unknown" identifiers** (about 20)
- **What:**
  - SDP types and enum constants (`io_write_t`, `_IO_XTYPE_*`, `_FTYPE_ANY`, `SECPOL_TYPE_NAME`,
    `sival_int`, `_IO_CONNECT`, `_IO_MAX`);
  - `sizeof(<type>)` expressions in `ipc_refuse_short` calls.
- **Justification:** tool configuration (section 3), not code.
- **Risk:** these lines are not fully checked by cppcheck. qcc with `-Wall -Wextra -Wconversion`
  checks them against the real headers.

## 6. Advisory rules (information only)

These rules are not enforced. The counts are after the fixes:
- 2.4 (10), 2.5 (14), 5.9 (22);
- 8.7 (7), 8.9 (21);
- 11.4 (1), 11.5 (7);
- 12.1 (143), 12.3 (50);
- 13.3 (9), 13.4 (9);
- 15.5 (185), 17.8 (1), 18.4 (5), 19.2 (13).

The largest are:

- **15.5** (single exit point): early `return` on error is the style of the code base.
- **12.1** (explicit precedence): about operator precedence that is already unambiguous.

## 7. Totals

| | Before (`73b30f3`) | After this block |
| --- | --- | --- |
| MISRA findings (all categories) | 1148 over 43 rules | 1098 over 34 rules |
| Mandatory | 25 (17.3, all false positives) | 24 (17.3, enforced by `-Werror`) |
| Required rules with findings | 27 | 18 (all deviated, section 5.2) |
| gcc extra warnings | 55 | 34 (32 `-Wcast-qual` = D-11.8, 2 analyzer false positives) |

The count of a few deviated rules went up slightly (10.3, 10.4, 10.8, 14.4, 15.6). The new
`-Wconversion` casts and the `errno` tests are what cppcheck counts there. The total still went
down by 50 findings and 9 rules.

Re-run with `make analyze`. The two gcc analyzer reports left are false positives (details in
`docs/evidence/2026-12-02_code_review.md`).
