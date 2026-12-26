# Building Timbre

You do not need to build anything to use Timbre. The prebuilt firmware is in `release/`, and the page already contains it.

## Firmware

The DAC uses an Andes RISC-V core, so ordinary GCC cannot build this. Use Andes GCC 14.2 with newlib from [nds-gnu-toolchain](https://github.com/andestech/nds-gnu-toolchain), branch `ast-v5_4_2-release-v5`. Follow its README to build the `nds32le-elf-newlib-v5f` variant with target `riscv32-elf`. Put its `bin` folder on your `PATH`, then run:

```sh
make firmware
```

This writes `firmware/build/Timbre.bin` and checks its header, size, checksum and recovery code. The build is reproducible: with the same source and compiler, the result matches `release/Timbre.bin.sha256` byte for byte. If it does not, the prebuilt file comes from different source or a different compiler. If your tools have another prefix, add `CROSS=your-prefix-`. Other compiler versions have not been tested.

`make release` also copies the result to `release/` and updates its SHA-256. Run `make web` afterwards, because the firmware page contains a copy.

**A firmware you change yourself carries even more risk than ours.** Keep `firmware/entry/recovery-entry.S` as it is. It lets a DAC with broken firmware return to update mode. The build and the page both refuse an image where it changed.

## Web page

Needs Python 3, clang with the `wasm32` target, and `wasm-ld` or a Rust toolchain, which includes the same linker. Apple's own clang has no `wasm32` target, so on macOS install LLVM, for example with Homebrew. Set `WASM_CC` or `WASM_LD` if they are not found.

```sh
make web
```

This writes `docs/index.html`, the sound controls with the icons and `offline.js` that let a phone install them, and `docs/flash.html`, the firmware page with the image from `release/` inside. Commit them after any change in `web/`, `firmware/src/` or `release/`. GitHub Pages serves them from `docs/`.

## Command line tool

`make cli` on macOS. Needs the Xcode command line tools and Python 3. See [the guide](CLI.md).

## Tests

`make check` needs clang or gcc, Node.js, and Python 3 with numpy and pytest. No DAC is needed. The tests cover the audio core, the EQ and profile code, control by sound, and the installer against a simulated DAC, including failed writes and unplugging. They do not cover the hardware drivers.
