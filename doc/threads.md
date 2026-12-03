# Helper threads: design plan

Status: stage 1 is implemented (`runtime/rt_helper.c`, the `W_Io` wait
in `runtime/rt_thread.ticn`, `read` and `reads` in `runtime/rt_io.ticn`).
Section 8 says what it settled.

## 1. Why

Unicon's threads are green threads in icnc (`runtime/rt_thread.ticn`,
`doc/internals.md` section 5): they run concurrently but never in
parallel, which keeps every built-in operation atomic and the collector
simple.  Their weakness is blocking system calls: a thread reading a pipe,
a socket or a terminal, waiting for a process, or looking up a host name
stops every thread until the call returns.

Real (operating-system) threads can remove that weakness without giving up
what the green threads provide, if they are used only as *helpers*:

- Icon code, the collector, compiled code and every Icon value stay on one
  thread, as now.
- A helper thread performs one blocking operation on plain C data and
  hands back a plain C result.  It never touches the Icon heap, string
  memory, descriptors, frames or any runtime state.
- The green thread that asked parks, as it does today for a mutex or a
  message queue, and the others run.  The main thread turns the result
  into Icon values when it picks it up.

Nothing in the collector or in compiled code changes, and nothing they
rely on becomes shared between threads.

## 2. How a blocking operation is handed off

The pieces already exist: a built-in describes what its thread waits for
in the thread's fields (`wkind`, `wdest`, ...) and returns `S_Block`; the
scheduler (`schedule`) parks the thread and runs another, and `wake`
finishes the wait with a status and a result.

A new kind of wait, `W_Io`, works the same way:

1. **Submit.**  The built-in copies what the operation needs into a job
   (a `malloc`ed C structure: the operation, the file descriptor or
   `FILE *`, sizes, a C copy of any string argument), puts it on the
   helpers' queue, records the job in the thread's fields and returns
   `S_Block`.
2. **Perform.**  A helper takes the job, makes the blocking call into its
   own `malloc`ed buffer, stores the outcome (bytes, count, `errno`) in the
   job and puts it on the completion queue.  It then sets a flag that makes
   the next safe point check for completions (as the time-slice timer sets
   `rt_preempt` and `rt_gc_pending`).
3. **Complete.**  At a safe point, or in `schedule` when no thread can
   run, the main thread drains the completion queue: for each job it builds
   the Icon result (a string in string memory, an integer, failure, `&errno`
   set) and calls `wake` for the waiting thread, then frees the job.

`schedule`, which today sleeps with `nanosleep` until the earliest deadline
when every thread is blocked, instead waits on the completion queue with a
deadline (a condition variable), so a finishing helper wakes it at once.

The two queues are the only shared data, each protected by a mutex.

## 3. When it is used

Handing off costs a little, so it is done only when it helps:

- only when the program has started threads (`spawn`); a program with one
  thread makes the call directly, as now;
- not while runtime code is suspended on the native stack (inside a call
  back into Icon, `rt_ncallproc` > 0), where a thread cannot park: the call
  is made directly, as now;
- only for operations that can block for long: reading pipes, sockets,
  terminals and devices, not regular files.

## 4. Safety rules

- A helper never reads or writes Icon memory, and a job holds no pointer
  into it.  Arguments are copied into the job; results are copied out by
  the main thread.  So collection and string compaction need no
  coordination with helpers.
- A file with an operation in progress is marked busy; another thread's
  operation on it waits (another `W_Io` reason), and `close` waits for the
  operation to finish.  So a `FILE *` is never used by two threads at once.
- Helpers block every signal (`pthread_sigmask`), so signals, including
  the time-slice timer and `SIGINT`, are still delivered to the main
  thread.
- At exit the process ends as now; helpers blocked in a call are not
  waited for.

## 5. Portability and configuration

Helpers use POSIX threads.  A build without threads (`THREADS=no`, or
where `pthread.h` is missing) keeps today's behavior exactly: every call
is made directly.  This becomes one of the optional features of the
build-time configuration discussed separately (`auto` checks for
`pthread.h`).  The C library's thread-safe variants are used in helpers
where the plain ones are not thread-safe (for example `getaddrinfo`
instead of `gethostbyname`).

## 6. Stages

Each stage is usable and verified on its own.

1. **The framework and reading.**  The job and completion queues, a small
   pool of helpers (started at the first `spawn`), `W_Io`, the change to
   `schedule`, the busy rule, the `THREADS` build option.  Operations:
   `read`, `reads` and `!f` on pipes, sockets, terminals and devices.
   Tests: two threads, one blocked reading a pipe while the other computes
   and writes to it; the same with sockets; and the full suite with
   threads off.
2. **Processes.**  Waiting for a child (`wait`, the end of `system()` and of
   a pipe opened with `open(..., "p")`).
3. **Network set-up.**  Connecting, accepting and host-name lookup (`open`
   of `"n"`, `"na"`, `"nl"` files, `getaddrinfo`).
4. **Messaging and SQL.**  The HTTP/HTTPS, SMTP and POP exchanges of
   messaging files and ODBC queries, which can wait on the network for
   long.
5. **Writing** to pipes and sockets that can fill up.
6. **Optional, later, each to be discussed:** a timer thread in place of
   the time-slice signal (which interrupts system calls); and collector
   work that can run beside the program, such as returning freed memory to
   the C library.  These touch the collector and are not part of the
   "safe" stages.

Not planned: running Icon threads in parallel, which would need every
runtime global per thread, locking around the heap, and a collector that
stops all threads.

## 7. Open questions

- The pool size: a fixed few (for example 4), or growing with demand up to
  a limit?
- Whether a regular file on a slow or network file system should count as
  "may block".
- Timeouts: Unicon has none on these operations, but a parked read could
  be given one later at no extra cost.

## 8. Stage 1 as implemented

- `THREADS=auto|yes|no` (`runtime/Makefile`, remembered in
  `runtime/threads` like `ERRJUMP`); `auto` is `yes` when `<pthread.h>` is
  found.  The compiler learns it through its generated include, links
  `-lpthread` when it is `yes`, and warns if its setting and the runtime's
  differ.
- Four helpers, started at the first hand-off, with every signal blocked.
  Jobs on one `FILE` run in order, one at a time; `close` waits until no
  job on the file is waiting or running.
- `read()` and `reads()` hand off when the program has started threads, no
  runtime code is suspended on the native stack, and the file is a pipe,
  socket or character device (decided once per file, `Fs_IoChecked` and
  `Fs_IoBlocks`).  The line-reading loop is shared with the direct path
  (`rt_read_line`, with the buffer's growth as a parameter: string memory
  directly, `malloc` in a helper).
- A finished job sets `rt_io_ready` and `rt_gc_pending`, so the next safe
  point drains the completions (`rt_io_poll`, which makes each result a
  string and wakes its thread); the scheduler, with no thread to run,
  waits for a completion or the next deadline instead of sleeping.
- A program that exits while a helper is blocked in a read exits at once.
- Not yet handed off: `!f` (an operator compiled inline, which cannot park
  a thread: a later stage), and the operations of stages 2 to 5.
- Tested by `tests/threadio.icn`: the main thread's speed while another
  waits for a slow pipe, against its speed alone (with helpers it keeps
  computing, as under Unicon; without, the whole program waits).  A
  `THREADS=no` build reads as before, so that test reports "no" there.
