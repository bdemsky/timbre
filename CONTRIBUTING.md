# Contributing

## Reporting a problem

Open an issue and say:

- what you did, what you expected and what happened
- your browser, your computer or phone, and its system version
- whether the DAC ran Timbre or the original firmware
- the exact message the page showed, if there was one

**Never attach a DAC backup or any FiiO firmware.** A backup contains FiiO's code and data that belongs to your DAC. A profile backup, the `.json` file, is fine.

Reports of a first installation, or of going back to the original firmware, are especially useful, because both have only been simulated. Please do not risk a DAC just to test them.

## Changing the code

[Building Timbre](docs/BUILD.md) explains the tools. Before you send a change:

- Run `make check`. It needs no DAC.
- After a change in `web/`, run `make web` and commit the pages in `docs/` too.
- Say what you tested on a real DAC and what you did not.
- Do not change `firmware/entry/recovery-entry.S`. It is the way back from broken firmware.
- Do not include code, data or text taken from FiiO firmware.

Your contribution is licensed under the license of the part you change, as listed in [LICENSE.md](LICENSE.md).
