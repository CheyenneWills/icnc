# icnc — a native compiler for Icon and Unicon

> **Warning: this is an experimental project.**  icnc passes the test
> suites of both Arizona Icon and Unicon, apart from a few known
> exceptions (see "Tests and verifying compatibility" below), but the code
> itself has not been thoroughly reviewed.  Do not rely on it where
> correctness matters without testing your own programs carefully.

`icnc` compiles programs in the [Icon](https://www2.cs.arizona.edu/icon/)
programming language, and in its successor [Unicon](https://unicon.org),
to native executables through [LLVM](https://llvm.org).  Compiled
programs typically run 3–4 times faster than the Icon/Unicon interpreter
(`iconx`) and somewhat faster than Unicon's optimizing compiler (`iconc`).

* **Arizona Icon 9.5 semantics** by default; Unicon semantics with
  `-unicon`, and Unicon syntax (classes, packages, `thread`, `critical`,
  patterns, ...) with `-U`.
* **Stackless.**  Every procedure activation is a heap frame and every
  transfer of control is a guaranteed tail call, so co-expressions,
  generators and threads cost a pointer swap, recursion is limited only by
  memory, and the garbage collector is precise.
* **Self-hosting.**  The compiler is written in Icon (`compiler/icnc.icn`)
  and compiles itself.
* **A runtime written mostly in Icon.**  Most of the runtime is written in
  *typed Icon*, a small extension of Icon with machine types that `icnc
  -sys` compiles (`compiler/sysgen.icn`).  The rest is C: the interfaces to
  the operating system and to C libraries.
* **0BSD license.**  Compiled programs carry no obligations from icnc.

`doc/highlights.md` describes what is unusual about icnc, compared with
other Icon implementations and with compilers in general.

## Running icnc

```
icnc [options] file.icn ...
```

icnc translates each file with the Icon (or, with `-U`, Unicon)
translator, compiles the result and the files it links to native code, and
writes an executable.  It needs clang and that translator at hand when it
runs (see Installing).

| Option | Meaning |
|---|---|
| `-o name` | the executable's name (default: the first file's name) |
| `-unicon` | Unicon semantics where they differ from Icon 9.5 |
| `-U` | Unicon syntax: translate with `unicon` instead of `icont` |
| `-O n` | LLVM optimization level (default 2) |
| `-S` | write the LLVM IR (`name.ll`) and stop |
| `-k` | keep the intermediate files |
| `-shared` | a program for `load()`: write `name.so` |
| `-sys` | compile typed Icon (for the runtime; see `compiler/sysgen.icn`) |
| `-version` | print icnc's version and stop |

For example:

```
icnc hello.icn && ./hello
icnc -U -unicon -o server server.icn
icnc -shared child.icn          # child.so, for load("child")
```

Environment variables:

| Variable | Meaning |
|---|---|
| `ICNC_HOME` | where icnc's support files are, if it cannot find them (see Installing) |
| `ICNC_ICONT` | the Icon translator, Arizona Icon's or Unicon's (default: the one recorded at installation, else `icont` on `PATH`) |
| `ICNC_UNICON` | the Unicon translator for `-U` (default: likewise, `unicon`) |
| `IPATH`, `LPATH` | directories for `link` and `$include`, as for icont |
| `ICNC_GCTHRESHOLD` | collect after this many bytes (a fixed threshold, for testing) |
| `ICNC_GCSTATS` | print a line about each garbage collection |
| `ICNC_NORECYCLE` | do not reuse procedure frames (for testing) |
| `ICNC_STRCOMPACT` | compact string memory at every collection (for testing) |
| `UNICON_SMTPSERVER`, `UNICON_USERADDRESS` | SMTP server and sender for `mailto:` files |

## Installing

### Requirements

To build icnc:

* **clang and LLVM** (`clang`, `llvm-link`); developed with LLVM 23.
* **An Icon translator**: `icont` and `iconx` from Arizona Icon 9.5 or from
  Unicon.  Bootstrapping runs the compiler once under `iconx`, and every
  compilation uses `icont` (or `unicon` for `-U`) as its front end.
* **GMP**, **libxcrypt** (`-lcrypt`) and **LMDB**, with their headers.
* The headers of unixODBC (`sql.h`) and Xlib (`X11/Xlib.h`), for the C
  parts of the runtime.

Compiled programs link with GMP, libcrypt and LMDB.  These are loaded only
when a program uses them: libX11 (graphics), libssl (HTTPS) and libodbc
(SQL).

### Configuring

icnc needs an Icon translator to build and to run, and the tests compare it
with a reference Icon and Unicon.  Say which ones in `config.mk` (copy
`config.mk.example`), or on the `make` command line.  icnc reproduces the
Unicon it is built against, an older release too: when the runtime is
built, a probe run under that Unicon measures the behaviors that differ
between its versions (`MAINTAINING.md`, section 4.3).

| Variable | Meaning |
|---|---|
| `ICON_HOME` | Arizona Icon 9.5: a built source tree or an installation prefix, with `bin/icont` and `bin/iconx` |
| `UNICON_HOME` | Unicon: likewise, with `bin/unicon`, `bin/icont` and `bin/iconx` |
| `ICON_TESTS`, `UNICON_TESTS` | the test suites (`tests/general`), when they are not under the homes above |
| `ICON_IPL` | Arizona Icon's library (`ipl`), likewise |
| `THREADS` | helper threads for blocking system calls (`doc/threads.md`): `yes`, `no` (every call made directly) or `auto` (the default: `yes` if `pthread.h` is found) |
| `ERRJUMP` | how `&error` converts an error to failure: `builtin` (LLVM's intrinsics, x86-64 only), `libc` (portable) or `auto` (the default: `builtin` on x86-64, `libc` elsewhere) |

Unset, the tools on `PATH` are used.  The bootstrap uses `ICON_HOME`'s
`icont` and `iconx` if it is set, otherwise `UNICON_HOME`'s.  Nothing about
their locations is assumed.

When `UNICON_HOME` is set, the runtime build also runs a small probe
program under that Unicon and adopts the behaviors that differ between
Unicon versions as settings: the built-in functions' parameter counts,
whether `sort` orders integers and reals together, the digits of a real's
image.  It prints what it found.  `MAINTAINING.md` explains how to handle
the changes a probe cannot.

### Building

```
make            # build the runtime and bootstrap bin/icnc
make check      # the focused tests and the Arizona Icon suite
make verify     # compare icnc with the configured Icon and Unicon (all tests)
```

The bootstrap translates `compiler/icnc.icn` with `icont` (running under
`iconx`), uses that to compile icnc natively (`bin/icnc1`), and lets
`bin/icnc1` compile icnc again (`bin/icnc`); the two generated LLVM files
must be identical.  It then checks that the native compiler compiles each
typed-Icon runtime module to the same code.

### Installing

```
make install                    # in /usr/local
make install PREFIX=/usr        # or elsewhere; DESTDIR is honored for packaging
make uninstall
```

This installs:

| Path | Contents |
|---|---|
| `PREFIX/bin/icnc` | the compiler |
| `PREFIX/lib/icnc/librt.bc`, `builtins.def`, `version` | the runtime and the list of built-in functions, which icnc needs to compile programs |
| `PREFIX/lib/icnc/icnc.conf` | the Icon and Unicon translators the build was configured with, if any (the build writes it as `runtime/icnc.conf`, which `bin/icnc` in the tree uses too) |
| `PREFIX/share/doc/icnc/` | this file, `LICENSE`, `HISTORY.md`, `MAINTAINING.md` |

`BINDIR`, `LIBDIR` and `DOCDIR` override the individual directories.
icnc finds its support files from where its executable is: in
`../lib/icnc` (or `../lib64/icnc`, `../libexec/icnc`) relative to its own
directory, or, when it is run from a source tree, in the tree's
`runtime/` (so `bin/icnc` works without installing, also through a
symbolic link).  `ICNC_HOME` overrides both, naming a source tree or the
support directory.

#### Versions

The build takes icnc's version from git (`git describe --tags --dirty
--always`, by `version.sh`): `v0.01` on a tagged commit,
`v0.01-3-gabc1234` three commits later, with `-dirty` added when the tree
has uncommitted changes.  A source archive made with `git archive` carries
it in the file `VERSION`; otherwise it is `unknown`.  `icnc -version`
prints it, every compiled program contains the string `icnc version ...`
(`strings prog | grep 'icnc version'`), and icnc warns when the runtime it
finds was built for a different version.  A new version rebuilds icnc and
its runtime.

At run time icnc needs clang, and the translator: the one recorded in
`icnc.conf`, or `icont` and `unicon` on `PATH`, or those named by
`ICNC_ICONT` and `ICNC_UNICON`.  Compiled programs need only the shared
libraries listed under Requirements.

## About icnc

### How icnc fits with Arizona Icon and Unicon

icnc is a back end, not a whole new implementation.  It needs no
modifications to Arizona Icon or Unicon: it uses their translators,
libraries and include files as they are, built or installed in the usual
way.  Nor does it alter the language: a program means the same compiled
by icnc as it does run by `iconx`, apart from the differences listed
below.  (Typed Icon, the extension the runtime is written in, is used
only by `icnc -sys` to build the runtime; it is not part of the language
icnc accepts for programs.)

```
prog.icn --icont -c--> prog.u (ucode) --icnc--> prog.ll (LLVM IR) --clang -flto--> prog
                       (unicon -c with -U)          + runtime/librt.bc
```

* The **front end** is the translator of an existing Icon installation:
  `icont -c` from Arizona Icon 9.5 (or the copy that Unicon installs), or
  `unicon -c` for Unicon syntax.  It turns source into *ucode*, the text
  form of Icon's virtual-machine code, which icnc translates to LLVM.  So
  icnc accepts exactly the language its front end accepts, including
  `$include`, `$define` and `link`.
* **Libraries** are found as the Icon tools find them: `link` searches the
  source's directory, `$IPATH`, and the library directories of the
  installed Icon or Unicon (the IPL, Unicon's `uni/lib`).  Library modules
  are compiled from source along with the program.
* **Semantics** follow Arizona Icon 9.5.  Where Unicon differs (for
  example `list(n)`, `set`, string invocation, `&features`, error
  messages), the `-unicon` option selects Unicon's behavior; `-U` implies
  the Unicon front end.
* **Built-in functions follow the translator**, as each language's linker
  does: a program translated by Arizona Icon's `icont` sees only Icon
  9.5's functions (names such as `max` or `fork` are ordinary variables
  there), one translated by Unicon (`-U`, or Unicon's `icont`) sees
  Unicon's.
* **Testing** compares icnc's output with the reference implementations:
  Arizona Icon's test suite, Unicon's `tests/general`, and Unicon's own
  output for focused tests of each feature.

#### What is supported

The whole of Icon 9.5, including co-expressions, string scanning, large
integers, `loadfunc` (with `icall.h`-compatible external values), tracing,
error conversion, `display`, and the graphics facilities.  From Unicon:

* classes, methods, packages and reflection (`classname`, `fieldnames`,
  `methodnames`, ...);
* the POSIX interface (processes, signals, users and groups, file
  status, directories), sockets (TCP, UDP, Unix), `select`;
* SNOBOL-style patterns;
* threads (`thread`, `spawn`, `wait`, mutexes, condition variables,
  `critical`, the message operators `@>`, `<@`, `@>>`, `<<@`, `Attrib`);
* messaging files: `open(url, "m")` for HTTP, HTTPS, SMTP, POP and finger;
* tasks and execution monitoring: `load()`, `EvGet()`, `eventmask()`,
  `&eventsource`, `&eventcode`, `&eventvalue`, `variable(s, C)`,
  `keyword(s, C)`;
* SQL databases through ODBC (`open(dsn, "o")`, `sql`, `fetch`,
  `dbtables`, `dbcolumns`, ...);
* DBM database files (`open(name, "d")`);
* `array()`.

#### Differences

* **Threads are green threads**: they run concurrently but not in
  parallel (the runtime switches between them at safe points, and every
  10ms of CPU time).  Blocking system calls are handed to helper threads,
  so a thread that waits does not stop the others (`doc/threads.md`):
  reads and writes of pipes, sockets and terminals (`!f` included),
  waiting for processes, connecting, accepting and looking up hosts,
  messaging files and SQL.  A few still block every thread: a messaging
  file's header subscripts, `key` and `pop`, and the SQL catalog
  functions.
* **Deep recursion** never overflows a stack; it uses memory until the
  program runs out.
* **Set and table iteration order** differs from Icon's (the language
  leaves it unspecified).
* **Graphics**: X11 only (no 3D), colors are not gamma-corrected, images are
  GIF only, and mutable colors (`NewColor`) are not available.
* **DBM files** are stored with LMDB (as `name.pag` and `name.dir`), not in
  gdbm's format.
* **Monitoring** reports procedure events (call, return, failure,
  suspension, resumption) and the program's exit; `event()` and the events
  of built-in functions and lines are not implemented.  A program to be
  loaded is compiled with `icnc -shared`.
* **Storage**: there is no static region, and the string and block
  regions grow as needed rather than having fixed sizes, so `&regions`
  gives Icon 9.5's configured sizes (`STRSIZE`, `BLKSIZE`, 500000) under
  Icon semantics and the actual sizes with `-unicon`.  `icncstats()`
  (programs can test `$ifdef _ICNC`) gives the allocator's own figures;
  `doc/string-memory.md` describes how strings are stored.
* Not implemented: audio, OpenCL, `&pick`; assigning an integer to an
  element of a real `array()` keeps it an integer.

### Tests and verifying compatibility

`make verify` checks icnc against whatever Icon and Unicon are configured,
an installed one or a build of the sources, and each runner's first line
names the tools it compared with:

* `tests/run.sh` compiles each focused test with the reference `icont` (or
  `unicon`), runs it under the reference `iconx`, and compares the output
  with icnc's;
* `tests/arizona.sh` and `tests/suite.sh` run the two languages' own test
  suites, which come with their source trees (an installed Icon or Unicon
  has none: point `ICON_TESTS` and `UNICON_TESTS` at a source checkout);
* `tests/load.sh` and `tests/graphics.sh` run the same programs under the
  reference Unicon to get the expected output.

So to check icnc against an installed Unicon, set `UNICON_HOME=/usr` (or
wherever its `bin` is) and `UNICON_TESTS` to a checkout's `tests/general`,
and run `make verify`.

| Script | What it checks |
|---|---|
| `tests/run.sh` | the programs in `tests/`, against the reference Unicon's output (or a stored `.std` file) |
| `tests/arizona.sh` | Arizona Icon's test suite, with Arizona Icon's `icont` as icnc's front end and its IPL |
| `tests/suite.sh` | Unicon's `tests/general` |
| `tests/graphics.sh` | graphics under Xvfb, and keyboard and mouse input sent with xdotool |
| `tests/messaging.sh` | HTTP, HTTPS, SMTP and POP files, against local servers (Python) |
| `tests/load.sh` | `load()` and `EvGet()` monitoring |
| `tests/odbc.sh` | SQL through unixODBC, with a small SQLite test driver |
| `tests/toolset.sh` | how the runners choose the reference tools |

Against Icon 9.5.25 and Unicon 13.3 built from their current sources,
icnc passes 88 of the 89 Arizona tests and 59 of the 61 Unicon tests it can
compile.  The failures: `ilib` in both suites prints a set with the IPL's
`simage`, whose element order is the order of Icon's internal hash table
(icnc's tables hash differently; the language leaves the order
unspecified), and `deeprec` expects the C stack to overflow, which cannot
happen in a stackless implementation.

### Performance

`bench/run.py` times the benchmark programs that come with Unicon (plus
Arizona Icon's `ipxref`) under each implementation it finds, checking each
one's output against the Unicon interpreter's.  On an AMD Ryzen 9 9950X
(median of 5 runs; Unicon 13.3 built from its sources at fbe46e32, gcon
v0.10.0), the geometric mean of icnc's speedup over the programs each
implementation runs:

| Compared with | icnc is | Programs |
|---|---:|---:|
| Unicon interpreter (`iconx`) | 2.4× faster | 15 |
| Arizona Icon 9.5's interpreter | 4.6× faster | 7 (Icon syntax) |
| Unicon's compiler (`iconc`) | 1.3× faster | 13 it compiles |
| gcon | 1.9× faster | 8 |
| jcon | 2.6× faster | 4 |

icnc is faster than `iconc` on 11 of those 13 programs (fannkuch about
even) and slower on two that spend their time in small procedure calls
(spectral-norm 0.84×, ipxref 0.89×).  NEWS.md has the figures each
release was measured at.
`bench/perf-profile.sh` profiles the compiled benchmarks with `perf`.

### Layout

| Path | Contents |
|---|---|
| `compiler/icnc.icn` | the compiler: ucode to LLVM IR, and the driver |
| `compiler/sysgen.icn` | the typed-Icon code generator (`icnc -sys`) |
| `doc/highlights.md` | what is unusual about icnc, among Icon implementations and compilers |
| `doc/internals.md` | how icnc works inside: values, frames, compiled code, memory |
| `doc/typed-icon.md` | typed Icon, the runtime's language, and how it differs from Icon |
| `doc/string-memory.md` | how strings are stored (`runtime/rt_str.ticn`) |
| `doc/threads.md` | helper threads for blocking system calls (`runtime/rt_helper.c`) |
| `compiler/ids.icn` | numbers the compiler and runtime share (keyword ids, dialects); `runtime/ids.h` is made from it |
| `runtime/*.ticn` | the runtime in typed Icon (`.ticn`, "typed icn") (`rt_types.ticn` holds the shared declarations) |
| `runtime/*.c`, `rt.h` | the runtime's interfaces to the system and to C libraries |
| `tests/` | tests and their runners |
| `config.mk.example` | the configuration (copy to `config.mk`) |
| `.clang-format` | the C style (see `MAINTAINING.md`) |
| `version.sh`, `VERSION` | icnc's version (from git, or filled in by `git archive`) |
| `bench/` | the benchmark harness and the perf script |
| `HISTORY.md` | how icnc came to be |
| `NEWS.md` | what each release brings |
| `MAINTAINING.md` | how to keep icnc current with Icon and Unicon |
| `runtime/probe/` | the build-time probe of the configured Unicon (`dialect.inc`) |

#### The two dialects in the source

Most of icnc serves Arizona Icon and Unicon alike; a few places choose
between them by `-unicon` (in the compiler `opt_unicon`, in the runtime
`icn_compat`), and each is marked with a `[dialect]` comment saying what
differs (`grep -n '\[dialect\]' compiler/*.icn runtime/*`).

Runtime files that both dialects use:

| File | Contents |
|---|---|
| `rt_types.ticn` | shared layouts and declarations |
| `rt_main.ticn` | startup, errors, tracing, signals, `display` |
| `rt_proc.ticn` | frames, calls, generators, co-expressions |
| `rt_gc.ticn` | the garbage collector and allocator |
| `rt_str.ticn` | string memory (`doc/string-memory.md`) |
| `rt_value.ticn` | variables, conversions, comparison, hashing |
| `rt_arith.ticn`, `rt_struct.ticn` | operators, subscripts, generators |
| `rt_list.ticn`, `rt_table.ticn` | lists, sets and tables |
| `rt_fn.ticn`, `rt_fn2.ticn` | built-in functions |
| `rt_io.ticn`, `rt_func.c`, `rt_func2.c` | input and output, `stat` |
| `rt_image.ticn`, `rt_keyword.ticn`, `rt_builtin.ticn` | `image`, keywords, the built-in table |
| `rt_big.ticn` | large integers (GMP) |
| `rt_extern.ticn` | `loadfunc` and external values |
| `rt_color.ticn`, `rt_window.c` | colors, palettes and graphics |
| `rt_special.c` | dispatch for special files |

Runtime files for Unicon's extensions:

| File | Contents |
|---|---|
| `rt_posix.c` | the POSIX interface, sockets |
| `rt_reflect.ticn` | classes and reflection |
| `rt_pattern.ticn` | patterns |
| `rt_thread.ticn` | threads and messages |
| `rt_load.ticn` | `load()` and monitoring |
| `rt_msg.c` | messaging files |
| `rt_odbc.c` | SQL through ODBC |
| `rt_dbm.c` | DBM files |

### License

0BSD; see `LICENSE`.  The ports of Icon 9.5's code (color names and
palettes, error messages, the `icall.h` interface, graphics behavior) come
from its public-domain sources.
