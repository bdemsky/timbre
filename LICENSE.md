# Licenses

Copyright © 2026 Timbre contributors.

| Part | License |
|---|---|
| DAC firmware: `firmware/` and `release/` | [GPL-3.0-only](LICENSES/GPL-3.0-only.txt) |
| Control page and command line tool: `web/` and `host/`, except the files below | [Apache-2.0](LICENSES/Apache-2.0.txt) |
| Level analyzer built from the firmware's audio code: `web/energy.*`, `web/wasm/`, `host/energy_main.c`, `host/no_device.c` | [GPL-3.0-only](LICENSES/GPL-3.0-only.txt) |
| Tests in `tests/` | The license in each file, otherwise GPL-3.0-only |
| Documentation and top-level build files | Apache-2.0 |

The built pages combine parts. `docs/index.html` contains the Apache-2.0 page and the GPL-3.0-only level analyzer. `docs/flash.html` contains those and the GPL-3.0-only firmware. Each part keeps its own license, and both license texts are included in both pages.

Acoustic measurement data in `firmware/include/timbre/kemar.h` and `lab_data.h` has its own terms, and so do the compiler libraries inside the prebuilt firmware. See [THIRD-PARTY.md](THIRD-PARTY.md). The built pages contain them too.

Both licenses disclaim all warranties and limit liability. In particular, **there is no warranty that Timbre will not damage your DAC or anything connected to it.** You use it at your own risk.

These licenses give no rights to the names FiiO, SNOWSKY or Melody, which belong to their respective owners.
