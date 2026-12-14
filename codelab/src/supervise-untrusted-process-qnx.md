id: supervise-untrusted-process-qnx
title: Supervising an Untrusted Process with Deadlines on QNX 8.0
summary: Build a supervisor that asks an untrusted process for a command every 100 ms and falls back to a safe value when the answer is late, then find and fix the two ways QNX message passing can still stall it.
categories: Real-Time, Safety
tags: intermediate
platforms: QEMU
published: 2026-12-14
featured: false
status: published
authors: Santiago Carlos
feedback_link: https://github.com/SantiagoNCarlos/canary/issues

# Supervising an Untrusted Process with Deadlines on QNX 8.0

## Overview
Duration: 2:00

Many machines now have a part they cannot fully trust: a learned controller, a third-party
plugin, or any process complex enough to hang. The usual answer is a supervisor that asks that
process for a result on a fixed schedule and uses a safe value whenever the answer does not
arrive in time. QNX makes this look easy, because its message passing lets you put a kernel
deadline on any request. In this codelab you will build such a supervisor, break it in two ways
that surprise most people, and fix it.

### What you'll build

![The supervisor, at priority 18 on CPU 0, sends the untrusted worker, at priority 10 on CPU 1, a request with a 20 ms deadline every 100 ms. When the worker hangs, the supervisor applies a safe command in the same period, until the worker is back.](img/hero.png)

You will write three small C programs and run them on QNX 8.0 in QEMU. The **worker** is the
untrusted process: it answers each request with a command, and it hangs when you tell it to. The
**supervisor** asks the worker for a command every 100 ms. The **busy** program is a CPU load you
can start at any priority. All the timings are long on purpose, 100 ms periods and 20 ms
deadlines, so that every effect is just as visible in a software-emulated QEMU as on real
hardware.

> aside positive
>
> **Two surprises on the way.** In step 6, a hung worker borrows the supervisor's priority and
> starves everything else on its CPU. In step 7, a request with a 20 ms deadline holds the
> supervisor for almost 3 seconds. By the end of step 8 you will have fixed both.

### What you'll learn

- How QNX message passing works: `name_attach()`, `MsgReceive()`, `MsgReply()`, `name_open()`
  and `MsgSend()`.
- How to put a deadline on a request with `TimerTimeout()`, and how to fall back to a safe value
  in the same period.
- Why a QNX server inherits its client's priority, why that is a trap when the server is
  untrusted, and how `_NTO_CHF_FIXED_PRIORITY` avoids it.
- Why a deadline on `MsgSend()` is not enough against a server that cannot run, and how a helper
  thread and a deadline on your own channel make the supervisor independent of the worker.

### What you'll need

- A computer with QNX SDP 8.0 installed and a license for it. The free non-commercial license is
  enough. Getting the license and installing the SDP take some time and are not part of this
  codelab: follow
  [Get a free non-commercial QNX license](https://qnx.github.io/codelabs/get-non-commercial-qnx-license/)
  and the [QNX SDP 8.0 installation guide](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.qnxsdp.quickstart/topic/about.html)
  first.
- Either a Linux PC (x86_64), where QEMU can use KVM, or a Mac with Apple silicon running an
  x86_64 Linux virtual machine, where QEMU emulates the CPU in software. The SDP's tools run on
  x86_64 Linux, so on a Mac you install the SDP inside that virtual machine and do everything
  there. With [OrbStack](https://docs.orbstack.dev/machines/), for example,
  `orb create --arch amd64 ubuntu qnx` creates one and `orb -m qnx` opens a shell in it.
- Basic C and a terminal. You don't need to know QNX.

This codelab assumes the SDP is installed in `~/qnx800`. If yours is elsewhere, change that path
wherever it appears.

## Build and boot QNX 8.0 in QEMU
Duration: 10:00

You will build a small QNX 8.0 image with the SDP's `mkqnximage` tool and boot it in QEMU. Every
command in this step runs on your Linux machine (or inside the Linux VM on a Mac).

First install QEMU. On Ubuntu:

```bash
sudo apt install qemu-system-x86
```

On a Linux PC, check that you can use KVM. If `ls -l /dev/kvm` shows the file but you are not in
its group, run `sudo adduser $USER kvm` and log in again. Inside a virtual machine there is
usually no `/dev/kvm`, and that is fine: QEMU will emulate the CPU instead.

You log in to QNX over ssh with a key. If you don't have one yet, create it:

```bash
ls ~/.ssh/id_ed25519.pub || ssh-keygen -t ed25519
```

Now create a working directory for the whole codelab and build the image in a subdirectory of
it. `mkqnximage` needs the SDP's environment, which you load with `qnxsdp-env.sh`; do that in
every new terminal where you build.

```bash
mkdir -p ~/qnx-supervisor/image
cd ~/qnx-supervisor/image
source ~/qnx800/qnxsdp-env.sh
mkqnximage --type=qemu --arch=x86_64 --ssh-ident=$HOME/.ssh/id_ed25519.pub
```

The build takes about a quarter of a minute and leaves the image in `output/`. `--ssh-ident`
installs your public key, so that you can log in as root without a password.

To boot it, save this script as `~/qnx-supervisor/run-qemu.sh`. It uses KVM when it can, and
otherwise software emulation. It also forwards the guest's ssh port to `127.0.0.1:2222` on your
machine.

<!-- include run-qemu.sh -->

```bash
chmod +x ~/qnx-supervisor/run-qemu.sh
cd ~/qnx-supervisor/image
../run-qemu.sh
```

This terminal is now the QNX console; leave it open. The first boot creates the ssh host keys,
so it is slower than later ones. Wait for these lines:

```
Startup complete
QNX noname 8.0.0 ... x86pc x86_64
```

> aside positive
>
> To quit QEMU later, press **ctrl-a**, then **x**.

In a second terminal, add an ssh alias for the guest to `~/.ssh/config`. Every image you build
gets new host keys, so the alias does not record them:

```
Host qnxvm
  HostName 127.0.0.1
  Port 2222
  User root
  StrictHostKeyChecking no
  UserKnownHostsFile /dev/null
  LogLevel ERROR
```

Then log in:

```bash
ssh qnxvm uname -a
```

You should see `QNX noname 8.0.0 ... x86pc x86_64`. QEMU gives the guest two CPUs, numbered 0
and 1. The programs in this codelab use both: the supervisor runs on CPU 0, and the worker and
the load run on CPU 1, so that each experiment behaves the same way every time.

## Your first server and client
Duration: 8:00

QNX is a microkernel: drivers, file systems and your own programs are all separate processes,
and they talk to each other by **message passing**. A server creates a channel and waits on it
with `MsgReceive()`. A client connects to the channel and calls `MsgSend()`, which blocks until
the server answers with `MsgReply()`. Because the exchange is synchronous, the client knows
exactly when its request was handled, and the kernel can track who is waiting for whom. The
server makes itself findable with `name_attach()`, and the client finds it by that name with
`name_open()`.

Create the code directory:

```bash
mkdir -p ~/qnx-supervisor/code
cd ~/qnx-supervisor/code
```

Save the following four files in it. First `common.h`, shared by all the programs. It defines
the request and the reply, and two helpers: one runs a thread at a fixed priority with FIFO
scheduling (a higher number runs first, and a thread runs until it blocks or something of
higher priority is ready), and one keeps a thread on a given CPU.

<!-- include common.h -->

Next, `worker.c`, the untrusted process. It registers the name `codelab_worker` and answers every
request with a command computed from the request's sensor value. It runs at priority 10, a low
one. It has a bug you can trigger from outside: after `SIGUSR1` it takes the next request and
spins without replying, until `SIGUSR2` (or, for safety, 10 s later). The `-f` and `-u` options
are for steps 6 and 8; ignore them for now.

Notice that the worker creates its channel itself with `ChannelCreate()` and hands it to
`name_attach()`, instead of letting `name_attach()` create one. Step 8 explains why that matters.

<!-- include worker.c -->

Then `busy.c`, a CPU load you will need from step 6 on. It runs on CPU 1 at the priority you
choose, reports once a second how much of the CPU it actually got, and exits by itself.

<!-- include busy.c -->

Finally, the first version of `supervisor.c`. It connects to the worker, then every 100 ms it
sends a request and prints the answer. It runs at priority 18, above the worker. For every
period it prints how late it woke up, how long the call took and what it got.

<!-- include solutions/step3/supervisor.c -->

Build the three programs with the SDP's compiler, `qcc`, for QNX on x86_64, and copy them to the
guest:

```bash
source ~/qnx800/qnxsdp-env.sh
for p in worker supervisor busy; do qcc -Vgcc_ntox86_64 -Wall -Wextra -O2 -o $p $p.c || break; done
scp worker supervisor busy qnxvm:/tmp/
```

Now run them. Open a terminal on the guest (call it terminal 1), start the worker in the
background and the supervisor in the foreground:

```bash
ssh qnxvm
cd /tmp
./worker &
./supervisor
```

You should see something like this, ten lines a second:

```
worker: pid 663573, priority 10, CPU 1, channel with priority inheritance (the default)
supervisor: priority 18, CPU 0, period 100 ms
    1  late    1.2 ms  call     0.4 ms  worker +0.45
    2  late    1.2 ms  call     0.4 ms  worker +0.40
    3  late    1.1 ms  call     0.4 ms  worker +0.35
```

A delay of about a millisecond is normal: QNX handles timers on its clock tick, which is 1 ms by
default. Under software emulation the numbers jump around more.

Now make the worker hang. In a second terminal (terminal 2), send it `SIGUSR1` with `slay`, the
QNX tool that signals processes by name:

```bash
ssh qnxvm slay -s SIGUSR1 worker
```

Terminal 1 prints `worker: hanging on request ...` and then nothing at all. The supervisor is
stuck inside `MsgSend()`, waiting for a reply that never comes.

> aside negative
>
> **This is the problem the rest of the codelab solves.** `MsgSend()` waits for as long as the
> server takes. A supervisor in this state has stopped commanding the machine.

Release the worker:

```bash
ssh qnxvm slay -s SIGUSR2 worker
```

The worker replies, and the supervisor reports a single call that took several seconds. Stop
the supervisor with **ctrl-c**, and stop the worker with `slay worker`.

## A deadline on every request
Duration: 5:00

`TimerTimeout()` arms a kernel timeout for the next blocking call of the calling thread. If the
call is still blocked when the time is up, the kernel unblocks it and the call fails with
`ETIMEDOUT`. Here you arm it for the two ways `MsgSend()` can block: while the request is waiting
to be received (SEND-blocked) and while it waits for the reply (REPLY-blocked).

In `supervisor.c`, add the deadline after `PERIOD_NS`:

```c
#define DEADLINE_NS 20000000u /* 20 ms */
```

and replace `ask_worker()` with this version:

<!-- include solutions/step4/supervisor.c#^/\* Ask the worker -->

Every time you copy new binaries, stop the programs on the guest first, because QNX does not let
you overwrite a program that is running. Rebuild and copy, from the code directory on your
machine:

```bash
ssh qnxvm slay worker supervisor
for p in worker supervisor busy; do qcc -Vgcc_ntox86_64 -Wall -Wextra -O2 -o $p $p.c || break; done
scp worker supervisor busy qnxvm:/tmp/
```

Run the worker and the supervisor in terminal 1 as before, and hang the worker from terminal 2
with `slay -s SIGUSR1 worker`. This time the supervisor keeps its rhythm:

```
   41  late    1.2 ms  call     0.4 ms  worker -0.40
   42  late    0.3 ms  call    22.5 ms  no answer (Connection timed out)
   43  late    5.7 ms  call    21.3 ms  no answer (Connection timed out)
```

"Connection timed out" is the text of `ETIMEDOUT`. The first request timed out while the worker
held it; the next ones time out while they wait to be received, because the worker no longer
calls `MsgReceive()`. Release the worker with `slay -s SIGUSR2 worker`, and the answers come
back. The deadline is a little over 20 ms because the kernel handles the timeout on the next
clock tick.

## A safe fallback in the same period
Duration: 5:00

Detecting a late answer is only half of the job. A machine needs a command in every period, so
when the worker misses its deadline the supervisor should apply a value it can always trust,
right away and in that same period, and go back to the worker as soon as it answers again. In a
real machine the safe value would come from a simple controller you have verified; here it is
just `0.0`.

Add the safe command after `DEADLINE_NS`:

```c
#define SAFE_COMMAND 0.0
```

and replace `main()` with this version, which applies `SAFE_COMMAND` whenever `ask_worker()`
fails, counts the missed periods, and says when the worker is back:

<!-- include solutions/step5/supervisor.c#^int main -->

Stop the programs, rebuild, copy, and run the same experiment. Now every period has a command:

```
   43  late    1.2 ms  call     0.4 ms  worker +0.15
   44  late    2.6 ms  call    21.8 ms  SAFE   +0.00  (Connection timed out)
   45  late    3.2 ms  call    23.3 ms  SAFE   +0.00  (Connection timed out)
  ...
       worker is back after 62 missed periods
  106  late    0.9 ms  call     0.4 ms  worker +0.20
```

Under software emulation you may also see an occasional SAFE line while the worker is healthy:
the emulated CPU sometimes pauses for longer than the deadline, and the supervisor does exactly
what it should. On KVM this does not happen.

This is the classic pattern of a supervisor, and on many systems this is where the story ends.
The next two steps show where it is not enough.

## The priority inheritance trap
Duration: 8:00

When a QNX server receives a message, the kernel runs the receiving thread at the priority of the
client that sent it. This is usually exactly what you want: a server that does work for an
important client should not be delayed by less important work, which is how QNX avoids priority
inversion. But it also means that **the worker runs at the supervisor's priority while it holds
the supervisor's request**. A worker that hangs at that moment keeps spinning at 18, above
everything below 18 on its CPU, even after the supervisor's deadline has expired.

See it for yourself. In terminal 1, start the worker and the supervisor:

```bash
./worker &
./supervisor
```

In terminal 2, log in to the guest, hang the worker and look at its priority with `pidin`, the
QNX process and thread viewer:

```bash
ssh qnxvm
cd /tmp
slay -s SIGUSR1 worker
pidin -p worker
```

```
     pid tid name                         prio STATE          Blocked
 2039810   1 ./worker                      18f RUNNING
```

The worker was started at 10, and it is running at 18 (the `f` stands for FIFO scheduling). If
the state still reads RECEIVE, the worker has not received the next request yet; run `pidin`
again. Now
start a CPU load at priority 15 on the same CPU, which stands for any other work on the machine:

```bash
./busy -t 3
```

`busy` prints its first line and then nothing until the worker's hang ends by itself, 10 s after
it started. Only then does it get to run, and it reports that it got nothing while it waited:

```
busy: priority 15 on CPU 1 for 3 s
busy: got   0 % of CPU 1 over the last 9.8 s
busy: done
```

The supervisor itself was fine, because it runs on the other CPU and has its deadline. The
damage is to everything else: a hung, untrusted process took the supervisor's priority and used
it to starve the rest of its CPU.

The fix is to tell the kernel that this channel must not lend priorities. A channel created with
`_NTO_CHF_FIXED_PRIORITY` keeps its server at its own priority, whatever the client's priority
is. That is what the worker's `-f` option does. Stop the supervisor with **ctrl-c**, restart
the worker with the flag and run the experiment again:

```bash
slay worker
./worker -f &
./supervisor
```

In terminal 2:

```bash
slay -s SIGUSR1 worker
pidin -p worker
./busy -t 3
```

This time the hung worker stays at `10f`, and `busy` gets the CPU, about 100 % every second.
Release the worker with `slay -s SIGUSR2 worker`. From here on, always start the worker with
`-f`.

![CPU 1 while the worker hangs on a request. With the default channel, the worker runs at the supervisor's 18, above busy at 15, and busy gets 0 % of the CPU. With _NTO_CHF_FIXED_PRIORITY, the worker stays at 10, below busy, and busy gets about 100 %.](img/priority-trap.png)

## When the deadline does not hold
Duration: 7:00

The fixed priority creates a new situation, and it is worth a careful look. The worker now runs
at 10 even while it serves the supervisor. If anything between 10 and 18 keeps its CPU busy, the
worker cannot run, even to answer a request it would answer in microseconds. The supervisor's
deadline should take care of that. It does not.

In terminal 1, start the worker with `-f` and the supervisor, and leave the worker healthy. In
terminal 2, start the load in the background and look at both programs while it runs:

```bash
./busy -t 3 &
sleep 1
pidin -p supervisor
pidin -p worker
```

```
     pid tid name                         prio STATE          Blocked
 2498578   1 ./supervisor                  18f REPLY          2498562
     pid tid name                         prio STATE          Blocked
 2498562   1 ./worker                      10f READY
```

The supervisor is REPLY-blocked on the worker (the Blocked column shows the worker's process
ID): its request was delivered and it is waiting for the answer. The worker is READY: it has the request and would run if it could, but `busy` holds CPU 1. In
terminal 1 the supervisor stops printing, and when the load ends it reports one call that took
about as long as the load ran, with a 20 ms deadline:

```
   44  late    1.3 ms  call  2899.8 ms  SAFE   +0.00  (Connection timed out)
```

![Timeline of step 7: the supervisor is REPLY-blocked in MsgSend() for 2899.8 ms, although its deadline was 20 ms, because busy holds CPU 1 and the worker, READY with the request, cannot run.](img/deadline-stall.png)

The deadline expired after 20 ms, but the kernel only released the supervisor once the worker
could run again. I measured where the deadline holds and where it does not. It holds while the
request is still queued (the worker busy elsewhere, the supervisor SEND-blocked), and it holds
once the worker has run with the request, as in step 4. It does not hold when the request itself
woke a worker that was waiting in `MsgReceive()` and that worker then cannot run. The behavior
is consistent with the message copy being finished by the receiving thread itself, which the
timeout has to wait for. The QNX 8.0 documentation does not describe this case, so treat it as
observed behavior of QNX 8.0, and check it on your own system.

> aside negative
>
> **A deadline on a call to an untrusted process is only as good as that process's ability to
> run.** Without the fixed priority, the hung worker starves everything else; with it, a busy CPU
> can hold the supervisor.

The next step removes the dependency altogether.

## The fix: never wait on the worker
Duration: 8:00

The supervisor's main loop must never block in a call that depends on the worker. Instead, a
**helper thread** makes the `MsgSend()` on the loop's behalf, and the loop waits for the helper
on a channel of its own, with a deadline. No untrusted thread takes part in that wait, so the
deadline holds whatever the worker does. If the helper is still stuck on an earlier request, the
loop does not send another one; it applies the safe command and moves on.

![The main loop, at priority 18, sends the helper thread, at 17, a pulse to make the call; the helper calls MsgSend() on the worker, at 10, and sends a pulse back when the call returns. The loop waits on its own channel for 20 ms at most, then applies SAFE. If the worker never answers, only the helper is stuck.](img/helper-thread.png)

The loop and the helper talk with **pulses**: small, non-blocking messages that `MsgSendPulse()`
queues on a channel and `MsgReceivePulse()` receives. To wait with a deadline, the loop arms
`TimerTimeout()` with `_NTO_TIMEOUT_RECEIVE`, the state of a thread waiting in `MsgReceive()`.
`TIMER_ABSTIME` makes the deadline an absolute time, so a pulse left over from an earlier,
abandoned request does not extend it.

Before you change anything, keep the current binary so that you can compare the two versions:

```bash
ssh qnxvm cp /tmp/supervisor /tmp/supervisor-step5
```

In `supervisor.c`, add this line next to the other includes:

```c
#include <stdatomic.h>
```

Then add the helper thread and its two private channels just above `ask_worker()`:

<!-- include supervisor.c#^/\* The helper thread#after:^static int start_helper -->

Replace `ask_worker()` with this version:

<!-- include supervisor.c#^/\* Ask the worker -->

and in `main()`, start the helper right after the `name_open()` check:

```c
    if (start_helper() == -1) {
        perror("start_helper");
        return 1;
    }
```

The helper runs at 17, just below the loop, so it never delays it, and above everything else, so
a call goes out at once. Stop the programs, rebuild, copy, and repeat step 7's experiment with the
worker started with `-f`. The loop now keeps its rhythm through the whole load:

```
   11  late    0.9 ms  call    21.0 ms  SAFE   +0.00  (Connection timed out)
   12  late    0.9 ms  call     0.0 ms  SAFE   +0.00  (Resource busy)
   13  late    0.9 ms  call     0.0 ms  SAFE   +0.00  (Resource busy)
  ...
       worker is back after 30 missed periods
```

The first period waits out its 20 ms; while the helper is still stuck, the next ones apply the
safe command at once ("Resource busy" is the text of `EBUSY`). Run `./supervisor-step5` the same
way and you get step 7's multi-second stall again.

> aside positive
>
> **`TimerTimeout()` is not enough against an untrusted server.** A server can create its channel
> with `_NTO_CHF_UNBLOCK`. Then, when a REPLY-blocked client's deadline expires, the kernel does
> not release the client: it sends the server a pulse and lets the server decide when to reply.
> Any process may set this flag, and `name_attach()` sets it on the channel it creates when you
> don't pass one, which is why the worker creates its own. The worker's `-u` option uses
> `name_attach()`'s channel instead. Try `./worker -u` with `./supervisor-step5` and hang it: the
> supervisor stays blocked for as long as the hang lasts, with a 20 ms deadline. With
> the new `./supervisor`, only the helper is stuck and the loop carries on. The same idea applies
> to every thread that talks to an untrusted process: whatever waits on it must not be something
> you need, and something above it must be able to kill it.

When you are done, stop everything with `slay worker supervisor`.

## Wrap-up
Duration: 2:00

You built a supervisor that commands in every period whatever the worker does. You used QNX
message passing with `name_attach()`, `MsgSend()` and `MsgReply()`; put kernel deadlines on
requests with `TimerTimeout()`; fell back to a safe command in the same period; kept an
untrusted server at its own priority with `_NTO_CHF_FIXED_PRIORITY`; and made the supervisor's
loop independent of the worker with a helper thread, pulses and a deadline on its own channel.

These are the mechanisms at the core of [Canary](https://github.com/SantiagoNCarlos/canary), a
runtime supervisor for QNX 8.0 that lets a machine update the AI model that controls it while it
keeps running. Its supervisor asks an untrusted neural network for a command every 10 ms through
caller threads like the helper here, its model processes create their channels with
`_NTO_CHF_FIXED_PRIORITY`, and a verified controller's command is applied in the same 10 ms
whenever the model is late. Here it is keeping a simulated pendulum upright while a faulty
model is caught and rolled back:

![Canary's dashboard: a new AI model fails after a push, a verified controller takes over within the same 10 ms cycle, and the model is rolled back.](img/canary-demo.gif)

Its [architecture document](https://github.com/SantiagoNCarlos/canary/blob/main/docs/ARCHITECTURE.md#deadlines-against-an-untrusted-server)
tells how each of the problems in this codelab showed up there.

The complete code of every step is in
[`codelab/code`](https://github.com/SantiagoNCarlos/canary/tree/main/codelab/code).

### Further reading

- [`MsgSend()`](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/m/msgsend.html),
  [`TimerTimeout()`](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/timertimeout.html)
  and [`ChannelCreate()`](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/channelcreate.html)
  in the QNX 8.0 C library reference.
- The [High Availability Manager](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_attach.html)
  restarts a process that dies, without a human. A supervisor that has detected a hang can kill
  the worker and let HAM bring it back; Canary does exactly that.
- [`mkqnximage`](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/m/mkqnximage.html)
  has many more options, for example to add users or security policies to the image.
