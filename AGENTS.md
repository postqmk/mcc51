# Working on mcc51

mcc51 is a whole-program C compiler for the Sino Wealth SH68F90 and other
MCS-51 cores. Stock Clang 23 parses C, the program is linked and optimized
as LLVM IR, and mcc51's own backend generates code for SDCC's `sdas8051` and
`sdld`. See the [README](README.md) for usage and [docs/ABI.md](docs/ABI.md)
for the contract that generated code follows.

## Build and test

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C build
ninja -C build check             # about 15 seconds
ninja -C build check-generated   # 4,000 generated programs, about 15 minutes
```

The tests need `lit`, `FileCheck` and SDCC's `s51` simulator.

- `tests/exec`: C programs run in `s51` against explicit expectations.
  Many also run with SDCC as a control.
- `tests/link`, `tests/frontend`: diagnostics, build records and the C
  dialect.
- `tests/generated`: random programs compared against a reference model.

## Rules

- **mcc51 owns its ABI.** Data layout, pointer representation, calling
  convention and runtime helpers are chosen for this target and documented
  in `docs/ABI.md`. SDCC binary compatibility is out of scope. Use SDCC as
  a control and a second opinion: a difference from SDCC alone is no reason
  to change mcc51, but a disagreement on observable results needs
  investigation.
- Use stock Clang 23 for C semantics. Don't patch Clang.
- Preserve C semantics, volatile accesses, device I/O and explicit assembly
  contracts. Diagnose unsupported constructs instead of guessing. Treat
  unknown call targets and interrupts conservatively.
- The default `8051` profile must keep working on any MCS-51 core. Chip
  extensions belong in a CPU profile (`src/Target.h`), with their
  interrupt contract documented in `docs/ABI.md`.
- Derive optimizations from the program's structure, never from the names
  of symbols in a particular program.
- Write down the expected behavior before testing. Reduce discrepancies to
  small, defined C programs. Add a regression test for each confirmed
  miscompile, one that fails without the fix. Never weaken a test or change
  an expected value only to make it pass.
- Measure an optimization with and without the change on the same inputs,
  and report code size, memory use and timing together.
- Check licenses before importing code or tests, and keep attribution.
