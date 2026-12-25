# Third-party material

Keep these notices when you redistribute the firmware, its source or the built web pages.

## Acoustic measurements

The soundstage effects use filters derived from these published measurements. The files are in `firmware/include/timbre/`. The prebuilt firmware and both built pages contain the derived filters.

**KEMAR.** Bill Gardner and Keith Martin, [HRTF Measurements of a KEMAR Dummy-Head Microphone](https://sound.media.mit.edu/resources/KEMAR.html), MIT Media Laboratory, May 1994. Copyright 1994 MIT Media Laboratory. Provided free with no restrictions on use, provided the authors are cited. Used in `kemar.h`, resampled, regularized and shortened to 96 taps.

**CIPIC.** V. R. Algazi, R. O. Duda, D. M. Thompson and C. Avendano, "The CIPIC HRTF Database", Proc. 2001 IEEE Workshop on Applications of Signal Processing to Audio and Electroacoustics, pp. 99–102. The Regents of the University of California, who permit users to reproduce and use the materials for any purpose, educational, research or commercial. Any copyright notice present must be kept. They ask for acknowledgment in published research, and for written notice of use in commercial products. Used in `lab_data.h`, averaged between ears, regularized and shortened.

**IoSR Listening Room.** Jon Francombe, University of Surrey, [IoSR Listening Room Multichannel BRIR Dataset](https://doi.org/10.15126/surreydata.00813511), licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Used in `lab_data.h`. Changed by selecting four reflections per source and ear, scaling them and adding a synthetic tail. No endorsement is implied.

## Compiler libraries

The prebuilt firmware `release/Timbre.bin`, and the copy inside `docs/flash.html`, contain a few small routines from the compiler that built it. Their source is not in this repository.

**newlib.** Memory copy, move, fill and compare. Newlib is a collection of permissively licensed code. Its notices are in [COPYING.NEWLIB](https://sourceware.org/newlib/COPYING.NEWLIB).

**libgcc.** 64-bit division and register save and restore. Copyright Free Software Foundation, Inc. Licensed under GPL version 3 or later with the [GCC Runtime Library Exception](https://www.gnu.org/licenses/gcc-exception-3.1.html), version 3.1.

[Building Timbre](docs/BUILD.md#firmware) says where to get the source of this compiler.

## Web pages

The web pages contain no third-party fonts, scripts or images. They use the fonts of your device and load nothing from other sites.
