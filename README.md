# TinyCC for SolarOS

`cc` compiles C files and projects into native SolarOS ELF programs on ESP32-S3
devices with PSRAM. Install the command and its matching `tinycc` library with
`pkg install cc` from a compatible SolarOS module catalog.

- [C compiler command](packages/cc/README.md)
- [TinyCC library](packages/tinycc/README.md)
- [Compiler reference, SDK, examples and validation](compiler/README.md)

## Build

Place this checkout beside the corresponding `solar_os` checkout. You need
Python 3.12 or later, CMake, a host C compiler and the ESP32-S3 PlatformIO
Xtensa toolchain. The build downloads and verifies the pinned upstream TinyCC
archive, applies the SolarOS backend, and uses the selected firmware SDK and
production ELF validator.

```sh
cmake -S packages/cc -B build/cc
cmake --build build/cc --target elf
cmake -S packages/tinycc -B build/tinycc
cmake --build build/tinycc --target typed_elf
```

Set `-DSOLAROS_FIRMWARE_PROJECT_DIR=/path/to/solar_os` for CMake, or export
`SOLAROS_FIRMWARE_PROJECT_DIR` for the Python tools, to select a different
firmware checkout. Both native artifacts can also be built together:

```sh
python3 compiler/native_build.py
```

The default outputs are `.pio/tinycc/native/cc.app.elf` and
`.pio/tinycc/native/tinycc.library.elf`. The optional built-in firmware `cc`
group uses these same sources. Set `SOLAROS_TINYCC_DIR` in the firmware build
when this repository is outside the sibling layout.

CID discovers both packages from `packages/`. Select them using
`--module-root ../solaros-tinycc/packages --module cc`, or use the dashboard.
The package dependency ensures the matching TinyCC library is included.

## Tests

```sh
python3 -m unittest discover -s tests
python3 compiler/build.py --s3-check --gcc-provider
python3 compiler/check.py
```

The compiler reference describes the QEMU and hardware integration checks.
The isolated emulator harness implements memory/thread host tables with pinned
PSRAM ELF buffers and internal worker stacks. Joins delete worker tasks
before releasing their stacks.

## Source and licenses

Extracted from SolarOS firmware commit `1d58f4ec`, including the existing
RV32 ELF writer. The ESP32-P4 and ESP32-S31 compiler backends are pending.
SolarOS code retains its [Apache 2.0 notice](LICENSE.md). TinyCC and the local
backend changes retain their LGPL-2.0-or-later notices. The pinned upstream
archive contains the upstream license and copyright notices.
