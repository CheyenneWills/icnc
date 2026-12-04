# What is unusual about icnc

icnc is a native compiler for Icon and Unicon (`README.md`).  This page
collects what sets it apart: first from the other implementations of
Icon, then from compilers in general.  Where an idea has relatives
elsewhere, they are named; the claim is the combination, and its use for
a goal-directed language.  `doc/internals.md` explains how each part
works.

The other Icon implementations referred to: Arizona Icon's interpreter
(`iconx`) and optimizing compiler (`iconc`, also in Unicon), Unicon, Jcon
(Icon on the Java virtual machine) and gcon (a translator and virtual
machine in Go and C).

## Compared with other Icon implementations

### A stackless implementation

Every procedure activation is a frame in the heap, and control passes
from frame to frame by guaranteed tail calls; the native stack never
grows with Icon calls.

- **Recursion is limited only by memory.**  Programs that overflow the
  interpreter's stack (error 301) or crash it run to completion: in
  Rosetta Code's tasks, Ackermann, Hofstadter Q, Ludic numbers and Knuth's
  man-or-boy test.
- **Co-expressions and generators need no stacks of their own.**  A
  co-expression switch is a pointer swap, with no stack copying and no
  assembly context switch (Arizona Icon and Unicon give each
  co-expression a C stack; `iconc`'s compiled C has the same issue).
- **The garbage collector is precise without effort**: collections
  happen only at safe points, where every live value is in a frame.

### One back end for two languages

icnc has no parser.  It reads the virtual-machine code (*ucode*) that
Arizona Icon's or Unicon's own translator writes, so it accepts exactly
the language the installed translator accepts.

- **Icon 9.5 and Unicon semantics** from one compiler, selected by
  `-unicon` where they differ, with every difference marked in the source
  (`[dialect]`).
- **The built-in functions follow the translator**, as each language's
  linker does: a program Arizona Icon translated sees only Icon 9.5's
  functions, one Unicon translated sees Unicon's.
- **It adapts to the installed versions at build time**: small probe
  programs run under the configured Unicon and Icon and record what they
  provide (parameter counts, sort order, real-number digits, the list of
  built-ins).

### Native code, optimized together with its runtime

The runtime is LLVM bitcode, linked into each program with link-time
optimization, so runtime helpers are inlined into compiled Icon code; the
common cases (integer arithmetic, subscripts, field access with a per-site
cache, the scanning functions, calls of known procedures) are decided
inline by testing type words, in the manner of SPITBOL.  Programs run
about 2–4 times as fast as the interpreter and somewhat faster than
`iconc`, and can target any processor LLVM supports.

### A runtime written in Icon

Most of the runtime (the collector, frames and calls, tables, lists,
strings, most built-in functions) is written in *typed Icon*: Icon with
machine data (pointers, fixed-size integers, record layouts) and machine
semantics, compiled by icnc itself (`doc/typed-icon.md`).  The other
implementations' runtimes are C, Java or Go.  Only the interfaces to the
operating system and C libraries are C.

### Strings with byte-precise memory

Strings have their own storage (`doc/string-memory.md`): marking a string
keeps only its own bytes alive, so a short substring does not keep its
whole parent; adjacent strings are joined without copying; a string grows
in place when nothing follows it; and fragmented string memory is
compacted.  Building a string by repeated concatenation, including
patterns such as `s ||:= a || b` that are quadratic elsewhere, is linear.

### Threads in two layers

Unicon's threads are green threads, so every built-in operation is atomic
without locks; blocking system calls (reads, writes, processes, the
network, messaging, SQL) are handed to operating-system helper threads
(`doc/threads.md`), so a thread that waits does not stop the others.

### Separately compiled programs, loaded natively

`load()` loads programs compiled with `icnc -shared` as shared libraries,
each with its own globals and keywords, with Unicon's execution
monitoring (`EvGet`) between them.

### No obligations

icnc is under the 0BSD license and links no GPL code, so compiled
programs carry no license obligations from it.

## Compared with compilers in general

### Goal-directed evaluation compiled to step functions

Each Icon procedure becomes one LLVM function that switches on a resume
point and ends every transfer of control with a guaranteed tail call
(`musttail`) to the next frame's code.  Goal-directed evaluation (marks,
backtracking, generators) compiles to branches and a small per-frame
control stack, and the ucode operand stack is modelled at compile time, so
values below a suspended generator never need copying.  The approach is
related to continuation-passing compilers such as Chicken Scheme's (where
the stack is also not used for returns), and to state-machine compilation
of generators and coroutines in other languages; applied to a whole
goal-directed language, with backtracking into suspended generators of
arbitrary depth, it is unusual.

### A runtime in a typed dialect of the source language

Writing a runtime in a restricted, typed form of the language it
supports has relatives: PyPy's RPython and Squeak Smalltalk's Slang.
Here the typed dialect is written so that the language's own, unmodified
translator parses it: a pre-pass removes the type declarations, the
translator produces ordinary ucode, and the compiler combines the two.
The compiler that compiles user programs also compiles its runtime.

### A self-checking bootstrap

Every build bootstraps the compiler (the interpreter runs the compiler's
Icon source to compile it natively, and the native compiler compiles it
again) and requires the two generated programs to be identical, then
requires the native compiler to compile every typed runtime module to
exactly the same code as the bootstrap compiler did.  A code-generation
error in either the compiler or the runtime's compiler tends to show up
as a difference at once.

### Precision from the execution model

Because collections happen only at the safe points of a stackless
program, the collector finds every root exactly, with no scanning of
native stacks and no conservative guesses.  That precision is what makes
moving string memory possible: compaction rewrites every descriptor that
points to a moved string.

### Tested against the languages' own behavior

icnc is checked against the reference implementations rather than
against a specification alone: the Arizona Icon and Unicon test suites,
focused tests compared with Unicon's live output, and Rosetta Code's
solutions compared program by program with the reference Icon or Unicon.
