# Keeping icnc current with Icon and Unicon

These instructions are for whoever updates icnc when Icon or Unicon
changes, a person or an AI agent.  They say where icnc depends on the two
languages, how to find out what a new release changed, and where in the
code each kind of change is handled.  Read `README.md` first for what icnc
is and how it is built, and `doc/internals.md` for how it works inside.

Arizona Icon 9.5 is feature-frozen: its maintenance has stopped changing the
language, so most work will follow Unicon.  Both are handled the same way.

## 1. Ground rules

1. **Licensing.**  icnc is 0BSD, and its runtime is linked into every
   compiled program.  Never copy code or text from Unicon (GPL) or from any
   other GPL source, not even error messages or tables.  Icon 9.5's sources
   are public domain and may be ported.  Implement Unicon behavior from its
   documentation (the book "Programming with Unicon", the technical
   reports, the reference appendix) and from what the reference Unicon
   observably does, used as a black box.  Facts such as function names,
   parameter counts, feature names and constant values may be used.  Link
   only libraries whose licenses allow linking into programs under any
   license (and prefer loading optional ones with `dlopen` when first used,
   as libX11, libssl and libodbc are).
2. **Use the reference you mean.**  Verify against an Icon or Unicon built
   from the sources you are tracking, configured with `ICON_HOME` and
   `UNICON_HOME` (section 2), not whatever happens to be installed.  Build
   in a copy, so that the source repositories stay clean.
2a. **Always stay compatible with the dialect.**  Where there is any
   question, icnc does exactly what Arizona Icon 9.5 does under Icon
   semantics, and exactly what Unicon does under Unicon semantics, even
   where that looks like a quirk.  No extensions that change behavior.
   The exception is an obvious bug in a reference (including undefined or
   memory-unsafe behavior: reading past a structure, a crash): icnc does
   the evidently right thing instead, with a comment at the place, a note
   in the test, and an entry in section 6.
3. **Never edit generated files**: `runtime/builtins.def`,
   `runtime/builtins.inc`, `runtime/dialect.inc`, `runtime/version`,
   `runtime/version.h`, `runtime/errjump`, `runtime/errjump.h`,
   `runtime/threads`, `runtime/threads.h`, `runtime/icon-builtins`,
   `runtime/icon-builtins.inc`,
   `runtime/ids.h` and `compiler/version.icn` are rebuilt by the
   Makefiles.  Change their sources instead.  The version comes from git;
   to release one, tag the commit (`git tag -a v0.02`).
4. **Keep the bootstrap exact.**  `make` must still report that stages 1
   and 2 are identical and that the native compiler reproduces every typed
   runtime module.  It is the best check that the compiler is sound.
5. **Mark dialect differences.**  Every place where Icon 9.5 and Unicon
   behave differently tests `icn_compat` (runtime) or `opt_unicon`
   (compiler) and carries a `[dialect]` comment saying what differs.  Keep
   that true for anything you add: `grep -n '\[dialect\]' compiler/*.icn
   runtime/*` should find every such place.  Test the dialect by name, never by its
   number: `icn_compat = DIALECT_UNICON` or `icn_compat = DIALECT_ICON`.
6. **No bare numbers for things that have names.**
   * Numbers the compiler and the runtime share (dialects, keyword ids,
     the kinds of keyword variables) are defined once, in
     `compiler/ids.icn`.  The compiler and the typed runtime include it,
     and `runtime/Makefile` generates `runtime/ids.h` from it for C.  Add
     new shared numbers there, never as a second copy.
   * In typed Icon, write a character as `ord("c")` (`p[0] = ord("+")`,
     `c - ord("0")`): the typed compiler turns it into the number.
   * Other codes used within one module get `$define`d names there (as
     `ORD_INTEGER` and the other type-order codes in `rt_value.ticn`).

7. **Keep the style.**  C is formatted with clang-format, using the
   project's `.clang-format` (`clang-format -i runtime/*.[ch]`): 4-space
   indent, braces attached to control statements, a function's brace on
   its own line.  Icon and typed Icon use the same 4-space indent and brace
   style: `{` ends the line that opens the block, `}` lines up with that
   line, and `} else {` shares a line.  Typed Icon lives in `.ticn` files;
   ordinary Icon (the compiler, the probe, tests) in `.icn`.

## 2. Set up the references

Build the references outside icnc's repository, for example beside it
(`git clean -fdx` in icnc then leaves them alone):

```
work/
    icnc/        this repository
    icon/        Arizona Icon, built
    unicon/      Unicon, built
```

```
git clone <icon-repo> icon        # or a copy of a local checkout
cd icon && make X-Configure name=linux && make
git clone <unicon-repo> unicon
cd unicon && ./configure && make -j
```

Then in icnc's directory, copy `config.mk.example` to `config.mk` and set:

```
ICON_HOME = /path/to/work/icon
UNICON_HOME = /path/to/work/unicon
```

or give them on the `make` command line (`make verify
ICON_HOME=... UNICON_HOME=...`), which also reaches the builds icnc
starts itself.  Run the test runners through `make verify` rather than
by hand with these variables in the environment: `config.mk` takes
precedence over the environment.  An installed Icon or Unicon works too
(`UNICON_HOME = /usr`), but it has no test suites: set `ICON_TESTS` and
`UNICON_TESTS` to the `tests/general` of a source checkout.

To be certain nothing reaches other installed copies, put a directory of
stubs named `icont`, `iconx`, `icon`, `unicon` and `iconc` that print an
error and exit 127 at the front of `PATH`; the configured tools are put
ahead of it, so a stray use of an installed tool fails visibly.

## 3. The routine for a new release

1. Build the new Icon or Unicon (section 2) and point `config.mk` at it.
2. Rebuild icnc from scratch and read the probe's report:
   ```
   rm -rf bin runtime/dialect.inc && make
   ```
   The runtime build runs `runtime/probe/probe.icn` under the configured
   Unicon.  It prints the Unicon version, the settings it adopted (section
   4.3) and any of icnc's built-in functions that this Unicon no longer has.
3. Run everything:
   ```
   make verify
   ```
   Each runner names the tools it compared with on its first line.  Then
   run the GC stress variant, which finds missing roots in new code:
   ```
   ICNC_GCTHRESHOLD=20000 tests/run.sh coexpr.icn fixes.icn threads.icn scan.icn
   ICNC_STRCOMPACT=1 ICNC_GCTHRESHOLD=3000 tests/run.sh strmem.icn strings.icn scan.icn
   ```
4. For each failure, find the cause (section 5) and fix it at the place
   section 4 gives.  Rerun the single test while working:
   `tests/suite.sh NAME`, `tests/arizona.sh NAME`, `tests/run.sh NAME.icn`;
   `KEEP=1` keeps the outputs for `diff`.  A focused test whose first line
   is `# -U` uses Unicon syntax; `# -icon` makes `run.sh` check it with
   Icon 9.5 semantics against the configured Arizona Icon.
5. When everything passes except the known differences (section 6),
   update the results in `README.md` (section "Tests and verifying
   compatibility"), add a paragraph to `HISTORY.md`, and commit.

## 4. Where each kind of change goes

### 4.1 The front end and ucode

icnc reads the ucode that `icont -c` (or `unicon -c` for `-U`) writes:
Unicon's single `name.u`, or Icon 9.5's `name.u1` and `name.u2`, which
`join_ucode` in `compiler/icnc.icn` combines into Unicon's form.

* A **new or changed ucode instruction**: `parse_ucode` reads the file;
  `do_op` dispatches instructions; operators are listed in the `OPS` table
  near the top (name, operand count, may it fail, is it a generator).  An
  instruction icnc does not know stops the compilation with its name, so
  this kind of change is found at once.
* A **new kind of declaration record** (the part before the procedures):
  `parse_ucode`.  Unknown records there are ignored without a message (so
  that harmless ones such as `uid` and `impl` pass), so compare a new
  release's `.u` headers with the cases `parse_ucode` handles.
* New **syntax** usually needs nothing: the translator lowers it to
  existing instructions.  Look at its ucode (`icont -c` and read the `.u`)
  to see what it became.

### 4.2 Built-in functions

* The list of built-ins is generated from the sources: every `function
  .name` in `runtime/*.ticn` and every `FUNC(name)` in `runtime/*.c` becomes
  an entry of `builtins.def`.  To add one, write it in typed Icon in the
  module it belongs to (see `doc/typed-icon.md` for the language, and its
  differences from Icon: indexes count from 0, integers wrap, pointer
  arithmetic counts bytes), or in
  C if it is an interface to the operating system or a C library.
* **Parameter counts** (what `args()` and string invocation see):
  `runtime/arity.h` holds them, with `ICON_ARITY` entries where Icon 9.5
  differs.  Under `-unicon`, the counts the probe reads from the configured
  Unicon override them, so a changed count in Unicon is picked up by
  rebuilding.
* A built-in whose **behavior changed**: change it, and if Icon 9.5 keeps
  the old behavior, make it a `[dialect]` branch on `icn_compat`.
* A function the probe reports as **no longer built in**: keep it unless
  Icon 9.5 lacks it too and it conflicts with something.
* **Which built-ins a program sees follows its translator**, as each
  language's linker does: ucode from Arizona Icon (`name.u1`/`.u2`) sees
  only the functions Icon 9.5 has, ucode from Unicon all of icnc's.  The
  list of Icon's is made at build time by `runtime/probe/iconprobe.icn`
  run under the configured Arizona Icon (`runtime/icon-builtins`; without
  one, `runtime/probe/icon-builtins.default`).  The compiler binds names
  only to those (`read_icon_builtins`), and the runtime's lookup by name
  (`proc`, string invocation) hides the others (`PF_Icon`).  A new
  built-in that Icon 9.5 also has is found by the probe; regenerate the
  default list when adding one.

### 4.3 Behaviors that are settings (the probe)

Some differences between Unicon versions are a value, not new code.  Those
are measured at build time by `runtime/probe/probe.icn`, which writes
`runtime/dialect.inc`; with no Unicon configured, `runtime/probe/
dialect.default` is used.  The settings now are:

| Setting | Used in | Meaning |
|---|---|---|
| `dl_sort_numeric` | `anycmp`, `rt_value.ticn` | `sort` orders integers and reals together by value (Unicon 13.3) or every integer before every real |
| `dl_real_digits` | `rtos`, `rt_value.ticn` | significant digits of a real's image |
| `unicon_arities` | `rt_init_arity`, `rt_builtin.ticn` | parameter counts of the built-ins |
| `dl_pattern_base` | `newpat`, `rt_pattern.ticn` | the first pattern's serial number: 1 (Unicon 13.3) or 0 (13.2) |
| `dl_pipe_check` | `open`, `rt_io.ticn`; `rt_io_finish_open`, `rt_thread.ticn` | what `open()` of a pipe checks: 0 nothing; 1 the command's name and first byte, an empty pipe failing with 1050 (13.2); 2 the same, but 1053 when the command exited with 0 (13.3) |
| `dl_suffix_reals` | `parse_num_cstr`, `rt_value.ticn` | a magnitude suffix may follow a decimal fraction, giving a real (`"1.5k"` is 1536.0: 13.2) |
| `dl_suffix_large` | `parse_num_cstr`, `rt_value.ticn` | an integer with a suffix too large for a C integer is a large integer (13.3) or fails (13.2) |
| `dl_methodnames_inherited` | `class_methods`, `rt_reflect.ticn` | `methodnames()` lists inherited methods too, from the class's method table once its first object exists (Unicon since its `f431f388`), or only the class's own |

To turn a newly found difference into a setting: add a measurement to
`probe.icn` that prints a `data` declaration, add its default to
`dialect.default` (the behavior of the newest Unicon you know), declare it
`external` where it is used, and test it in the `[dialect]` branch.  Prefer
this to hard-coding whenever a difference is a number, a choice between
two known behaviors, or a table.

To find such differences, build a copy of icnc against an older Unicon
(`make UNICON_HOME=...` in a copy of the tree) and run the focused tests
against it: Unicon 13.2 needed the four settings after `unicon_arities`.
The ucode cannot tell the versions apart (its header is the same), so a
setting must be measured by running the configured Unicon, as the probe
does.

### 4.4 Keywords

* The compiler maps keyword names to ids in `KEYWORDS` (values) and
  `VAR_KEYWORDS` (assignable keywords, which are trapped variables) near
  the top of `compiler/icnc.icn`; generator keywords are in
  `GEN_KEYWORDS`.
* Their values come from `rt_keyword` in `runtime/rt_keyword.ticn`;
  assignable keywords are kinds of `Tvkywd` handled in `deref` and
  `assign` in `runtime/rt_value.ticn` (and named in `kwname`,
  `runtime/rt_main.ticn`).
* The error keywords differ by dialect.  Icon's `&errortext` is the
  message of `&errornumber`.  Unicon's is a stored string (`rt_errtext`,
  `runtime/rt_func.c`): a failed system call sets it with `&errno`
  through `rt_set_syserr` (as Unicon's `set_syserrortext`), so a new
  built-in that fails on a system error should call that; `open()`
  resets both, `read()` clears `&errornumber` and `&errno`
  (`tests/errortext.icn`, `tests/errortexticon.icn`).

### 4.5 Features and predefined symbols

`&features` (lists in `runtime/rt_keyword.ticn`) and the predefined
preprocessor symbols (`copy_source` in `compiler/icnc.icn`) describe what
icnc provides, one symbol per feature, using the names that Icon's
`src/h/features.h` and Unicon's `src/h/feature.h` pair.  When a release
adds a feature, add its symbol to the list `copy_source` clears; when icnc
gains a feature, add it to both lists.  Arizona Icon's `prepro` test checks
that the two agree.

### 4.6 Error messages

The table is `errtab` in `runtime/rt_main.ticn`: Icon 9.5's messages
verbatim, and icnc's own wording for Unicon's error numbers.  Do not copy
Unicon's wording; where a Unicon test compares `&errortext`, note it and
decide with the maintainer (one exception exists: error 120 under
`-unicon`).

### 4.7 Libraries

`link` is resolved by `translate_sources` and `library_layout` in
`compiler/icnc.icn`: a library's source is preferred and compiled with
icnc's own predefined symbols; its precompiled ucode is used only when no
source is found (or when it is Unicon syntax and the program is not
translated by `unicon`).  If a release moves its library directories or
adds include directories, extend `library_layout`.

The translator is given its include path as a single directory
(`include_dir`): the files of the source's directory, `$LPATH` and the
library include directories are linked into one directory in search
order, because some translators (Unicon 13.2's `icont`) read `LPATH` as
one directory rather than a list.  `real_source` maps the linked names
back to the real files, so that error messages and the bootstrap's
stage comparison see the same names.

### 4.8 Unicon's larger facilities

Each lives in its own file: `rt_posix.c` (POSIX, sockets),
`rt_reflect.ticn` (classes), `rt_pattern.ticn` (patterns), `rt_thread.ticn`
(threads and messages), `rt_load.ticn` (`load` and monitoring), `rt_msg.c`
(messaging files), `rt_odbc.c` (SQL), `rt_dbm.c` (DBM), `rt_window.c`
(graphics, shared with Icon).  Each has a test runner in `tests/` that
compares with the reference.  Read the module's header comment before
changing it: each says what it implements and how it differs.

### 4.9 Strings in the runtime

String bytes live in string memory (`runtime/rt_str.ticn`,
`doc/string-memory.md`), which compaction may move.  So in new runtime
code: allocate string bytes with `rt_str_alloc` (or `rt_strbuf`,
`rt_strdup`), keep strings as descriptors in anything that lives across a
safe point (frames, structures, generator state, registered roots), and
never store a raw pointer to a string's bytes there.  Raw pointers in
native locals are fine within one runtime call; across a call back into
Icon (`rt_callproc`) they are safe only because compaction is skipped
while one is active.  Test new string code with `ICNC_STRCOMPACT=1
ICNC_GCTHRESHOLD=3000`.

## 5. Finding the cause of a failure

| Symptom | Likely cause | Look at |
|---|---|---|
| icnc stops on an unknown instruction or record | ucode changed | 4.1 |
| `cannot find linked file` | library layout changed | 4.7 |
| a function is "undefined" or called with the wrong arguments | new or changed built-in | 4.2 |
| output differs in order, format or digits | a behavior that may be a setting | 4.3 |
| a keyword fails or has the wrong value | keywords | 4.4 |
| `prepro` or a test printing `&features` fails | features | 4.5 |
| `&errortext` differs | error messages | 4.6 |
| a crash or wrong value only under `ICNC_GCTHRESHOLD` | a value not visible to the collector in new runtime code | the GC rules at the top of `runtime/rt_gc.ticn` |
| a wrong string only under `ICNC_STRCOMPACT=1` | a raw pointer into string bytes kept where compaction cannot move it | the rule in section 4.9 |
| `threadio`, `threadmany`, `threadproc`, `threadnet`, `threadwrite`, `threadbang` (or `threadmsg`, `threadsql`) fail, saying "no" | the runtime was built with `THREADS=no` (no helper threads) | expected there; `doc/threads.md` |
| `SKIP name (icont)` in `tests/suite.sh` | the test is in Unicon syntax; the runner translates the suite with `icont` | not a failure |

To see a behavior, write a few lines that show it, run them under the
reference (`$UNICON_HOME/bin/unicon -s x.icn && ./x`) and under icnc
(`bin/icnc -U -unicon x.icn && ./x`), and compare.  Match the reference:
when it and the documentation disagree, or its behavior looks odd, do
what the reference does anyway (ground rule 2a), and say so in a comment.

## 6. Known, accepted differences

Do not try to fix these without the maintainer agreeing:

* `ilib` (both suites): prints a set with `simage`, whose order is Icon's
  internal hash order; icnc's tables hash differently, and the language
  leaves the order unspecified.
* `deeprec` (Unicon suite): expects the C stack to overflow, which a
  stackless implementation cannot do.
* Graphics: no gamma correction, GIF images only, no mutable colors, no 3D;
  the name `Font()` reports can differ in the point-size field.
* Threads are green threads; DBM files use LMDB; monitoring reports
  procedure events and exits only; no audio, OpenCL or `&pick`; integers
  stored in a real `array()` stay integers.

Obvious bugs in a reference that icnc deliberately does not reproduce
(ground rule 2a):

* Unicon: an object's integer subscripts out of range (`o[-4]` or `o[5]`
  for an object of three fields) read memory past the object, and
  assigning through one is error 302 or a crash; icnc fails, as for any
  record (`tests/objsubsc.icn`).

## 7. Before committing

* `make` reports both bootstrap checks;
* `make verify` passes except the known differences;
* the GC stress run passes;
* `README.md` results and `HISTORY.md` are updated;
* the commit message says which Icon or Unicon version it was checked
  against.
