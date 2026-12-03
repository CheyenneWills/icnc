# Typed Icon

Typed Icon is the language most of icnc's runtime is written in (the
`runtime/*.ticn` files).  It is Icon's syntax and control structures with
machine data and machine semantics, compiled by `icnc -sys`
(`compiler/sysgen.icn`) into C-callable LLVM functions.  The header of
`compiler/sysgen.icn` is the compact reference; this document explains the
language and, above all, **where it differs from Icon**, which is where
mistakes are made.

## 1. How it is compiled

A pre-pass in `icnc -sys` reads the `.ticn` file line by line, records
every typed declaration (records, procedure signatures, locals, externals,
data), and writes back ordinary Icon with the types removed.  That goes
through the Icon translator (`icont`) as usual, and `sysgen` combines the
resulting ucode with the recorded types to generate LLVM.  So the
procedure bodies are parsed by Icon itself, and the extensions never reach
the translator.  Consequences:

- **Each declaration must fit on one line**: the pre-pass does not join
  lines (a long `record` or `local` declaration stays on one line).
- **`$include` is resolved by the pre-pass**, relative to the including
  file's directory (`$include "rt_types.ticn"`, `$include
  "../compiler/ids.icn"`), so typed declarations in included files are
  seen.
- Names are Icon identifiers: **Icon's reserved words cannot be names**,
  not even record fields (`end`, `next`, `to`, `by`, `of`, `do`, `create`,
  `link`, `local`, `static`, ...: the runtime uses `nxt`, `chain`, `top`).
- `$define` works as in Icon, and its integer values may also appear in
  `data` items and array lengths.

## 2. Declarations

```
record .Name(field:type, ...)          a machine layout (a C struct)
procedure .name(p:type, ...) : type    a typed procedure (C-callable)
local x:type, y:type                   its locals: every one needs a type
global g:type, ...                     a module variable, zeroed
external f(type, ...) : type           a C function
external v : type                      a C global variable
signature .Fn(type, ...) : type        a function-pointer type
data d:type ... end                    an initialized variable (const: read-only)
inline name, ...                       procedures always inlined
private name, ...                      procedures local to the module
function .name                         a built-in function (res, nargs, argv, site)
```

The leading `.` marks a record or procedure as typed.  Types are `word`
and `uword` (64-bit), `int32`, `byte`, `double`, `*T` (a pointer), `[n]T`
(an array; `[]T` in `data` takes its length from the items), record names
and signature names.

## 3. Differences from Icon

### Values and arithmetic

| Icon | Typed Icon |
|---|---|
| integers are arbitrary-precision | integers are 64-bit and **wrap** on overflow; use `checked_add`, `checked_sub`, `checked_mul` to fail on overflow instead |
| comparisons are signed | comparisons are **unsigned when either operand is `uword`**, signed otherwise; `unsigned_lt` and friends force it |
| `/` and `%` by zero are error 201 | integer `/` and `%` by zero are **undefined** (the machine's trap): check first |
| integer and real mix by converting | an integer used where a `double` is expected is converted; a `double` stored into an integer variable is **truncated** |
| `int32` and `byte` don't exist | they **widen** when loaded and are **truncated** when stored |
| strings are values | a string literal is a **C string** (`*byte`, NUL-terminated, a private constant); there are no Icon strings, lists, tables or csets |
| `ord("c")` is a function call | `ord("c")` with a one-character literal is a **compile-time constant** (`p[0] = ord("+")`); there is no other use of `ord` |
| `&null` is a value | `&null` is the **null pointer** (or 0); `\p` and `/p` test a pointer against it; it is the only keyword allowed |

### Pointers, arrays and records

- **`p[i]` counts from 0**: it is element `i` of the array `p` points to,
  as in C.  This is not an Icon list subscript: there are no lists here,
  and `p[0]` is the first element, not a failure.  The same holds for
  fixed arrays in records and locals (`g.w[0]`, `buf[0]`).
- **`p + n` and `p - n` count bytes**, whatever `p` points to (the pointer
  keeps its type).  So `p + 1` is the next byte, `p[1]` the next element:
  to step through records, use `p[i]`, or `p + i * sizeof(R)`.
- **`p - q`** of two pointers is their distance in bytes (a `word`).
  Pointers compare as addresses.
- **`p.f`** is field `f` of the record `p` points to.  A field of record
  type (or of array type) **yields its address**, not a copy: `e :=
  f.cs[i]` makes `e` a pointer into the array.
- **Assigning a pointer to a record-typed variable or field copies the
  record** (`memcpy` of its size); assigning a pointer to a pointer
  variable copies the pointer.  Passing a record variable where a pointer
  is expected passes its address.
- `addr(v)` is the address of a variable or field; `sizeof(R)` the size of
  record `R` in bytes.  `stack_alloc(n)` is `n` bytes of native stack, gone
  when the procedure returns (call it once per procedure, not in a loop).

### Control

- **Failure works as in Icon** for control: a comparison that fails makes
  its expression fail, so `if`, `while`, `until`, `repeat`, `every`, `&`,
  `|`, `not`, `break` and `next` behave as expected, and comparisons
  produce their right operand.
- **`if` and `case` cannot be used as values** (`x := if c then a else b`
  is rejected): assign in each branch instead.
- **The only generator is `to`-`by`**, used directly in an `every` (or in
  alternation within one expression); a generator cannot be resumed
  across a loop.  There are no co-expressions, and no `suspend`.
- **A typed procedure always returns**: `fail`, or falling off the end,
  returns 0 (or null, or nothing for a void procedure).  Test with a
  return value, not with success.
- **No static variables**, and every local needs a type.
- String and structure operations (`||`, `*s`, `!`, subscripts of Icon
  values, `[...]`, scanning) are rejected at compile time.  Typed code
  never allocates except through the calls it makes (`rt_alloc_block`,
  `rt_str_alloc`, ...).

### Built-in functions (`function .name`)

A `function .name` is an Icon built-in function written in typed Icon.
Its body sees `res` (the result descriptor to fill), `nargs`, `argv` (the
arguments, dereferenced unless declared `raw`) and `site` (the call site,
for a generator's state), and returns `S_Ret`, `S_Fail`, `S_Susp`, or
`S_Block` (the thread waits).  Its parameter count is in
`runtime/arity.h`.

## 4. Intrinsics

Each is a machine instruction or two:

| Intrinsic | Meaning |
|---|---|
| `iand`, `ior`, `ixor`, `icom`, `ishift` | bit operations |
| `shift_left`, `shift_right` (logical), `shift_right_arith` | shifts |
| `checked_add/sub/mul(a, b)` | fail on signed overflow |
| `unsigned_add/sub/mul/div/rem(a, b)` | unsigned arithmetic |
| `unsigned_lt/le/gt/ge(a, b)` | unsigned comparisons (fail, or produce `b`) |
| `sizeof(R)`, `addr(v)`, `stack_alloc(n)` | sizes and addresses |
| `real_bits(r)`, `bits_real(w)` | reinterpret a double as a word and back |
| `popcount(w)` | the number of 1 bits |
| `ord("c")` | a character's code, at compile time |
| `atomic_or(p, v)`, `atomic_xchg(p, v)` | atomic update of the word at `p` |
| `float_round(r)` | `r` rounded to single precision |
| `tail_transfer(nf)` | in a step function: run frame `nf` (a tail call) |
| `sjlj_longjmp(buf)` | LLVM's longjmp (x86-64 only; the runtime uses `rt_error_jump`) |

## 5. Rules for runtime code

These are not language rules but the runtime's, and they matter as much:

- Anything that lives across a safe point must be reachable by the
  collector (the rules at the top of `runtime/rt_gc.ticn`).
- String bytes are allocated with `rt_str_alloc` (or `rt_strbuf`,
  `rt_strdup`), and kept only in descriptors across safe points: string
  compaction moves them (`MAINTAINING.md` section 4.9).
- Numbers shared with the compiler or C come from `compiler/ids.icn`;
  characters are written `ord("c")` (`MAINTAINING.md` rule 6).
- `make` checks that the native compiler compiles every typed module to
  exactly the same LLVM as the bootstrap compiler, so a change to
  `sysgen.icn` that alters code generation shows up there.
