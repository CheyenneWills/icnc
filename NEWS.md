# icnc news

What each release brings, newest first.  The details are in the git
commits; `HISTORY.md` tells how icnc came to be.

## v0.02

### String memory

* Strings live in areas of their own, sized by need, with a mark bitmap;
  a string that grows at the end of its area (`s ||:= t` in a loop) grows
  in place.  Collections compact string memory when it pays
  (`doc/string-memory.md`).
* `icncstats()` reports what the collector and string memory have done.

### Threads that wait do not stop the others

Unicon's threads are green threads; blocking system calls are now handed
to operating-system helper threads, so a thread that waits does not stop
the others (`doc/threads.md`):

* reads and writes of pipes, sockets and terminals, `!f` included (one
  poll helper waits on every pipe and socket at once);
* waiting for processes (`wait`, `system()`, closing a pipe);
* connecting, accepting and looking up hosts; UDP `receive()`;
* messaging files (HTTP, HTTPS, SMTP, POP) and SQL through ODBC;
* the time slice comes from a timer thread instead of a signal.

`THREADS=no` builds without them.  Still blocking every thread: a
messaging file's header subscripts, `key` and `pop`, and the SQL catalog
functions.

### Compatibility

* icnc reproduces the Unicon it is built against, an older release too:
  a probe run under that Unicon at build time measures the behaviors that
  differ between versions (`sort` of mixed numbers, built-in parameter
  counts, pattern numbering, pipe checks, magnitude suffixes,
  `methodnames()`).  Built against Unicon 13.2, every focused test passes
  against 13.2.
* The built-in functions a program sees follow its translator: ucode from
  Arizona Icon's `icont` sees only Icon 9.5's.  Under Icon semantics,
  `set()` and Unicon's open modes behave as in Icon.
* Unicon's `open()` of a pipe checks the command and waits for its first
  byte (errors 1050 and 1053); `&errortext` and `&errno` are kept as
  Unicon keeps them; `system()` and `close()` of a pipe give each
  dialect's status.
* `methodnames()` lists inherited methods, as Unicon now does; patterns
  are numbered from 1.
* Unicon packages' links, magnitude suffixes (`1k`), and `proc` and
  `variable` levels.
* Fixes found by running Rosetta Code's Icon and Unicon programs: `next`
  and `break` inside an `every`'s generator, a program without `main`
  (error 117 at startup), `record main()`, `0 ^ 0` (error 204), what
  `write` returns, objects' integer subscripts.
* `&time` is processor time, as in Icon and Unicon.
* Deliberate differences from the references are listed in
  `MAINTAINING.md` (section 6).

### Portability

* `&error`'s conversion of run-time errors works everywhere (`ERRJUMP`:
  LLVM's intrinsics on x86-64, the C library elsewhere); it failed on
  arm64.
* No glibc-only interfaces in the runtime.

### Performance

* Strings that grow by appending no longer copy themselves when several
  grow at once: two strings appended in turn 100,000 times took 876 ms in
  v0.01 and take 2 ms (the Unicon interpreter: 722 ms), in a seventh of
  the memory.
* Built-in functions are called directly from compiled code; a procedure
  returning one of its locals passes the value itself; short decimal
  strings convert to integers without the C library.  Over Unicon's
  benchmark programs, v0.02 is 1.07x as fast as v0.01 (geometric mean of
  15; up to 1.24x on programs that call a lot) and uses less memory in
  most of them.
* On an AMD Ryzen 9 9950X, the geometric mean of icnc's speedup over
  Unicon's benchmark programs: 2.4× the Unicon interpreter, 4.6× Arizona
  Icon's, 1.3× Unicon's compiler `iconc` (faster on 11 of 13 programs),
  1.9× gcon, 2.6× jcon.  `bench/run.py` runs them all.

### Documentation and tools

* `doc/internals.md` (how icnc works inside), `doc/typed-icon.md` (the
  runtime's language), `doc/highlights.md` (what is unusual about icnc),
  `doc/string-memory.md`, `doc/threads.md`.
* `MAINTAINING.md`: always compatible with the dialect, except obvious
  bugs in a reference, which are listed.
* `tests/run.sh` checks a test marked `# -icon` against Arizona Icon with
  Icon semantics; many new tests.
* `bench/run.py` also times Arizona Icon, gcon and jcon;
  `bench/perf-profile.sh` profiles the compiled programs with `perf`.

## v0.01

The first experimental release: a native compiler for Arizona Icon 9.5
and Unicon through LLVM, stackless (generators, co-expressions and
threads are frames on the heap; recursion is limited only by memory),
with its runtime written in typed Icon.
