# String memory: design plan

Status: stages 1 to 5 are implemented (`runtime/rt_str.ticn`, with the
hooks in `rt_gc.ticn` and `op_cat` in `rt_arith.ticn`).  Section 11 lists
what the implementation settled that this plan left open.

## 1. Why

Icon programs are string-heavy, and icnc keeps strings in the general
garbage-collected heap, with these weaknesses (`runtime/rt_arith.ticn`
`op_cat`, `runtime/rt_gc.ticn`):

- Only the most recent concatenation result can grow in place, so any
  concatenation in between breaks the chain: `s ||:= a || b` copies all of
  `s` every time, which is quadratic (200,000 iterations: 3.1 s, against
  4 ms for `s ||:= a`; Icon and Unicon are linear for both).
- Every concatenation result reserves 50% headroom, used or not.
- A descriptor keeps its whole containing buffer alive: a 3-byte substring
  pins a 10 MB parent.
- Growing a string past 32 KB allocates a new block and registers each of
  its 4 KB pages in the page map; old copies wait for the next collection.
- A collection forgets the append buffer, so the next append copies.
- No compaction: size-class rounding and fragmentation stay.

## 2. Goals and constraints

- Linear-time string building in the common patterns (`s ||:= x`,
  `s ||:= a || b`, `s := s || x`), as in Icon.
- Substrings keep only their own bytes alive.
- Portable C only: `malloc`, `aligned_alloc`, `realloc`, `free`; no OS
  calls.  An OS-specific fast path, if ever added, is optional and has
  this as its fallback.
- Non-string data stays in the general heap; only string bytes move to
  the new allocator.
- Observable: counters for every decision below, readable from a program.

## 3. Layout: three tiers

| Tier | Request size | Granule | Storage |
|---|---|---|---|
| small | up to 1 KB | 8 bytes | areas of 1 MB |
| medium | 1 KB to 256 KB | 64 bytes | areas of 4 MB |
| large | above 256 KB | none | one `malloc`'d block per string, grown with `realloc` |

The boundaries and area sizes are starting values, to be tuned with the
instrumentation (section 9).  A string is placed by the size of the
request; one that outgrows its tier while being appended to is copied to
the tier its new size needs, so a string being built moves at most twice.

The 256 one-character strings are static data (a table built at startup),
never allocated.

### An area (small and medium tiers)

```
+--------+-------------+----------------------------------------------+
| header | mark bitmap | string bytes ...                             |
+--------+-------------+----------------------------------------------+
```

- one bit per granule (small: 1/64 of the area, under 2%; medium: 1/512)
- the header: tier, size, the gap list (section 5), the bump pointer and
  limit of the current gap, and the area's counters
- areas are found from a byte address through a map keyed by the address
  divided by 1 MB (as the general heap's chunks are)

Strings are placed byte by byte (no rounding), so two strings can share a
granule; the granule only sets how precisely memory is marked and freed.

### The large tier

A block per string, with a header (capacity, bytes used, mark bit) and
headroom (half again the request), so a large string being built can grow
in place at its used end.  The blocks are kept in a table sorted by
address, searched to find the block holding a byte address.  They never
move.

## 4. The mark bitmap

Marking a string descriptor whose bytes are in a string area sets the bits
of the granules its bytes cover (whole words at a time), so only the bytes
a descriptor can reach stay alive; one in a large block marks the block.
At sweep, every unmarked granule is free: runs of them are the gaps, and
adjacent free space is a single run, so merging is automatic.  Strings
allocated since the last collection are not in the bitmap and need not
be: a collection decides from the marks alone.

A descriptor whose bytes are not in string memory (a literal in the
program, or a buffer from the general heap) is marked as before.

## 5. Gaps and where new strings go

Sweep builds each area's gap list from the mark bitmap: address and
length of every run of free granules, in address order (gaps of less than
two granules may be skipped).

Allocation is next-fit by bumping a pointer:

1. bump within the current gap of the tier's current area;
2. if it does not fit, take the next gap in that area big enough;
3. then the next area of the tier with such a gap;
4. then a new area (or a collection, section 8).

Gaps that were passed over are recovered at the next sweep.  Bumping
places consecutive results next to each other, which the adjacency rule
(section 6) depends on, and the free space after the latest string serves
as shared headroom, so results no longer reserve 50%.

## 6. Concatenation

`x || y`, after the empty-operand shortcuts:

1. **Adjacent operands.**  If `x` ends exactly where `y` begins and both
   are in the same area (or the same large block), the result is a
   descriptor spanning both: no copy.  (Within one area, so that marking
   the span marks both.)
2. **Append in place.**  If `x` ends exactly at its area's bump pointer
   (or at its large block's used end) and the room after it holds `y`, copy
   `y` there, move the pointer, and return `x` extended.  Nothing was
   allocated after `x`, so nothing else can be overwritten.  (Free
   granules after `x` are not enough: when `x` is a prefix of a longer
   string in the same granule, the bytes after `x` belong to that string.)
3. **Otherwise** allocate the length of the result at the bump pointer (in
   the tier that length needs) and copy both.

Because of 1 and the bump allocation, `s ||:= a || b` becomes: `a || b`
placed right after `s`, then `s || (a || b)` a span.  As in Icon, two
strings being built in turns in the same area are copied in turns.

## 7. Compaction

After a sweep, a tier's areas are compacted when fragmentation passes a
threshold: when the free space is mostly gaps smaller than a fraction of
the typical request, or when an allocation found no gap although the
free total would have held it.

- Live granule runs slide toward the start of their area (or into earlier
  areas of the tier); emptied areas are freed.
- Every string descriptor is then adjusted.  The collector is precise, so
  it knows every descriptor: during marking it records the locations of
  string descriptors that point into string areas, and the fixup pass
  rewrites them with a break table (old run address to new address),
  looked up by binary search.
- Large blocks never move.

**Prerequisite: an audit of raw pointers into string memory.**  Anything
that holds a byte pointer into a string outside a descriptor would go
stale.  To check before compaction is enabled: typed-runtime structures
holding `*byte` into strings (pattern matching state, scanning, I/O
buffers, `File` names), the C interfaces (messaging, ODBC, graphics,
POSIX), and values passed to C library calls.  Collections happen only at
safe points, so C code is never mid-use; only stored pointers matter.
Each such pointer becomes a descriptor or points to a copy outside the
string areas.

## 8. When to collect

- **Explicitly**: `collect(region, bytes)`, as defined by Icon.  Region 0
  all, 1 static, 2 string, 3 block.  `collect(2)` collects and considers
  compacting string memory; `collect(2, n)` ensures at least `n` bytes free
  afterwards.  (Today icnc ignores both arguments.)
- **The existing threshold**: bytes allocated since the last collection.
- **String pressure**: a new area would be needed while the tier's areas
  have a large share free in small gaps.
- **Compaction** has its own fragmentation threshold (section 7).

## 9. Instrumentation

**Standard keywords**, made exact for strings: `&collections`
(total, static, string, block), `&storage` (bytes in use per region),
`&regions` (region sizes; today a fixed 500000), `&allocated` (bytes
allocated per region).

**`icncstats()`**: an icnc-only built-in returning a table of named
counters; programs test the predefined symbol `_ICNC` (`$ifdef _ICNC`) to
stay portable to Icon and Unicon.  Counters, per tier where it applies:

- areas, bytes in use, bytes free, gaps, largest gap, fragmentation ratio
- string allocations and bytes; one-character strings served statically
- concatenations: adjacent spans, in-place appends, copies, bytes copied
- tier moves (strings copied to a larger tier)
- compactions, bytes moved, descriptors fixed up
- collections by cause (explicit, byte threshold, string pressure) and
  time spent collecting and compacting

`ICNC_GCSTATS=1` prints the string figures in its line per collection.

## 10. Stages

Each stage is verified on its own (`make verify`, the GC stress run, the
benchmarks, and tests of its own) before the next.

1. **Instrumentation of the current allocator**: `icncstats()`, `_ICNC`,
   exact string figures in the keywords, `collect`'s arguments.  Gives the
   "before" numbers.
2. **Allocation entry points**: one `rt_alloc_str` for string bytes; review
   the call sites that allocate atomic memory (83, in 22 files) and move
   the ones that hold strings to it.  No behavior change yet.
3. **String areas and gaps**: tiers, bitmaps, marking by range, sweep and
   gap lists, bump allocation, adjacency and in-place append; the
   one-character table.  Tests for prefixes, shared substrings, appends
   after collections, and the quadratic cases.
4. **Pointer audit** (section 7; done, section 12).
5. **Compaction**, with its threshold and `collect(2)` (done, section 12).
6. **Tuning**: tier boundaries, area sizes, thresholds, from the counters
   and benchmarks.

## 11. As implemented (stages 1 to 3)

- One mark bitmap per area; no allocation bitmap (sections 4 and 6).
- Strings are allocated byte by byte at the bump pointer; requests are not
  rounded to granules.  `rt_strbuf` (and so `rt_strdup`, `alcstr` and the
  C runtime's strings) allocates one byte more for a NUL, which C callers
  use at once; it is not kept alive by the descriptor.
- What allocates in string memory: concatenation, `rt_strbuf`, the
  buffers of `image` and the pattern formatter, `reads`, and the C line
  reader.  Other atomic data (large-integer limbs, external values, cset
  blocks, argument vectors) stays in the general heap, and its bytes now
  count as block allocation in `&allocated`.
- A descriptor whose bytes are not in string memory is marked through the
  general heap's page map as before (literals in the program, and any
  string still built in the general heap).
- Keywords: `&collections` counts collections by the region whose
  allocation made them due, or that `collect` named; `&storage` gives the
  string bytes in use; `&allocated` the string and block bytes allocated.
  `&regions` gives the real sizes under `-unicon`; under Icon semantics it
  gives Icon 9.5's configured region sizes (`STRSIZE`, `BLKSIZE`, default
  500000), which Arizona Icon's tests expect, since icnc's regions have no
  fixed size.
- `ICNC_GCSTATS=1` adds the live string bytes, the areas, their free space
  and gaps, and the large strings to its line per collection.

## 12. As implemented (stages 4 and 5)

**The audit.**  The collector reaches every descriptor through
`mark_desc(address)` with the descriptor's own place (roots, globals,
statics, frame slots, structure fields, pattern nodes, the descriptors C
code registers with `rt_pushroot` or a marker), so each can be rewritten.
Generators keep positions, not pointers, in their words.  The only raw
byte pointers held while Icon code can run are in runtime code suspended
by a call back into Icon (`rt_callproc`: the pattern matcher calling a
function holds the subject's bytes), so compaction is skipped while
`rt_ncallproc` is not zero; such a collection only sweeps.

**Compaction.**  A collection compacts when the sweep before found the
areas mostly free space in small gaps (a quarter or more of the area bytes
free, in gaps averaging under 512 bytes), when `collect()` or `collect(2)`
asks, or always with `ICNC_STRCOMPACT=1` (for testing).  Marking then
records the places of the string descriptors that point into areas; each
area's marked granules slide to its start (their old and new addresses
kept per run), the places are sorted and each moved once by its run's
offset, and each area's free space is a single gap.  Large blocks do not
move.  `icncstats()` counts compactions, bytes moved and descriptors
moved.

Tested by running the focused tests and `tests/strmem.icn` with
`ICNC_STRCOMPACT=1` (and a small `ICNC_GCTHRESHOLD`), and by icnc
compiling itself with compaction at every collection: the output is
identical.
