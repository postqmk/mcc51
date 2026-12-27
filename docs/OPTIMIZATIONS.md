# Optimizations

What mcc51 does to make a program small and fast, in the order it happens.
Most of it exists because the MCS-51 has one accumulator, no flags for
comparisons, a slow way into external RAM (XRAM) and very little fast RAM.

All of it happens in `mcc51 link`, on the whole program at once. `mcc51 -c`
only parses C, so it ignores `-O` options. There are no optimization levels.
Where flash and speed conflict, flash wins, except in code that runs often.

Each entry names a test that shows the effect, where there is one. What
generated code may rely on is in [ABI.md](ABI.md).

## Contents

- [Whole program](#whole-program)
  - [LLVM's passes](#llvms-passes)
  - [Unused code and data](#unused-code-and-data)
  - [Inlining](#inlining)
  - [Hot calls](#hot-calls)
  - [Jump threading and sinking](#jump-threading-and-sinking)
- [Pointers and memory accesses](#pointers-and-memory-accesses)
  - [Known address spaces](#known-address-spaces)
  - [Narrow pointer parameters](#narrow-pointer-parameters)
  - [Known targets of pointers](#known-targets-of-pointers)
  - [No null test for objects](#no-null-test-for-objects)
  - [Fixed addresses for locals](#fixed-addresses-for-locals)
  - [Narrow loads](#narrow-loads)
  - [Accesses to table fields](#accesses-to-table-fields)
- [Loops, copies and conditions](#loops-copies-and-conditions)
  - [Loops reduced to tests](#loops-reduced-to-tests)
  - [Copy loops](#copy-loops)
  - [Counted loops](#counted-loops)
  - [Array scans](#array-scans)
  - [Split conditions](#split-conditions)
- [Where data lives](#where-data-lives)
  - [Overlaid frames](#overlaid-frames)
  - [One copy for each interrupt](#one-copy-for-each-interrupt)
  - [Direct RAM for busy objects](#direct-ram-for-busy-objects)
  - [Flags in bit memory](#flags-in-bit-memory)
  - [Fallback to XRAM](#fallback-to-xram)
- [Instruction selection](#instruction-selection)
  - [Known and unused bytes](#known-and-unused-bytes)
  - [Comparisons](#comparisons)
  - [Multiplication](#multiplication)
  - [Division](#division)
  - [Shifts](#shifts)
  - [Array indexes](#array-indexes)
  - [Switches](#switches)
  - [Direct bit operations](#direct-bit-operations)
- [Registers and calls](#registers-and-calls)
  - [Merged copies](#merged-copies)
  - [Register assignment](#register-assignment)
  - [Registers kept across calls](#registers-kept-across-calls)
  - [Results left in A](#results-left-in-a)
  - [Tail calls](#tail-calls)
  - [Minimal interrupt saves](#minimal-interrupt-saves)
- [Peephole optimizations](#peephole-optimizations)
  - [Redundant moves](#redundant-moves)
  - [Increment and decrement](#increment-and-decrement)
  - [Compare and branch](#compare-and-branch)
  - [Data pointer](#data-pointer)
- [Code layout](#code-layout)
  - [Branches](#branches)
  - [Shared endings](#shared-endings)
  - [Shared fragments](#shared-fragments)
  - [Short calls and jumps](#short-calls-and-jumps)
  - [Startup and vectors](#startup-and-vectors)
- [SH68F90 extensions](#sh68f90-extensions)
  - [Second data pointer](#second-data-pointer)
  - [Paged peripheral stores](#paged-peripheral-stores)
- [How often code runs](#how-often-code-runs)
- [See the effect](#see-the-effect)

## Whole program

### LLVM's passes

LLVM cleans up the linked program first: constant propagation, common
subexpressions, dead code and stores, loop-invariant code motion, unused
arguments and results, and merging of equal constants. `kDefaultPipeline`
and `kFinalPipeline` in `src/Program.cpp` list the passes. The pipeline
avoids general loop unrolling and vectorization because they trade
flash for speed.

After inlining and loop cleanup, another round of constant propagation
across calls can find arguments that always have the same high bytes.
For example, the 64-bit division in `tests/exec/frames-xram.c` fits in
direct RAM when the divisor always fits in one byte. The pass runs with
function specialization disabled to avoid duplicating callees.

### Unused code and data

Everything that `main`, an interrupt handler or inline assembly does not
reach is removed, across all source files. Runtime functions are linked only
when the program needs them (`tests/link/runtime.c`).

### Inlining

A function is inlined when that removes its body, so mostly when it has one
caller. Copies in several places cost more flash than the calls they save.
Tiny functions are copied, and slightly larger ones if they are declared
`inline`. The keyword does not get others copied
(`tests/link/inline-keyword.c`); `always_inline` does. LLVM prices an
operation the same for any width. mcc51 adds the other bytes, and the
instructions of a wide multiplication or division, so a function that
only looks tiny stays one function (`tests/link/inline-width.c`).
`--inline-function` inlines a function everywhere, for hot paths in source
that cannot be changed (`tests/link/inline-function.c`). `--keep-function`
and `--inline-threshold` adjust the rest.

### Hot calls

With a [profile](PROFILE.md), a call that runs often enough gets its own
copy of a small function. The other calls keep using the original. The more
often a call runs per pass of main's event loop, the larger the function may
be, at the same prices as above. mcc51 takes the best trade first. Counts
move along with the copied calls, so a function that only its copies made
busy does not grow as well.

Functions that a handler uses, too, are left alone, and so are `cold` and
`noinline` ones. On two RK87 firmware images this makes 16% and 17% more
scan passes per second than `--no-inline-hot`, for 340 and 315 bytes
(`tests/exec/hot-calls.test`). Without a profile it does nothing: estimates
make too much code look hot.

### Jump threading and sinking

After all inlining, a test whose result is known on the way in is skipped,
and work that only one path needs moves to that path
(`tests/exec/thread-sink.c`).

## Pointers and memory accesses

A generic pointer can refer to CODE or XRAM, so each access through one is a
runtime call that finds out which. These passes make that rare.

### Known address spaces

Every object has a fixed space: CODE if it is constant, XRAM otherwise. That
knowledge follows pointers through the program, and accesses then use `movc`
or `movx` directly (`tests/exec/pointers.c`). This includes volatile
accesses, which LLVM's own pass skips (`tests/exec/pointers-known.c`).

### Narrow pointer parameters

A static function whose callers all pass pointers to one space takes a
pointer to that space instead. The same goes for results, and for chains of
functions (`tests/exec/narrow.c`, `tests/exec/narrow-chain.c`).

### Known targets of pointers

mcc51 follows the address of every object and function through variables,
arrays, parameters, results and constant tables. A call through a pointer
that can only hold one function becomes a direct call, which can then be
inlined and gets everything else that direct calls do.

A driver often is a constant struct of function pointers, and a program has
only a few of them. If every read of such structs can give at most two values
(or two functions and null), the reads disappear: which struct the pointer
refers to decides. A field that is null in all of them removes the code that
tests it. Nothing reads the structs any more, so they are left out, and their
pointers hold small numbers instead of addresses (`tests/exec/known-pointers.c`).

An address that becomes an integer, is copied byte by byte, or reaches
assembly, volatile memory or anything else mcc51 does not follow, is unknown,
and the calls stay as they are (`tests/exec/known-pointers-odd.c`). On four
RK87 firmware images all 25 to 29 calls through host drivers become direct.
That saves 322 to 504 bytes and makes 2.1% to 3.1% more scan passes per
second.

### No null test for objects

Converting a pointer to a generic one has to keep null as null. The address
of an object is never null, so it is converted without a test
(`tests/exec/pointers-known.c`).

### Fixed addresses for locals

A local whose address is taken gets a fixed XRAM address if only `main` or
only one handler runs its function. Its address is then a constant, and
functions that receive it can use plain XRAM accesses
(`tests/exec/fixed-frames.c`).

### Narrow loads

A 16- or 32-bit load reads only the bytes that are used, such as the one that
holds a tested bitfield (`tests/exec/narrow-loads.c`).

### Accesses to table fields

In `table[i].field`, the offset of the field is added to the address of the
table at link time instead of at run time.

## Loops, copies and conditions

### Loops reduced to tests

After constants have propagated across calls, a search can be left with
only a test and a choice between the initial and subsequent values.
For a single block of PHIs and boolean logic, LLVM can separate the
first pass and follow the now predictable branches. A one-element
search then takes a single comparison. A loop with a load, store,
call or inline assembly never qualifies (`tests/exec/peel-control.c`).

### Copy loops

Loops that copy or fill more than 8 elements, and `memcpy` and `memset` with
a constant length above 8, become a compact counted loop
(`tests/exec/copy-loops.c`). Shorter copies are unrolled
(`tests/exec/copy-short.c`). See also [Second data
pointer](#second-data-pointer).

### Counted loops

A loop with a known number of rounds tests its exit at the end, which saves a
jump in every round. A counter that steps by one is compared for equality,
with a single `cjne` (`tests/exec/counted-loops.c`).

### Array scans

For an inner loop with a known trip count of at least eight and two or more
indexed XRAM byte loads, LLVM can move a loop-invariant choice outside the
loop. It can then make separate loops for the two paths. The selector can
keep a pointer in DPTR on a path that no longer contains a call.

When a byte index starts at zero and steps by one for 5 to 255 iterations,
DPTR can walk an XRAM array. Each iteration reads one byte at the top and
can write it back conditionally before `inc dptr`. Early exits still work.
If only the addresses need the index, a downward counter and `djnz`
replace the increment and comparison. Calls and unrelated memory accesses
keep the ordinary indexed code. The [second data pointer](#second-data-pointer)
lets the same loop walk two arrays (`tests/exec/stream-loop.c`).

### Split conditions

`if (a && b)` tests one term after the other and stops at the first that
decides. LLVM would compute both and combine them, which is cheap on a
processor with flags but not here (`tests/exec/split-conditions.c`).

## Where data lives

### Overlaid frames

Locals have fixed addresses instead of stack slots. Functions that are never
active at the same time share those addresses, in both internal RAM and XRAM.
`main` and each handler have frames of their own.

### One copy for each interrupt

A function used by both `main` and a handler is compiled once for each,
because its locals have fixed addresses. If the copy needs no locals in
memory, it is dropped again and both use the original
(`tests/link/isr-share.c`).

### Direct RAM for busy objects

Global variables are in XRAM by default. The internal RAM that frames and the
stack leave free goes to objects that are only accessed directly. The first
8 bytes go to those used most often at run time. The rest favor objects
with the most accesses in the code per byte of storage. With a profile,
each byte access per event-loop pass counts as four accesses in the
code after dividing out the [profile weight](PROFILE.md). That gives
frequently used objects too wide for the first 8 bytes another chance
(`tests/exec/promote.c`, `tests/exec/promote-frequent.c`,
`tests/exec/profile.test`, `--no-promote-data`).

### Flags in bit memory

A byte that starts at 0 and only ever holds 0 or 1 becomes a single bit,
which is set, cleared and tested in one instruction
(`tests/exec/flags.c`). There are 128 bits. If a program has more flags, the
most used ones get them (`tests/exec/bits-full.c`).

### Fallback to XRAM

If the frames do not fit in internal RAM, the functions with the largest
frames keep values in XRAM instead. This costs speed, but the program links.
Programs that fit are not affected (`tests/exec/frames-xram.c`).

## Instruction selection

### Known and unused bytes

A byte whose value is known, such as the upper half of a widened number, is a
constant and needs no register (`tests/exec/knownbytes.c`). Shifts leave out
bytes that nobody reads.

A pointer selection can skip the index arithmetic and address-space
conversion on the unused arm. Only single-use address calculations
from the same block move behind the test. Loads stay in place
(`tests/exec/select-address.c`).

### Comparisons

- A branch tests the compared bytes directly, without a 0 or 1 in between.
- An ordered comparison with a constant adds the constant's complement and
  tests the carry, which can skip low bytes (`tests/exec/cmp-const.c`).
- Starting a subtraction with `setb c` tests `x <= y` instead of `x < y`.
  This saves complementing the carry for inclusive results and lets a
  branch compare in reverse order when the second byte is already in A
  (`tests/exec/cmp-borrow.c`).
- `x < 0` and its relatives look at the top byte only
  (`tests/exec/sign-test.c`).
- A `bool` that is only tested is not masked first
  (`tests/exec/bool-test.c`).

### Multiplication

- A 16-bit product leaves out partial products that are known to be zero
  (`tests/exec/mul16.c`).
- A 32-bit product by a constant becomes shifts and additions if that takes
  at most four steps, and a runtime call otherwise
  (`tests/exec/mul-const.c`).
- A 64-bit product is built from 32-bit ones, fewer if the factors are known
  to be small.

### Division

A division or remainder whose operands fit in 8 bits is one `div ab`, also
for signed operands and for the `char` values that C widens to `int`
(`tests/exec/div8.c`).

### Shifts

A constant shift moves whole bytes first. For the remaining bits, the
compiler picks the shorter of two ways: shift bit by bit through the carry,
or rotate each byte and merge neighbours with a mask
(`tests/exec/shift-const.c`).

When a program builds a mask `1u << n` with a variable count in five or
more places, it shares a 24-byte table in CODE. The low and high bytes
of a 16-bit mask use the same eight powers of two, with eight zeros on
either side. Each byte needed takes one `movc` instead of a shift loop
(`tests/exec/mask-table.c`).

### Array indexes

- An index is added to the address of an object in DPTR, right at the access
  (`tests/exec/index.c`).
- A byte of a constant table is read with `movc a,@a+dptr` and the index in
  A, if the index or the size of the table fits in a byte
  (`tests/exec/table-index.c`).
- For a byte index into rows of 2 to 255 bytes, `movc` adds the low byte
  of the scaled index to the field address. Only the high byte needs
  adding to DPH. When the product fits in a byte, even that step goes
  away (`tests/exec/table-stride.c`).
- The high address byte is a constant for an XRAM array that lies within one
  256-byte page (`tests/exec/page-array.c`).
- An index is scaled by doubling or with `mul ab`. For a byte index,
  the address calculation can use both halves of the product directly
  from A and B (`tests/exec/index-scale.c`).

### Switches

Cases that share their upper bytes compare those once. The low byte is then
either tested case by case with a running difference, or used in a jump
table, whichever is estimated to be smaller (`tests/exec/switch.c`,
`tests/exec/jumptable.c`). An entry takes one byte, the distance from the
table to the case, which the final `jmp @a+dptr` adds. A case out of reach
goes through a jump behind the entries (`tests/exec/jumptable-far.c`). If
too many are, the table holds long jumps or addresses
(`tests/exec/far-table.c`). So it does next to inline assembly, whose size is
unknown, unless `sjmp` instructions reach every case.

A switch that only selects constants needs no jumps. LLVM turns it into a
table of values, a small bit mask or a linear function of the index
(`tests/exec/switch-values.c`).

### Direct bit operations

`P1 |= 4` on a special function register or a `__data` byte is one `orl`. The
same goes for AND and XOR. Besides being shorter, an interrupt cannot come
between the read and the write (`tests/exec/direct-rmw.c`).

## Registers and calls

### Merged copies

A value and its copy share one register or byte of RAM where they can, so
that a loop counter is not copied back in every round. If the frames then do
not fit in internal RAM, this is turned off (`tests/exec/merge-copies.c`,
`tests/link/merge-frames.c`).

### Register assignment

The compiler tries assigning registers to the busiest values first, then
tries giving priority to values copied to or from argument and result
registers. It compares the bytes after the peephole passes, before branch
relaxation. The second choice must fit in the same frame or a smaller one.
On equal size, changing fewer registers wins (`tests/exec/acc-reuse.c`).

### Registers kept across calls

A private function taking just one byte can take it in A. A caller
that has just loaded it with `movx` or computed it in A can call
immediately. A callee that tests it can branch immediately too.
Taking the address or naming the function from assembly keeps the
R7 convention (`tests/exec/acc-arg.c`).

Functions are compiled before their callers. A caller therefore knows which
registers a call really changes and keeps values in the others
(`tests/exec/call-masks.c`). It can also skip preparing an argument
register whose incoming value the callee never reads. The analysis
follows branches and calls, including a byte passed straight back as
part of the result. Unused bytes of a volatile argument are still read
(`tests/exec/call-inputs.c`).

### Results left in A

A result comes back in R7, but most are computed in A, and most callers go on
with them in A. If A equals a result register at every return of a
function, its callers use A and need no move. Then a function that is only
called directly does not set the result registers that no caller reads, so
`mov r7,a` goes on both sides, and so does the work for an unused high byte
(`tests/exec/acc-result.c`).

### Tail calls

A call followed by a return becomes a jump, which saves the `ret` and two
bytes of stack (`tests/exec/tailcall.c`). A jump to a `ret` becomes a `ret`.

### Minimal interrupt saves

A handler saves only the registers that it and its callees change. One that
changes nothing is a single `reti` (`tests/exec/isr-saves.c`).

## Peephole optimizations

These rewrite short instruction sequences once registers are assigned.
`--no-peephole` turns them off, together with [Tail calls](#tail-calls),
[Branches](#branches), [Shared endings](#shared-endings) and [Shared
fragments](#shared-fragments).

### Redundant moves

- A move is dropped if its destination already holds the value. That includes
  `clr a` when A is already 0 (`tests/exec/zero-acc.c`).
- When A is free, copies to registers or frame slots share a single load
  of the same immediate. This saves flash from two copies of zero or
  three of another byte (`tests/exec/immediates.c`).
- A move to a register that is not read again is dropped. Two moves through
  such a register become one. When the destination is A, carry setup
  and independent register or frame copies may separate the moves.
  For example, a remainder can go straight from B to A before a right
  shift (`tests/exec/acc-load.c`).
- Addition and bitwise AND, OR and XOR can swap operands to keep using
  the value in A. For example, a table read followed by a mask becomes
  `movc a,@a+dptr` and `anl a,mask` (`tests/exec/commute.c`).
- Arithmetic on discarded bytes goes away if neither A nor the carry it
  produces is needed. A low byte that only contributes a carry to the high
  byte still gets computed (`tests/exec/acc-live.c`).
- A register or frame slot can take its value from A when A already
  holds the immediate or compiler-owned byte to copy. For example,
  `mov r7,#0x35` becomes `mov r7,a` after writing 0x35 through DPTR
  (`tests/exec/acc-copy.c`).
- A bit copied through carry can stay there. Opposite rotates cancel,
  or become `cpl c` if the bit was inverted. A mask is redundant when
  extracting a bit from carry into a cleared A or when only bit zero
  goes back to carry (`tests/exec/carry-bit.c`).
- With A known to be zero, `rlc a` replaces `addc a,#0`. Both put the
  incoming carry in bit zero and clear the outgoing carry
  (`tests/exec/acc-live.c`, `tests/exec/immediates.c`).
- `mov a,X; addc a,#0` becomes `clr a; addc a,X`, one byte shorter
  (`tests/exec/commute.c`, `tests/exec/carry-first.c`).
- `mov r5,0x07; mov a,r7` becomes `mov a,r7; mov r5,a`, one byte shorter
  (`tests/exec/acc-reuse.c`, `tests/exec/copy-acc.c`).
- `add a,acc` becomes the shorter `add a,rN` if a register holds the same
  value (`tests/exec/acc-reuse.c`).

### Increment and decrement

- Adding or subtracting 1 in place becomes `inc` or `dec`
  (`tests/exec/incdec.c`).
- 16-bit values step in place as well, or with `inc dptr`
  (`tests/exec/incdec16.c`).
- Adding 1 or 255 to A becomes `inc a` or `dec a` if the carry is dead.
  The low byte of a wider sum keeps `add` when the high byte needs its
  carry (`tests/exec/acc-live.c`, `tests/exec/immediates.c`).
- Decrement and branch becomes `djnz`.

### Compare and branch

- A test of one bit becomes `jb` or `jnb` (`tests/exec/bit-jumps.c`).
- `cjne` compares a register in place instead of loading it into A first.
- When one of the bytes being compared is already in A, `cjne` can compare
  them in the opposite order if both A and the carry are dead afterwards
  (`tests/exec/acc-live.c`).
- The result of comparing a byte with a constant is made with `cjne` where
  that is shorter (`tests/exec/cmp-cjne.c`).

### Data pointer

- Two moves that load the halves of DPTR become one `mov dptr,#`
  (`tests/exec/dptr-pair.c`).
- A load of the address that DPTR already holds is dropped, also if it comes
  from the same registers as before (`tests/exec/pointer-reload.c`). A load
  of the next address becomes `inc dptr`.

## Code layout

### Branches

- A branch to a jump goes straight to where the jump leads
  (`tests/exec/thread-jumps.c`).
- A branch around a jump becomes the opposite branch
  (`tests/exec/invert-branches.c`). For a byte comparison with a register
  or frame slot, `xrl` followed by `jz` can replace `cjne` and the jump
  when neither path needs A or carry (`tests/exec/stream-loop.c`).
- Conditional branches too far from their target can share a nearby jump
  to it. A distant bit test uses the opposite test to skip the jump
  (`tests/exec/shared-jump.c`).

### Shared endings

Paths of one function that end in the same instructions share one copy of
them, except in loops and other code that runs often
(`tests/exec/shared-tails.c`).

### Shared fragments

Instructions that several functions repeat are moved to one place and called,
or jumped to at the end of a function (`tests/exec/outline.c`,
`tests/exec/outline-tail.c`). Each call takes time, so code that runs often
has to save more bytes to qualify (`tests/exec/outline-hot.c`). Interrupt
handlers and explicit accesses to device registers stay in place
(`tests/exec/outline-excluded.c`). `--no-outline` turns this off.

When every site can share a return or final call, one function can
fall through into the shared tail at no extra cost.
That makes it worthwhile to share even a five-byte store followed by a
return between two cold functions (`tests/exec/outline-fallthrough.c`).
A tail jump or a call that becomes a jump at the end of a fragment
adds only the time of a jump.

On SH68F90 a shared fragment can also contain a complete paged copy loop.
Callers set up DPTR independently. The fragment saves XPAGE, walks the
two pointers, and restores XPAGE. The allocated instructions must match
and no other branch may enter the loop or its restore
(`tests/exec/xpage-share.c`).

Several callers of one function can share argument setup even on a hot
path. The compiler compares the final instructions backwards from each
call and tail jump. It places the sequence saving the most bytes just
before the callee, with labels where more callers join it. For instance,
one caller can pass a fixed object's address implicitly, another can
supply DPTR, and both can share the loads of a 32-bit argument. A
third caller can still pass a literal in registers. Each path takes a
single call or jump (`tests/exec/call-entry.c`).

### Short calls and jumps

`acall` and `ajmp` are a byte shorter than `lcall` and `ljmp`, but reach only
the same 2 KiB page. From the first link, mcc51 estimates where the calls
and jumps will land after shortening. It first tries moving whole
code-only assembly files (`tests/exec/page-layout.c`). It then tries
exchanging individual functions, even across files that also contain
data. Each function moves with its shared entry points and trailing
fragments. The search counts short transfers across the whole program
because swapping functions of different sizes shifts the code in between.

The linker lays out code areas in the order declared in the startup
module. A new area starts wherever the chosen order goes backwards
through the input files. Functions stay in their original assembly
listings and data keeps the order chosen before selection. Files with
inline assembly stay in one piece. Assembly that names `CSEG` or sets
an area disables function exchanges. A hand-written `acall` or `ajmp`
disables both kinds of reordering.

The estimate only guides placement. Each subsequent link checks which
sites actually reach, restoring long forms until the result is stable
(`tests/exec/paged.c`, `--no-paged-jumps`). On SH68F90 the final MOVX
check walks functions in flash address order and rechecks short transfers
after inserting filler (`tests/exec/page-groups.c`).

### Startup and vectors

The startup code clears and copies just the XRAM the program uses
(`tests/exec/startup.test`), and jumps to a `main` that never returns
(`tests/exec/main-returns.c`). Constants of up to 7 bytes fill the space
between interrupt vectors (`tests/exec/vector-gaps.c`).

## SH68F90 extensions

These need `-mcpu=sh68f90`. [CPU profiles](ABI.md#cpu-profiles) describes
what interrupt handlers and assembly have to respect.

Before instruction selection, mcc51 tries swapping the link order of
files with XRAM data. It favors arrangements where more indexed accesses
stay within a 256-byte page, without adding padding. It moves initialized
data and the corresponding startup bytes together
(`tests/exec/xpage-layout.c`, `-mno-xpage`).

### Second data pointer

Copy loops keep the source in DPTR and the destination in DPTR1, instead of
reloading one pointer twice per byte. This pays from 6 bytes on
(`tests/exec/dual-dptr.c`). The startup code copies the same way.
When either XRAM slice fits in a single
page, R0 can walk that slice using XPAGE and DPTR walks the other.
This avoids switching pointers inside the loop, even if the containing
object spans pages (`tests/exec/xpage-copy.c`).

In [array scans](#array-scans) with two XRAM byte loads, DPTR1 reads the
first byte and advances immediately. DPTR reads the second and stays on
that byte for any write back. This preserves the order of volatile
accesses even across a page boundary.

When the compiler can place the first array entirely within one 256-byte
page, it can instead read it with `movx a,@r0` and increment R0. This
saves two pointer switches per iteration. The loop borrows XPAGE and
restores it on every exit, including an early mismatch
(`tests/exec/xpage-scan.c`, `-mno-xpage`). If two inputs share a page,
R0 and R1 can walk them together. DPTR then handles a third array, even
when the loop only writes some of its elements (`tests/exec/xpage-three.c`).

### Paged peripheral stores

A run of four or more volatile bytes to consecutive peripheral registers uses
`movx @Ri`, with the page in XPAGE, while DPTR walks the source
(`tests/exec/xpage.c`, `-mno-xpage`).

## How often code runs

[Hot calls](#hot-calls), [Direct RAM for busy
objects](#direct-ram-for-busy-objects) and [Shared
fragments](#shared-fragments) depend on how often code runs. mcc51 estimates
that from loops, branches and calls. `__builtin_expect` and the attributes
`hot` and `cold` correct the estimate, and `no_outline` keeps a function's
code in place (`tests/exec/outline-hints.c`).

Counts from a simulator can replace the estimate. See
[PROFILE.md](PROFILE.md).

## See the effect

- `mcc51 link -v` lists the hot calls that were inlined, the objects moved to
  direct RAM and the shared fragments with the bytes they save.
- `--emit-ir FILE` writes the program as LLVM IR after the IR passes.
- The options named above turn single optimizations off for comparison.
