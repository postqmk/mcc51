# mcc51 ABI

mcc51 owns its ABI. It does not need to match SDCC's, and it will change
whenever a measurement says it should. Code outside mcc51 depends only on
what this file states. That means inline assembly, the lab harness and any
hand-written assembly. Tests that pin a rule are named next to it.

It is a contract wherever the compiler cannot see both sides: calls through
pointers, inline assembly and the functions it names, naked functions and
interrupt handlers. Between C functions that call each other directly it is
only the default. There mcc51 leaves out or changes whatever it can prove that
no caller depends on.

## Types and layout

Clang 23 with `-triple avr` defines the C types (see `tests/frontend/types.c`):

- char is unsigned 8-bit. short and int are 16-bit, long is 32-bit and long long is 64-bit.
- Pointers, size_t and ptrdiff_t are 16-bit. Floating point is rejected.
- A constant shift by the width of the type or more is an error
  (`tests/frontend/shift-count.c`). With a 16-bit int, `x << 16` is
  undefined; write `(unsigned long)x << 16`. `-Wno-error=shift-count-overflow`
  makes it a warning again. A count that is too large only at run time stays
  undefined.
- Every type has alignment 1, so structs never pad. Enums take one byte when they fit.
- Bitfields use Clang's LSB-first packing and may straddle bytes
  (`tests/frontend/bitfields.c`).
- A `bool` takes one byte that holds 0 or 1. Other values are undefined, as
  in Clang: code that only tests a bool reads any nonzero byte as true
  (`tests/exec/bool-test.c`).
- Multi-byte values are little-endian in memory and in registers. Byte 0 is
  the least significant byte.

## Address spaces

| Qualifier | LLVM AS | Storage | Pointer |
| --- | ---: | --- | --- |
| (none) | 0 | XRAM, or CODE for const objects | 16-bit generic |
| functions | 1 | CODE | 16-bit code address |
| `__xdata` | 20 | XRAM | 16-bit |
| `__code` | 21 | CODE | 16-bit |
| `__idata` | 22 | IRAM, indirect | 16-bit, high byte unused |
| `__data` | 23 | IRAM below 0x80, direct | 16-bit, high byte unused |
| `__sfr` | 24 | SFR, needs `__at` | none |
| `__sbit`, `__bit` | 25 | bit space, needs `__at` | none |
| `__pdata` | 26 | rejected | none |

A generic pointer is a 16-bit value `g`:

- `g == 0` is null.
- `0x0001 ≤ g ≤ 0xBFFF` is CODE address `g`.
- `0xC001 ≤ g ≤ 0xFEFF` is XRAM address `g − 0xC000`.

Bits and SFRs have no pointers. When the optimizer merges accesses to
several of them into one through a choice of addresses, the backend
switches to one direct access per candidate (`tests/exec/bit-select.c`).

An XDATA pointer becomes generic by adding 0xC0 to its high byte. A generic
pointer becomes XDATA by adding 0x40. XDATA above 0x3EFF and CODE above
0xC000 have no generic value. The link rejects a conversion of such an
address, and of a computed address that it cannot bound
(`tests/link/pointer-range.c`). It assumes that arithmetic on an object's
address stays inside the object, and it does not check generic to XDATA
conversions. In a static initializer, do arithmetic before converting a
numeric `__xdata` address: Clang drops the address space otherwise
(`tests/exec/pointerinit-arith.c`, an expected failure). Loads and stores through a generic pointer call
`__mcc51_gget` or `__mcc51_gput`, unless the compiler can tell which
object the pointer refers to.

## Memory map

- IRAM 0x00–0x07 holds register bank 0. Banks 1–3 are reserved only when a
  `__using` handler, or naked code such as `sh68f90_delay_iterations`,
  selects them.
- The bit area 0x20–0x2F is reserved byte by byte for absolute `__bit`
  objects. `__data` objects come next, first fit, followed by the static
  frames, `__idata` objects and the stack. A link fails if the worst-case
  stack depth does not fit below 0x100.
- An ordinary (XRAM) object can move to direct RAM if every access is a
  load or store at a constant offset, so that it never escapes. A
  boolean with a zero initializer, or any byte that starts at 0 and only
  ever holds 0 or 1, goes to a free bit in 0x20–0x2F instead
  (`tests/exec/flags.c`). If there are more than fit, those with most
  accesses do (`tests/exec/bits-full.c`).
  Up to 8 bytes go to the objects accessed most often as the program runs,
  estimated from loops and calls (`tests/exec/promote-frequent.c`). The
  linker then tries layouts in order of accesses per byte in the code and
  keeps the largest set for which frames and the worst-case stack still fit
  (`tests/exec/promote.c`, `--no-promote-data`). Volatile objects qualify:
  the access stays a single instruction.
- XRAM starts at 0x0001. Address 0x0000 stays unused so that a null
  `__xdata` pointer never aliases an object. The areas are XSEG (zeroed),
  XISEG (initialized from XINIT) and XOVL (frame overlay). A link fails if
  an `__at` object overlaps them (`tests/link/xram-overlap.c`). Generated
  code relies on the addresses in XSEG and XISEG, so inline assembly may not
  add to either; the link fails if it does (`tests/link/asm-xseg.c`).
  Under `-mcpu=sh68f90` the link may exchange whole files in these areas
  (`tests/exec/xpage-layout.c`). Objects of one file stay in order.
- CODE is `HOME` (vectors, small constants between them, and startup) at 0,
  then `CSEG`, `CONST` and `XINIT`. The application may use up to 0xC000
  bytes. The link may change the order of files that hold only code, so
  assembly must not rely on which file follows another. Files
  with data, inline assembly or naked functions stay in order among
  themselves. An `acall` or `ajmp` in assembly turns reordering off
  (`tests/exec/page-layout.c`).

## Calling convention

- Arguments are split into bytes in order, each value low byte first. The
  bytes go to R7, R6, …, R0. Bytes beyond the eighth go to the callee's
  overflow block `__oa<name>` in IRAM, where byte 8 sits at offset 0.
- Direct calls may omit setup of individual R0–R7 bytes that the actual
  callee never reads before overwriting or returning. Other bytes keep
  their positions. Indirect calls still prepare all argument registers.
- With peepholes enabled, an internal function taking a single byte may
  receive it in A. All uses must be direct C calls. Functions named by
  assembly, interrupt handlers, naked functions and functions cloned for
  interrupts keep their usual convention (`tests/exec/acc-arg.c`).
- Results of up to 8 bytes come back the same way, starting at R7. A 16-bit
  result is R7 (low) and R6 (high). Larger aggregates are returned through
  a hidden first pointer argument, as Clang's AVR lowering decides.
- With peepholes enabled, an internal function whose uses are all direct C
  calls sets only the result registers that some caller reads. A caller may
  take a result byte from A when A equals its register at every return
  (`tests/exec/acc-result.c`). Functions named by assembly, interrupt
  handlers, naked functions and functions cloned for interrupts set all of
  them.
- All of R0–R7, A, B, PSW flags and DPTR belong to the caller. Callees
  save nothing.
- Naked functions take at most four argument bytes, in DPL, DPH, B and A,
  and return nothing. Their bodies must be inline assembly.
- Indirect calls go through `__mcc51_icall`, which jumps through DPTR with
  `jmp @a+dptr`. The target is a 16-bit code address.
- A call whose callee's return is also the caller's return becomes a
  jump (`tests/exec/tailcall.c`). A return address on the stack therefore
  does not always name the function that made the call.
- Calls and jumps use `acall` and `ajmp` where the linked layout keeps the
  target in the 2 KiB page of the next instruction, so a return address is
  2 or 3 bytes past its call (`tests/exec/paged.c`). Tools that find a
  call in a listing must read its size. A site on the last two bytes of a
  page stays long: sdld checks the page of the instruction itself there
  and misses the error (`tests/exec/page-edge.test`). Inline assembly has
  to avoid that case itself.
- Instructions that several functions repeat are emitted once, as a
  fragment `__mcc51_of<N>`, and called (`tests/exec/outline.c`,
  `--no-outline`). Where the function returns next, it jumps to the
  fragment or runs into it (`tests/exec/outline-tail.c`). A fragment is no function: it uses the registers and
  frame of the code that calls it, and a return address on the stack may
  point into one. The worst-case stack counts them; if it would no longer
  fit, code stays in place (`tests/exec/outline-stack.test`). Handlers and
  everything they call, critical and naked functions, inline assembly and
  explicit accesses to SFRs other than ACC, B and DPTR stay in place
  (`tests/exec/outline-excluded.c`). A compiler-generated paged copy
  can form a fragment with its own XPAGE save and restore and private
  loop label (`tests/exec/xpage-share.c`). Code that runs often stays in place
  unless sharing it saves much (`tests/exec/outline-hot.c`).
  `__builtin_expect` and `__builtin_expect_with_probability` say how often
  a branch goes which way. Code of a function with `__attribute__((cold))`
  counts as never run, with `hot` as run on every pass of main's loop, and
  with `no_outline` it is never moved, also where the function is inlined
  (`tests/exec/outline-hints.c`). Counts from a simulator can replace the
  estimate ([PROFILE.md](PROFILE.md)).
- Direct calls and tail jumps may target a private label such as
  `_f$args11` just before `_f`. These labels finish preparing the argument
  registers and fall through to the normal entry. They add no return
  address and use the caller's register and frame assignments. The usual
  symbol and function pointer always enter after this code. These labels
  follow the same exclusions as shared fragments and are disabled by
  `--no-outline` (`tests/exec/call-entry.c`).
- Dense switches jump through a table in CODE that follows the dispatch
  code (`tests/exec/jumptable.c`). Its entries are all of one kind:
  distances of one byte from the table, `sjmp`, `ljmp` or addresses,
  depending on how far the cases are and how many there are
  (`tests/exec/jumptable-far.c`, `tests/exec/far-table.c`).
- A call through a pointer that can only hold one function is a direct call. A
  constant struct that the program only reads through pointers may be left
  out, if comparing those pointers is enough. They then hold 0xFF01 to 0xFFFF
  instead of its address, where no object can be. Structs that assembly names
  stay (`tests/exec/known-pointers.c`).
- Static functions may take narrowed pointers: a generic pointer
  parameter or result whose every value comes from one space is passed in
  that space's representation (`tests/exec/narrow.c`).
- There are no reentrant functions, so recursion is rejected, with the
  cycle in the message (`tests/link/recursion.c`). The check runs on the
  graph that frame overlay and the stack bound use. In that graph a call
  through a pointer loaded from a constant table, also through an integer
  cast as C51 programs write it, reaches the functions in that table
  (`tests/exec/table-dispatch.c`). Any other call through a pointer reaches
  every function of the same type whose address is taken. A program can be
  rejected for a cycle it never runs. Giving the two functions different
  types resolves it.
- Inline assembly counts as calling every C function it names, and as taking its
  address too unless the name is the target of a call or a branch,
  so a C pointer may reach the function too (`tests/exec/asm-address.c`).
  A function's own name counts as a call to itself, except as the target
  of a jump. Calling through a pointer of the wrong function type is
  undefined in C, and mcc51 does not detect it.
- Locals live in static frames. Byte values live in R0–R7 or in IRAM slots,
  and allocas live in XRAM. Frames overlay along the call graph. An alloca of
  a function that only one context runs becomes an XDATA object at a fixed
  place in that frame (`function.local` in the map), so callees that get its
  address can use plain XDATA accesses (`tests/exec/fixed-frames.c`). Main and
  each interrupt handler are separate contexts and never overlay each other.
  If the IRAM slots of all contexts do not fit below 0x80, the function with
  the largest frame on the deepest calls of a context keeps its values that
  live across blocks in allocas instead, and so its XRAM frame. That repeats,
  one function at a time, until the frames fit or none is left; the error then
  names what moved and the calls that fill each context
  (`tests/exec/frames-xram.c`, `tests/link/frames.c`, `--demote-all` for
  tests). Programs whose frames fit are unaffected. After allocation the
  compiler recomputes liveness and stops with an internal error if an
  instruction overwrites another live value
  (`tests/exec/regalloc-fault.test`).
- A function reachable from main and from a handler is cloned per context
  (`name.isrN`). A clone without frame storage, in a bank-0 handler, is
  replaced by the original (`tests/link/isr-share.c`).

## Volatile accesses

A volatile object or SFR assigned to itself is read and written, also when
that is one `mov dir,dir` (`tests/exec/volatile.c`). C does not say whether
`P1++` reads the port pins or the latch. mcc51 emits `inc P1`, which reads
the latch, like every read-modify-write instruction of the chip. `P1 = P1`
is a `mov` and reads the pins.

A byte AND, OR or XOR of a direct byte (an SFR or a `__data` object)
stored back to it, as in `USBIF1 &= ~SETUP` or `P1 |= 4`, is one `anl`,
`orl` or `xrl` on that byte when nothing between the read and the write
touches memory. It is still one read and one write, and on P0 to P3 it
reads the latch. An interrupt or the hardware cannot come between the
read and the write: a flag that the hardware sets between a separate read
and the write of 0 that clears another flag would be lost
(`tests/exec/direct-rmw.c`). XDATA objects and objects wider than a
byte keep a separate read and write.

## Integer operations

The backend expands the LLVM intrinsics for minima, maxima, absolute
value, saturation, overflow checks, three-way comparison, rotates, bit
counts, bit and byte reversal (`tests/exec/intrinsics.c`,
`tests/exec/onebit.c`). Checked multiplication works up to 65 bits, which
covers every mix of the C integer types; the hand-written test
`(x * y) / y != x` becomes one too. From 33 bits on the runtime helper
`__mcc51_mulfull64` gives the exact product of the magnitudes as two
64-bit halves, and the checks are comparisons. At 65 bits the magnitudes
must fit 64 bits, which they do when the operands come from 64-bit types,
and anything else is reported (`tests/exec/overflow-wide.c`,
`tests/generated/checked.py`). Multiplication of 64-bit integers becomes
32-bit multiplications, fewer when known bits show narrower factors.
A program that builds one-bit masks with a variable count in many places
looks them up in a shared CODE table, `__mcc51_masks`
(`tests/exec/mask-table.c`).
Division and remainder call runtime helpers, as at 16 and 32 bits.
When known bits show that both operands of a division or remainder fit
in 8 bits, at any width, it is one `DIV AB` instead. Unsigned operands
are divided directly, signed ones as magnitudes of at most 128, and the
sign is put back afterwards. This covers the `char` operands C promotes
to `int` (`tests/exec/div8.c`). Floating point is not supported and is reported.

LLVM also forms integers that are not whole bytes, such as i9 for an
overflow check that mixes `int8_t` and `uint8_t`. They are widened to whole
bytes before selection, with unspecified bits above their width. Whatever
depends on those bits clears or sign-fills them first
(`src/CodeGen/Widths.cpp`, `tests/generated/widths.py`).

## Compiler-owned SFRs

Generated code keeps values in ACC, B and DPTR across instructions,
selects register banks through PSW and owns the stack. C code may not
access SP (reading is allowed), DPL, DPH, PSW, ACC or B through `__sfr`,
nor the bits of PSW, ACC or B through `__sbit`. The verifier reports each
such access (`tests/link/compiler-sfr.c`). Inline assembly may use them
under its own contract.

## CPU profiles

`mcc51 link -mcpu=NAME` chooses the instruction-set extensions that code
generation may use. The profile applies at link, where machine code is
generated, so bitcode is the same for every profile. The build record
names it. Unknown names are rejected. `src/Target.h` holds the profiles.

| Profile | Extensions |
| --- | --- |
| `8051` (default) | None. Standard SFRs only. |
| `sh68f90` | DPTR1 (`DPL1` 0x84, `DPH1` 0x85), selected by `INSCON.DPS` (0x86 bit 0), and `XPAGE` (0xF7) for paged MOVX. No MOVX at some code addresses |

Under `sh68f90`:

- **INSCON is 0** wherever interrupts may occur, except inside a copy or
  two-array scan. The compiler sets `DPS` with `inc 0x86`, does one
  `movx` through DPTR1, advances it with `inc dptr`, then clears `DPS`
  with `dec 0x86`. The access is a store in a copy and the first load
  in a scan. Startup clears INSCON before calling C code.
- **Direct accesses** to DPL, DPH, DPL1 and DPH1 happen only while `DPS` is
  clear. The manual does not say which pointer 0x82 and 0x83 reach while it
  is set.
- **Handlers** that use DPTR, `MUL` or `DIV`, themselves or through calls,
  push INSCON and clear it before any other save, and pop it last, if any
  code in the program writes INSCON. Handlers that write DPL1 or DPH1 save
  them. The interrupted loop resumes intact (`tests/exec/dual-dptr.c`).
- **No MOVX** is at 0x10FE–0x1107 of code or at the same offset of any other
  8 KiB. The SH68F90A is reported to fail there, and Sino Wealth's demo code
  is said to leave these addresses out. The manual does not mention it. One
  stock keyboard image examined leaves out the whole range, three others only
  0x1100–0x1107. On a Sink87G RGB with an MCU marked BYK916, reads and
  writes at all ten offsets worked with `@DPTR` and `@Ri`, also with an
  interrupt active, so the rule is a precaution for other chips.
  mcc51 puts filler (0xA5, which never runs) in front of the function in
  question. Data may lie there.
  Bytes that inline assembly writes with `.db` are not checked. A
  hand-written `acall` or `ajmp` anywhere keeps code from moving, and then
  mcc51 only warns. `-mno-movx-gap` turns this off
  (`tests/exec/movx-gap.test`).
- **Assembly** keeps INSCON at 0 wherever interrupts may occur and leaves
  DPL1 and DPH1 alone. Naked handlers get no saves: one that uses DPTR
  must clear INSCON itself.
- **XPAGE** supplies the high byte for `MOVX @Ri`. In a straight-line run
  of at least four volatile XDATA byte transfers, DPTR can walk the source
  while R0 and R1 address consecutive absolute registers at 0xFF80–0xFFFF.
  Each step can add a constant and write a constant to a second register
  array before writing the result. The order and number of accesses stay
  the same, including when source and destination overlap.
  A copy can use R0 for either XRAM range if it fits in one page,
  leaving DPTR on the other range.
  In a two-array scan, R0 can also walk the first array if its entire
  range lies in a single XRAM page. DPTR walks the second array.
  In a three-array scan R0 and R1 can read two arrays on the same
  page while DPTR reads or writes the third.
  On a Sink87G RGB with an MCU marked BYK916, a USB hardware test
  compared `MOVX A,@R0` using XPAGE against `MOVX A,@DPTR`. Reads
  matched across 0x0000–0x0FFF with interrupts masked per byte and
  on a test pattern in pages 0–2 with interrupts enabled.
  Firmware whose copies store with `MOVX @R0,A` has run on the same
  board. A 12-byte copy into XRAM came back correct in all 11,549 USB
  replies checked, with the PWM interrupt running.
- **Interrupt contract for XPAGE.** Each generated stream saves the incoming
  page, selects the needed page and restores it on every exit before any
  call or other user code. An interrupt may see any page. Handlers that
  explicitly use XPAGE (including through callees or assembly) must set
  their own page and preserve the interrupted value. Foreground code
  may still use the SFR, for example in a flash programming sequence
  with interrupts masked.
  Link with `-mno-xpage` to keep DPTR1 without borrowing XPAGE on boards
  where the peripheral mapping or interrupt contract is uncertain.
  The link stamp's `xpage` flag covers both paged reads and stores.
- The compiler uses 8-bit `MUL` and `DIV` and expects `INSCON` bits 2 and
  3 and `AUXC` (0xF1) in their reset state.

## Interrupts and critical sections

- `__interrupt(n)` places an `ljmp` at vector `0x03 + 8n`. Unused vectors
  before the last one hold a `reti`. The bytes behind either may hold
  constants (`tests/exec/vector-gaps.c`).
- Under `-mcpu=sh68f90`, the prologue may first save and clear INSCON and
  save DPL1 and DPH1 (see [CPU profiles](#cpu-profiles)).
- The prologue pushes those of ACC, B, DPL, DPH and PSW that the handler
  or anything it calls may change. A change of ACC also changes PSW's
  parity flag. Inline assembly, an unknown call target or a naked callee
  counts as changing all of them. Calls through pointers count as
  changing ACC, plus whatever their possible targets change.
  - With `__using(b)`, it then pushes PSW and selects bank `b`.
  - Otherwise it pushes those of 0x00–0x07 that the handler's call tree
    writes, and if there are any, pushes PSW and selects bank 0. The
    interrupted code may be on another bank (`tests/exec/bank.c`).
  - A handler that changes nothing is a bare `reti`
    (`tests/exec/isr-saves.c`).
- The epilogue restores in reverse order and ends with `reti`.
- A `__critical` function or block saves EA through C and PSW, clears EA,
  and restores the saved value on exit (`tests/exec/interrupts.c`). A
  `__critical` function is never inlined (`tests/exec/critical.c`).
- The front end tells the two forms of `__critical` apart by brace depth,
  which its own scanner counts in the preprocessed text before Clang
  runs. The scanner knows string and character literals and C23 digit
  separators (`tests/frontend/adapter.c`,
  `tests/exec/digit-separators.c`). The function form carries `nothrow`,
  which Clang refuses on a statement, so a miscount cannot silently turn
  a block into the function form.

## Startup

The program module `<output>_crt0.asm` does the following:

1. Holds the vectors at 0.
2. Sets SP above the worst-case stack base and clears IRAM. Under
   `-mcpu=sh68f90` it clears INSCON after setting SP.
3. Zeroes XSEG.
4. Copies XINIT to XISEG, through DPTR1 under `-mcpu=sh68f90`. Both loops
   are sized for the program, and left out for an empty area
   (`tests/exec/startup.test`).
5. Stores the initial values of `__data` and `__idata` objects, through
   R0 from 0x80 up (`tests/exec/idata-init.c`).
6. Calls `main`, or jumps to it if it never returns
   (`tests/exec/main-returns.c`).

The startup code leaves XPAGE and P2 alone. mcc51 never calls SDCC's
`__sdcc_external_startup` and warns if a program defines it
(`tests/link/sdcc-hook.c`).

## Inline assembly

`__asm … __endasm` is emitted verbatim. It may reference C symbols as
`_name`. These become roots, and absolute objects referenced this way are
emitted as equates. The asm must follow the calling convention above. It
may clobber A, B, DPTR, PSW and R0–R7 of the current bank. The compiler
assumes that it changes all of them, and that it reads and writes memory.

GCC's form, `__asm__("..." : outputs : inputs : clobbers)`, may only have
clobbers. They do not change what the compiler assumes. Operands are an
error, and so is assembly outside a function (`tests/frontend/asm-operands.c`).

## Build record

`mcc51 -c` stamps each unit with `!mcc51.frontend` and the source file.
`mcc51 link` refuses unstamped bitcode. After linking, it writes
`<output>.mcc51.json` with:

- `cpu`: the CPU profile (see [CPU profiles](#cpu-profiles));
- the hash of every unit and runtime module, and its producer;
- every module sdld received;
- the IRAM layout (frames, stack start, worst-case stack) and the XRAM
  overlay size (`tests/link/stamp.c`);
- `direct`: every object moved out of XRAM, with symbol, unit, space
  (`data` or `bit`), address and size. Tools that look up an object's
  address read it here, not from the map.
