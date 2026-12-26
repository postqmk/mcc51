# Profiles

mcc51 weighs flash against time in three places: which repeated code becomes
a shared fragment, which objects get direct RAM, and, only with a profile,
which calls are [inlined because they run
often](OPTIMIZATIONS.md#hot-calls). It estimates how often code runs from
loops and branches. `__builtin_expect` and the attributes
`hot`, `cold` and `no_outline` correct the estimate in the source (see
[ABI.md](ABI.md)). A profile replaces it with counts from a simulator.

A profile only changes these choices. One that is wrong or out of date can
cost flash or speed, but the program does the same.

## Use

```sh
mcc51 link --profile firmware.profile ... -o firmware.hex
```

A block that the profile has runs at that rate. Other blocks take the
estimate, scaled to the rate of the nearest block before them on every path.
The first block of main's endless loop always runs once per pass.
`hot` and `cold` come before the profile, which comes before
`__builtin_expect`.

A function whose code changed since the profile was made goes back to the
estimate, and so does code inlined into it. mcc51 then prints a note:

```
mcc51: note: firmware.profile is older than 2 functions: matrix_scan, send_report
```

## Make

1. Link with `--profile-map firmware.map` and otherwise the same options.
   In this image, blocks are neither merged nor shared, so that each has its
   own address, and only tiny functions are copied into their callers, so
   that calls are counted. It is larger, but works the same.
2. Run it in a simulator that counts how often each address is executed.
   Write the counts as lines with a hexadecimal address and a number:

   ```
   2d3a 1379
   2d3d 1379
   ```

   Count while the program does what should be fast. Do not count startup.
3. Combine one or more runs. Each is a map and the counts of its image, and
   of several runs the highest rate of a block counts:

   ```sh
   mcc51 profile -o firmware.profile firmware.map:idle.counts firmware.map:busy.counts
   ```

   The images may be different programs that share code.

Rates are runs per pass of main's endless loop, or per run of `main` if it
has none. A situation with few passes, such as sleep, gives high rates to
code that takes little of the time: leave it out unless that is intended.
Code that no run reached counts as never run.

A tool may multiply the counts of one run, to protect what runs seldom but
has to be fast, such as the code for a key press. Shared fragments use
the rates as they are. Hot-call inlining and direct RAM placement divide
them by the inferred weight before comparing them with a cost in flash.
The weight is the highest rate in main's event loop outside inner loops,
where nothing runs more than once per pass. It is at least one.

## File

The file is text, made to be stored with the source:

```
mcc51 profile 1
functions
 main 0c5e1d42
 matrix_scan 6280e718
runs per pass
main
 1 12.5
 12.5:matrix_scan
  0.02 9.3
  6 5.9 6.2
```

`functions` lists each function with a hash of its code, or several if it
was built with several configurations. A name that several files use has the
file behind it, as in `transmit@bk3632.c`. Below `runs per pass` are the
functions and in them positions by rate. A position is a line, counted from
the one the function starts on, and a column. `12.5:matrix_scan` is a call
there that was inlined, with the positions in that function below it.
