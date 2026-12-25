# mcc51

An LLVM-based C compiler for the 8051 (MCS-51) with whole-program
optimization. It was born out of a pressing need to fit modern keyboard
firmware into 48 KiB.

mcc51 compiles every unit to LLVM bitcode with Clang, links the whole program
into one module, optimizes it as a whole and generates MCS-51 assembly with
its own backend. SDCC's assembler and linker (`sdas8051`, `sdld`) produce the
image. Because the compiler sees the whole program, it allocates registers,
static frames and direct RAM for the program as a whole. It also overlays
frames along the call graph, interrupt handlers included, and bounds the
worst-case stack depth at link time.

It targets the Sino Wealth SH68F90 and generates all application code of
[PQMK](https://github.com/postqmk) for two SH68F90 keyboards. The default
profile uses the standard 8051 core and assumes 256 bytes of IRAM.
At link time, `-mcpu=sh68f90` enables the second data pointer and paged
peripheral stores. See [CPU profiles](docs/ABI.md#cpu-profiles) for the
interrupt contract and how to disable paged stores. Other derivatives
haven't been tested.

## Install

**Linux x86-64 archive.** The release archive runs on any distribution with
glibc 2.34 or newer. It contains mcc51 linked statically with LLVM and
Clang, and SDCC's `sdas8051` and `sdld`:

```sh
tar -xzf mcc51-0.3.1-linux-x86_64.tar.gz
export PATH=$PWD/mcc51-0.3.1-linux-x86_64/bin:$PATH
```

**Arch Linux.** Build the package from this tree:

```sh
cd packaging/arch && makepkg -si
```

**Docker.** The image is built on Arch Linux from this tree:

```sh
docker build -t mcc51 .
docker run --rm -v "$PWD:/work" mcc51 make -C examples/blink
```

**From source.** You need CMake 3.24 or newer, a C++20 compiler, LLVM
and Clang 23 (the libraries and headers), and SDCC for `sdas8051` and
`sdld`. The tests also need `lit`, `FileCheck` and SDCC's `s51` simulator.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C build
ninja -C build check
cmake --install build --prefix ~/.local
```

mcc51 is tested with LLVM 23.1.7. Other 23.x releases build with a warning.

## Usage

```sh
mcc51 -c main.c -o main.bc
mcc51 -c usb.c -o usb.bc
mcc51 link main.bc usb.bc -o firmware.hex
```

`mcc51 -c` takes the usual preprocessor options (`-D`, `-U`, `-I`,
`-include`, `-isystem`, `-MMD -MF`). `mcc51 link` writes the image and,
beside it, SDCC's map, memory summary and listings. It also writes a build
record, `firmware.mcc51.json`, with the hash of every unit, the IRAM layout
and the worst-case stack depth. Run `mcc51 link` without arguments for its
options, such as `--code-size` and `--xram-size`.

mcc51 looks for `sdas8051` and `sdld` beside itself first, then where they
were found at build time, then on `PATH`. `MCC51_SDAS` and `MCC51_SDLD`
override that.

`examples/blink` is a complete program with a timer interrupt.

## The C it accepts

C as Clang 23 implements it in `-std=gnu2y` mode, with the types of a 16-bit target: `int` is
16 bits, `long` 32 and `long long` 64, and pointers are 16 bits. `char` is
unsigned. Every unit gets `mcc51/dialect.h`, which provides SDCC's
keywords: `__xdata`, `__code`, `__data`, `__idata`, `__sfr`, `__sbit`,
`__bit`, `__at`, `__interrupt`, `__using`, `__critical`, `__naked` and
`__asm … __endasm`.

The runtime library covers the integer helpers and the usual `<string.h>`
functions, plus parts of `<stdlib.h>`.

mcc51 owns its ABI: data layout, pointer representation, calling
convention and startup are described in [docs/ABI.md](docs/ABI.md). It is
not binary-compatible with SDCC, and objects from the two compilers cannot
be mixed.

mcc51 spends flash where time matters and saves it elsewhere. Counts from a
simulator tell it which is which: see [docs/PROFILE.md](docs/PROFILE.md).
[docs/OPTIMIZATIONS.md](docs/OPTIMIZATIONS.md) describes every optimization.

## Limitations

mcc51 reports these instead of compiling them:

- floating point;
- variadic functions, so `printf` and friends are declared but unusable;
- recursion, since functions use static frames rather than the stack;
- `__pdata` and banked code.

## Tests

`ninja check` runs the regression suite in about 15 seconds: language
and ABI tests, programs executed in the `s51` simulator, and a sample of
randomly generated programs compared against a reference model.
`ninja check-generated` runs 4,000 generated programs, which takes about
15 minutes. Many execution tests also run with SDCC as a control.

## License

mcc51 is licensed under the Apache License v2.0 with LLVM Exceptions; see
[LICENSE](LICENSE).

The Linux archive also contains SDCC's `sdas8051` and `sdld`, unmodified,
under the GNU GPL. Each release publishes the SDCC source tarball they were
built from.
