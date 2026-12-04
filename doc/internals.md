# icnc internals

This document describes how icnc works inside: how programs are compiled,
how values and memory are laid out, how procedures, generators and
co-expressions run, and how the runtime manages memory.  It is for people
changing icnc; `README.md` says how to use it and `MAINTAINING.md` how to
keep it current with Icon and Unicon.  Names in `code` are the ones in the
sources, so they can be searched for.

## 1. The pipeline

```
prog.icn --icont -c / unicon -c--> prog.u --icnc--> prog.ll
prog.ll + runtime/librt.bc --clang -flto--> prog
```

1. **Translation.**  icnc copies each source into a temporary directory
   (adding its predefined symbols: `_ICNC`, and the feature symbols that
   match `&features`) and runs the Icon or Unicon translator on it to
   produce *ucode*, the text form of Icon's virtual-machine code.  icnc
   never parses Icon itself.  Arizona Icon writes `name.u1` and `name.u2`;
   `join_ucode` joins them into Unicon's single `name.u`.  `link` is
   resolved by icnc (`translate_sources`): a library's source is
   preferred, so that it is compiled with icnc's predefined symbols.
2. **Code generation.**  `compiler/icnc.icn` reads the ucode
   (`parse_ucode`), models the translator's operand stack at compile time,
   and writes LLVM IR, one function per Icon procedure (section 4).
3. **Linking.**  clang compiles the IR together with the runtime's LLVM
   bitcode, with link-time optimization, so runtime helpers can be inlined
   into compiled procedures.

The runtime (`runtime/`) is mostly *typed Icon* (`.ticn`), compiled by
`icnc -sys` (`compiler/sysgen.icn`), plus C for the interfaces to the
operating system and C libraries.  Typed Icon is ordinary Icon control
structure with machine types and semantics; its declarations are removed
by a pre-pass before `icont` sees the source, and `sysgen` combines them
with the resulting ucode.  `doc/typed-icon.md` describes it, and how it
differs from Icon (its `p[i]` counts from 0, integers wrap, ...).

## 2. Values: descriptors

Every Icon value is a 16-byte descriptor (`Desc`): a word of type
information `dw` and a word of value `v`.

```
 dw (64 bits)                                      v (64 bits)
+--+--+--+--+--------------------------+--------+  +----------------------+
|N |V |T |P |        (unused)          | type   |  | value or pointer     |
+--+--+--+--+--------------------------+--------+  +----------------------+
 63 62 61 60                              7..0

 N  F_Nqual     not a string (clear: dw is a string's length)
 V  F_Var       a variable (a reference to a value)
 T  F_Typecode  the low byte is a type code (T_List, T_Record, ...)
 P  F_Ptr       v points into the garbage-collected heap
```

| Value | `dw` | `v` |
|---|---|---|
| string | its length (N clear) | pointer to its first byte |
| `&null` | `D_Null` | 0 |
| integer | `D_Integer` | the 64-bit value |
| real | `D_Real` | the double itself (reals are not boxed) |
| large integer | `D_Lrgint` (P) | a `Bigint` (GMP) |
| cset, list, set, table, record, procedure, file, co-expression ... | type code, P | the block |
| variable | `D_Var` | the `Desc` it refers to |
| trapped variable | V, T, P and `T_Tvsubs` / `T_Tvtbl` / `T_Tvkywd` | a block describing the substring, table element or keyword |

Strings carry no header and are not NUL-terminated: a substring is just
another descriptor pointing into the same bytes.  The constants are in
`runtime/rt_types.ticn` (for typed Icon), `runtime/rt.h` (for C) and at the
top of `compiler/icnc.icn` (as the compiler writes them).

Blocks start with a *title* word whose low byte is the type code.  The
main ones (`rt_types.ticn`):

| Block | Layout |
|---|---|
| `List` | size and the first and last element blocks; each `Lelem` is a circular buffer of descriptors (`first`, `nused`, `nslots`), linked both ways |
| `Table` (also sets) | buckets of `Telem` chains, each with its key's hash cached; a default value |
| `Record` | its `RecType` (field names, constructor) and the fields |
| `Proc` | kind (Icon procedure, built-in function, record constructor), parameter and local counts, frame size, control-stack size, and the compiled step function or built-in's C function |
| `CoExpr` | the frame it is paused in, a pristine copy of its first frame (for refresh), its activators, and the thread and message-queue fields Unicon's threads use |
| `Gen` | the state of a suspended built-in generator: a resume function, four descriptors and four words |

## 3. Procedure activations: frames

icnc is *stackless*.  Every activation of an Icon procedure is a `Frame`
allocated from the heap, and the native stack never grows with Icon
calls: recursion depth is limited only by memory, and generators and
co-expressions cost no stack copying.

```
+----------------------------+  Frame header (FRAME_SLOTS = 80 bytes)
| code      the step function|
| rp        resume point     |
| sig       how control came |  S_Ret, S_Fail, S_Susp (from a callee)
| caller    calling frame    |
| proc      its Proc         |
| retdest   result slot      |  in the caller's frame
| cs        control stack    |  (points past the slots)
| efp gfp csp cscap          |  control-stack indexes
| line  scan_saved  nslots   |
| level                      |
+----------------------------+
| slots[0 .. nslots-1]       |  descriptors: parameters, locals, then
|                            |  temporaries the compiler assigned
+----------------------------+
| control stack entries      |  CsEntry, 24 bytes each
+----------------------------+
```

`rt_newframe` builds a frame from the `Proc`.  The compiler gives every
value that must outlive the expression producing it a slot of its own
(the ucode operand stack is modelled at compile time), so nothing is
copied when a generator suspends: values below a suspended generator are
never overwritten.

**The control stack** (`CsEntry`) mirrors the interpreter's expression
frames and generator frames but holds only control information: a kind
(`CS_Mark`, `CS_Gen`, `CS_Bscan`, `CS_Escan`), the resume point to go to,
and the saved `efp` (latest mark) and `gfp` (latest generator).  Failure
(`rt_efail`) resumes the latest generator, or leaves the latest expression
frame and fails to its label.

## 4. Compiled code: step functions and transfers

Each Icon procedure becomes

```llvm
define void @P.name(ptr %f)          ; %f: the frame
```

which begins with a switch on the frame's resume point `rp`.  The
function runs until control must leave the frame (a call, return,
suspension, failure, or co-expression switch).  Then a runtime helper
returns the frame to run next, and the compiled code ends with

```llvm
musttail call void %next.code(ptr %next)
ret void
```

a guaranteed tail call, so control passes from frame to frame without
the native stack growing.  The whole program is one native call
(`main` in `rt_main.ticn`) that returns when control reaches the top
frame.

**Calls.**  The caller stores its resume point in `rp`, and
`rt_invoke` (or the inline fast path below) makes the callee's frame,
whose `caller` is the calling frame and `retdest` the caller's result
slot.  By convention the *call-site slot* follows the result slot; it
holds the callee's frame (`D_Frame`) or a built-in generator's state
(`D_Gen`) so the call can be resumed.

**Return, failure, suspension** (`rt_pret`, `rt_pfail`, `rt_psusp`) store
the result through `retdest`, set the caller's `sig` and transfer to the
caller.  A frame that returned or failed is dead: the caller's site slot
is cleared and the frame goes back on its size class's free list
(`rt_free_frame`), so the next call reuses it while it is still in cache
(`ICNC_NORECYCLE=1` turns this off).  A suspended frame stays in the site
slot; resuming it (`rt_resume`) re-links it to the caller and jumps to its
saved resume point.

**Built-in functions** are C-callable functions
`f_name(res, nargs, argv, site)` (written as `function .name` in typed
Icon or `FUNC(name)` in C) that return `S_Ret`, `S_Fail` or `S_Susp`; a
generator leaves a `Gen` in the site slot, whose resume function produces
the next result.  They run on the native stack and never transfer
control, except the few that block a thread (`S_Block`).  One generator
can return `S_Block` too: `!f`, when a helper reads the file's next line;
compiled code handles it at each `!x` site (`generator_tail`).

**Fast paths.**  The compiler emits inline code for the common cases and
calls the runtime otherwise, testing the descriptors' type words, in the
manner of SPITBOL: integer and real arithmetic and comparison, assignment
to plain variables, `to-by`, list and string subscripts, string
comparison, record fields (with an inline cache per site), table
subscripts, the scanning functions (`tab`, `move`, `upto`, `many`, `any`,
`match`, guarded by a check that the global still holds the built-in),
and direct calls (`direct_call`: inline frame set-up when the global holds
an Icon procedure of the right arity and tracing is off).

**Errors.**  `rt_error` reports a run-time error and stops, or, when
`&error` is non-zero, converts it to failure: each step function of a
program that uses `&error` sets a jump point on entry, and `rt_error`
jumps back to it.  The jump is LLVM's built-in setjmp/longjmp on x86-64
and the C library's `_setjmp`/`_longjmp` elsewhere (`ERRJUMP`,
`runtime/Makefile`).

## 5. Co-expressions and threads

A co-expression is a `CoExpr` holding the frame it is paused in.  `create`
(`rt_create`) clones the creating frame, so the co-expression has its own
copy of the procedure's locals, and keeps a pristine copy for `^`
(refresh).  Activation (`rt_coact`) records the activator, stores the
current frame in the current co-expression, and transfers to the target's
paused frame (`switch_to`): a co-expression switch is a pointer swap.

Unicon's threads are green threads built on co-expressions
(`rt_thread.ticn`): they run concurrently, not in parallel.  Every 10 ms
of processor time a timer sets `rt_preempt` and `rt_gc_pending`, so the
next *safe point* (`rt_safepoint`, section 7) runs, and the running
thread yields to the next ready one.  Blocking operations (`wait`, message
receives on an empty queue, mutexes) park the thread.  Loops get safe
points only in programs that start threads.  No thread switch happens
while runtime code is suspended on the native stack (`rt_ncallproc`, see
below).

**Helper threads** (`runtime/rt_helper.c`, `doc/threads.md`): with
`THREADS=yes`, a green thread's blocking system calls (reads and writes
of pipes, sockets and terminals, process waits, network set-up,
messaging and SQL) are performed by operating-system threads while the
green thread waits (`W_Io`); helpers work only on C data, and the main
thread turns their results into Icon values at a safe point.  A pool
runs the calls that block; one poll helper waits on every pipe and
socket at once; a timer thread asks for the time slice.

**Calling Icon from the runtime** (`rt_callproc`, used by pattern matching
and signal handlers) runs a nested transfer loop on the native stack,
below the runtime code that called it, and counts itself in
`rt_ncallproc` while it runs.

## 6. Programs and loading

Each compiled program has its own tables: globals (`GlobalEntry`: name
and variable), statics, its dialect, whether it uses `&error`, and its
`main`.  The running program's are described by a `Prog`; `load()`
(`rt_load.ticn`) opens a program compiled with `icnc -shared` as a shared
library, gives it its own `Prog`, and switching into one of its
co-expressions makes it the running program (`rt_setprog`).  Execution
monitoring (`EvGet`) reports events as co-expression switches.

## 7. Memory management

All Icon data lives in a garbage-collected heap (`runtime/rt_gc.ticn`)
except string bytes, which have their own storage (section 8).

**The heap.**

| Objects | Where |
|---|---|
| up to 32 KB | size-class chunks of 1 MB, aligned to 1 MB (40 classes: 16 to 128 bytes in 16-byte steps, then four per doubling) |
| larger | `aligned_alloc`ed objects, each 4 KB page registered in a page map |

A page map (`PMap`, an open-addressing hash) finds the chunk or object
holding any address, so pointers into the middle of objects (variables
pointing into frames, lists and records) resolve to their object.  Every
object records its *kind*, which says how to scan it: `GK_Block` (a block
with a title), `GK_Descs` (descriptor arrays), `GK_Ptrs`, `GK_ActRecs`,
`GK_Frame`, or `GK_Atomic` (no pointers).  Allocation never collects.

**Collection** is precise, non-moving mark and sweep:

- It happens only at *safe points* in compiled code: procedure entry and
  the dispatch block reached on every resumption and backtrack.  There
  no runtime function is active and no Icon value is held only in a
  register, so the roots are exactly the current frame (and everything
  reachable from it: callers, suspended callees, generator states,
  co-expressions), every program's globals, statics and keywords, a few
  runtime globals, the roots C code registers (`rt_pushroot`) and the
  modules' markers.
- An allocation that passes the threshold only sets `rt_gc_pending`; the
  next safe point collects.  The threshold is the larger of 8 MB and the
  data live after the last collection (`ICNC_GCTHRESHOLD` fixes it, for
  testing).
- Marking uses an explicit mark stack.  Sweeping returns dead objects to
  their size class's free list and frees dead large objects.

The rules for runtime code are at the top of `rt_gc.ticn`: everything
that lives across a safe point must be reachable from a root, and new
kinds of block must be taught to `scan_block`.

## 8. String memory

String bytes live apart from the heap (`runtime/rt_str.ticn`; the design
and its reasons are in `doc/string-memory.md`):

| Requests | Storage |
|---|---|
| up to 1 KB | 1 MB areas, 8-byte granules |
| up to 256 KB | 4 MB areas, 64-byte granules |
| larger | a `malloc`ed block each, with room to grow |

```
area:  +--------+-------------+-------------------------------------+
       | header | mark bitmap | string bytes (gaps, bump pointer)   |
       +--------+-------------+-------------------------------------+
```

- Strings are placed byte by byte at a bump pointer that moves through
  the area's free gaps.
- Marking a string descriptor sets the bitmap bits of the granules its
  bytes cover, so a substring keeps only its own bytes alive.  At sweep
  the unmarked granules are free, and their runs are the next gaps.
- Concatenation (`op_cat`) joins adjacent operands in the same area
  without copying, grows a string that ends exactly at its area's bump
  pointer in place, and otherwise copies once.
- When the areas are fragmented (or `collect()` asks), a collection
  compacts them: live granules slide to the start of their area and every
  string descriptor is moved with them.  The collector is precise, so it
  knows them all; compaction is skipped while runtime code is suspended
  on the native stack, the only place a raw byte pointer can be held.
- `icncstats()` (programs can test `$ifdef _ICNC`) and `ICNC_GCSTATS=1`
  report the figures.

## 9. Where to read further

| Topic | Source |
|---|---|
| ucode reading, code generation, fast paths | `compiler/icnc.icn` |
| typed Icon | `compiler/sysgen.icn` (header) |
| numbers shared by compiler and runtime | `compiler/ids.icn` |
| frames, calls, generators, co-expressions | `runtime/rt_proc.ticn` |
| the collector | `runtime/rt_gc.ticn` |
| strings | `runtime/rt_str.ticn`, `doc/string-memory.md` |
| threads | `runtime/rt_thread.ticn` |
| loading and monitoring | `runtime/rt_load.ticn` |
| startup, errors, tracing, signals | `runtime/rt_main.ticn` |
| layouts shared with C | `runtime/rt_types.ticn`, `runtime/rt.h` |
| how it came to be | `HISTORY.md` |
