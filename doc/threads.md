# Helper threads: design and record

Status: all eight stages are implemented (`runtime/rt_helper.c`, the
`W_Io` and `W_IoGen` waits in `runtime/rt_thread.ticn`, the hand-offs in
the built-ins that block, and the `S_Block` case at `!x` sites in
`compiler/icnc.icn`).  Sections 1 to 7 are the plan as first written;
sections 8, 10, 11 and 13 to 17 say what each stage settled, section 9
why the order changed after stage 1, and section 12 records collector
work that was tried and dropped.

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

Each stage is usable and verified on its own.  The order was revised
after stage 1 (section 9).

1. **The framework and reading** (done, section 8): the queues, a pool
   of helpers, `W_Io`, the scheduler's wait, the busy rule, `THREADS`;
   `read` and `reads` of pipes, sockets, terminals and devices.
2. **Pipes and sockets by readiness** (done, section 10).  One helper
   waits with `poll` on every pipe and socket that a green thread is
   reading, and reads
   whichever is ready, so any number of threads can wait at once (the
   pool stays for what cannot be polled).  Handed-off reads of pipes and
   sockets use the descriptor and a small buffer of icnc's own per file,
   not the C library's `FILE`, whose lock would otherwise be held during
   the wait and stop a writer on the same file.
3. **A timer thread** (done, section 11) in place of the time-slice
   signal, which interrupts system calls (`EINTR`) in the libraries the
   later stages use.  It
   keeps the signal's meaning (10 ms of the process's processor time) and
   sets the same flags; `THREADS=no` keeps the signal.
4. **Processes** (done, section 13): waiting for a child (`wait`,
   `system()`, closing a pipe).
5. **Network set-up** (done, section 14): connecting, accepting, host-name lookup.
6. **Messaging and SQL** (done, section 15): the exchanges of messaging
   files and ODBC queries.
7. **Writing** to pipes and sockets that can fill up (done, section 16).
8. **`!f`** (done, section 17): the file generator, which compiled code
   calls as an operator and so could not park a thread: compiled code's
   handling of `!` and of generator resumption learns that a thread
   waits.  (Everything stays on the main thread: no thread-safety
   concern.)

Not planned: running Icon threads in parallel, which would need every
runtime global per thread, locking around the heap, and a collector that
stops all threads; and collector work in helper threads beyond releasing
dead memory, which touches the collector (section 12: releasing was tried
and gained nothing).

## 7. Decisions

- Pool size: the pool (4 threads) is for operations that cannot be
  polled; pipes and sockets are waited on together by one helper (stage
  2), so their number is not limited by the pool.
- Regular files are treated as fast; `ICNC_IO_HANDOFF=all` makes every
  read of a file a hand-off (for slow or network file systems).
- No timeouts or other extensions: strict compatibility with Unicon.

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

## 9. Why the order changed

Stage 1 showed two limits: with a pool of four, a fifth thread's read
waits behind the others even when its data has arrived; and a helper
blocked reading a `FILE` holds that `FILE`'s lock, so a write to the same
pipe or socket from another thread stops the program until the read
ends.  Both are settled by reading pipes and sockets by readiness through
their descriptors (stage 2), before more operations are handed off.  The
timer thread comes next because the messaging and SQL libraries handle
interrupted system calls less carefully than icnc's own code.

## 10. Stage 2 as implemented

- **Streams.**  A pipe or socket (not UDP) is a *stream*: every read of
  it (`read`, `reads`, `ready`, and `select`'s test for buffered input)
  goes through a buffer of icnc's own, filled with `read(2)` on the
  descriptor, with or without threads, so the direct and handed-off reads
  always agree.  Its `FILE` is used only to write.  A buffer records the
  file it belongs to, since descriptors are reused, and goes when the
  file is closed.
- **The poll helper.**  Handed-off reads of streams go to one helper that
  waits with `poll` on every stream being read (and a pipe that announces
  new jobs), completes each read from its file's buffer when data
  arrives, and queues it like the pool's.  The first job on a file is its
  current one; its buffer belongs to the helper until it finishes.  Eight
  threads each waiting for a pipe that answers after a second now take a
  second in all (`tests/threadmany.icn`; eight seconds before helper
  threads).
- **The pool** (four threads) still reads terminals and devices through
  their `FILE`, and, with `ICNC_IO_HANDOFF=all`, regular files.
- **Compatibility.**  `ready` on a socket returns what icnc's buffer holds
  first (Unicon reads sockets unbuffered, so the bytes are the ones it
  would return); on a pipe with buffered input it is error 1048, as for
  Unicon's `stdio` buffer.  `tests/pipeio.icn` checks line ends, long
  lines, `reads` sizes and mixed reads against Unicon.

## 11. Stage 3 as implemented

With `THREADS=yes`, the time slice of Unicon's threads comes from a timer
thread (`rt_timer_thread`, `runtime/rt_helper.c`) instead of the
`SIGVTALRM` signal: it looks every 2 ms at the process's processor time
(`CLOCK_PROCESS_CPUTIME_ID`) and, after each 10 ms of it, sets
`rt_preempt` and `rt_gc_pending`, exactly as the signal handler did.  It
starts with the first thread and idles while no threads run.  No signal
interrupts system calls any more.  Two compute-bound threads switch about
every 10 ms, as before (29 switches in 0.33 s, against 33 with the
signal).  `THREADS=no` keeps the signal.

## 12. The collector: what was tried

Only work that nothing on the main thread touches until it ends can go
to a helper without changing the collector.  Marking (shared mark bits),
sweeping into free lists and string gaps (the main thread allocates from
them at once) do not qualify; releasing memory that is already dead (large
objects, emptied string areas, large strings) does.  Handing those
`free()` calls to a releaser thread was implemented and measured: no
difference, within noise, on a program with 87 collections freeing large
blocks (3.78 s either way), nor on one freeing 12,000 blocks of 3 MB
(6.45 s either way).  Release is not where collections spend their time,
so it was not kept.  A parallel marker would be the next step, but it
needs atomic mark bits and so is outside the safe stages.

## 13. Stage 4 as implemented

`wait(pid)` (without the `n` option), `system()` and `close()` of a pipe
hand the wait to the pool when the program has threads and no runtime
code is suspended on the native stack (`rt_io_waiter`); the thread waits
(`rt_io_park`) and the others run.  The helper calls `waitpid`, `system`
or `pclose` itself: glibc's `system` is thread-safe and handles `SIGINT`
and `SIGQUIT` as it does for any caller.  `wait`'s string is made by the
same function either way (`rt_wait_status`), and the statuses of
`system` and `close` are converted on the main thread by the same
function the direct calls use (`rt_proc_status`).

Checking the results against the references found that icnc's statuses
were wrong before threads: `close()` of a pipe now gives the exit status's
byte, 0 when the command was killed (as Icon and Unicon do; icnc gave the
raw status), and `system()` gives the wait status itself under Icon
semantics (exit 6 is 1536) and the exit status, or the signal, under
Unicon's (icnc gave -1 for a killed command).  `tests/procstatus.icn`
(Icon) and `tests/threadproc.icn` (Unicon, with threads) check them.

Unicon's `open()` of a pipe reads ahead: it fails, without a run-time
error, when the command's first word (up to a space; a word with a `/` is
not checked) is not a program on `PATH` (`&errornumber` 1050), and a read
pipe waits for the command's first byte; with none, it fails once the
command has finished, 1053 if it exited with 0, else 1050.  icnc does the
same under Unicon semantics (`tests/pipeopen.icn`; Icon opens such pipes
normally, `tests/procstatus.icn`).  The first byte is waited for in the
file's own buffer: with threads, by the poll helper (operation `IO_PEEK`,
which leaves the byte in the buffer), and a command that wrote nothing is
closed by a pool thread, since `pclose` waits for it.

The pool's first job can now start the helpers, so the poll helper may
run with no stream to wait on: its `poll` array is now sized for the wake
pipe alone (a crash found by `threadproc`).

## 14. Stage 5 as implemented

Accepting a connection (`open(s, "na")`), connecting (`open(s, "n")`,
which looks the host up first) and `gethost(name)` hand their waits to
the helpers when the program has threads and no runtime code is
suspended on the native stack; the thread waits and the others run.

* An accept is the poll helper's (`IO_ACCEPT`): it waits until the
  listener is readable and then accepts.  Listeners do not block (they
  are set `O_NONBLOCK`), so an accept never waits inside `accept` itself,
  where another thread's accept could have taken the connection; the
  direct path likewise waits by `poll`.  Accepted sockets are made
  blocking (BSD systems pass the flag on).
* A connection is a pool thread's (`IO_CONNECT`): the same
  `rt_sock_connect`, look-up and time-out included, runs there; the file
  is made on the main thread (`rt_sock_finish`).
* `gethost` is a pool thread's (`IO_GETHOST`): `rt_host_lookup` returns
  plain C strings, and the record is made on the main thread
  (`rt_gethost_finish`).

As in Unicon, an accept has no time-out.  `tests/threadnet.icn` connects a
program to itself across threads, which would hang if an accept stopped
every thread.

## 15. Stage 6 as implemented

Stage 6 adds a general job (`rt_io_submit_call`): a plain C function runs
on a pool thread, then a finishing function runs on the main thread and
wakes the waiting thread.  Jobs carry a key, the messaging connection or
the database: jobs with the same key run one at a time, in order, and
`rt_io_quiesce(key)` waits for them before the main thread touches the
connection itself.

* **Messaging** (`rt_msg.c`): opening (the connection, TLS, and the
  SMTP or POP exchange that starts it), `read`, `reads` and `close` (the
  SMTP and POP exchanges that end it) run on a helper.  The network code
  no longer touches the runtime's globals: errors are kept in the
  connection (`m->err`) and reported on the main thread, the TLS library
  and contexts are made on the main thread before a helper connects, and
  `getpwuid_r` replaces `getpwuid`.
* **SQL** (`rt_odbc.c`): opening (the connection), `sql()` (the
  statement), `fetch()` (the fetch; the row's record is made on the
  main thread) and `close` (the disconnection) run on a helper.

Still direct, and so still waiting with every thread: a header subscript
(`m["Status-Code"]`), `key(m)` and `pop(m)` (the first of these on an
HTTP file sends the request; on a POP file they fetch a message), writes
to messaging files (stage 7), and the catalog functions (`dbtables`,
`dbcolumns`, `dbkeys`, `dbdriver`, `dbproduct`, `dblimits`).
`tests/messaging/threadmsg.icn` and `tests/odbc/threadsql.icn` check the
helpers (a slow HTTP reply; a slow SQLite query).

## 16. Stage 7 as implemented

`write()` and `writes()` to a pipe or a stream socket, and `flush()` of
a pipe, go to a helper when the file cannot take data now (a `poll` for
`POLLOUT` with no wait) or when a write to it is already pending; every
other write stays on the main thread, so a program that writes to a
reader keeping up pays nothing.  The arguments are converted to strings
on the main thread and gathered into one buffer; the helper only writes
the bytes (`fwrite` to a pipe's stdio stream, `write` to a socket).  The
jobs are keyed by the file, so they run in order behind a pending write,
and the write's result (the last argument, as `do_write` gives it) is
put in the thread's result before it waits.  A `write()` that names
several files is written directly.

A pipe that polls writable has room for `PIPE_BUF` bytes, which a pipe's
stdio buffer does not exceed on the systems icnc is built on, so a direct
write that follows a successful poll does not wait.  A write error found
by a helper makes the write fail with `&errno` set, where the direct
path's socket write is error 214.

`receive()` on a UDP socket with nothing waiting is a helper's too: it
waits for the datagram (up to the time-out, if one is given) and takes
it, and the record is made on the main thread.

`tests/threadwrite.icn` (a pipe whose reader starts a second late; 20000
lines in order through a slow pipe; a socket whose reader is another
thread that waits a second, which would hang if the write stopped every
thread) and the UDP case in `tests/threadnet.icn` check it against Unicon.

## 17. Stage 8 as implemented: `!f`

`read(f)` can wait for a helper because it is a built-in function:
`invoke` calls it, and a built-in that returns `S_Block` makes the thread
wait and gives the scheduler the frame to run next.  `!x` is an operator
and a generator: compiled code calls `op_bang`, and later `rt_genresume`,
as plain functions that return a status, so a thread inside them had
nowhere to go while it waited; and the compiler cannot tell `!f` from
`!L` or `!s`, since the operand's type is known only at run time.

So `!x` learned one more status rather than a new operator:

* **The generator.**  `bang_file_resume`, which produces the next line of
  `!f`, hands the read to a helper under the same conditions as `read()`
  (`rt_bang_handoff`: the program has threads, no runtime code is
  suspended on the native stack, the file may block) and returns
  `S_Block`.  The wait is marked a generator's (`W_IoGen`), so `wake`
  gives the thread `S_Susp` for a line instead of `S_Ret`; at end of file
  it is `S_Fail`, as before.  On the first call, `gen_start` puts the
  generator in its site before passing `S_Block` on, so that it can be
  resumed once the thread is woken.
* **Compiled code.**  At each `!x` site (and only there),
  `generator_tail` adds one case to the switch on the status, both for
  the first call and for resumption: `S_Block` goes to a block that calls
  `rt_genwait`, which makes the thread wait and returns the frame to run
  next; the thread continues in a new block that loads the status the
  wake left in its frame and returns to the same switch.  Lists, strings,
  tables and records never return `S_Block`, so `!` on them runs the
  same code as before, with one more case in a switch.
* **The other callers.**  `!` called as a procedure value goes through
  `invoke`, which already handles `S_Block`; `rt_resume` now does too.
  Runtime code that runs a generator on the native stack has
  `rt_ncallproc` set, so `!f` there reads directly, as everything else
  does inside nested calls.

Still direct: `!m` over a messaging file, and `!f` over a file that is
not a pipe, socket or terminal (a regular file does not wait).
`tests/threadbang.icn` checks `!f` over a slow pipe (the main thread
computing meanwhile), a loop that leaves the generator after two lines,
and a regular file, against Unicon.
