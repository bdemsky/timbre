# Timbre

Independent firmware for the **FiiO SNOWSKY Melody** USB headphone DAC, with a control page that runs in your browser.

**[Open the Timbre page](https://bdemsky.github.io/timbre/)** · [Install](docs/INSTALL.md) · [User guide](docs/USAGE.md) · [Firmware file](release/Timbre.bin)

> [!CAUTION]
> **Installing this can permanently break your DAC.** If an installation fails, or power is lost while it runs, the DAC may never start again. Timbre is unofficial and experimental, and it has been tested on **one** DAC. FiiO did not make or approve it, and installing it may void your warranty.
>
> **You use Timbre entirely at your own risk.** It comes with no warranty of any kind. The authors accept no responsibility for broken devices, damaged headphones or speakers, hearing damage, lost data or anything else. If you cannot afford to lose the DAC, do not install it.

## What you get

- **Equalizer** with up to 10 bands. Drag points on a curve, type numbers, or import an AutoEQ file for your headphones. Presets such as Jazz and Rock play on top of it. The DAC keeps the loudness the same with any EQ or preset, so you compare the tone and not the volume.
- **Soundstage** effects that make headphones sound wider, or more like speakers in front of you.
- **Three profiles**, each with its own EQ and soundstage. Load and save them on the page, or step through them with the buttons on the DAC.
- **Headset microphone**, on whenever a wired headset is plugged in, with a filter of our own that is flat to 20 kHz at 48 kHz.
- **DAC buttons** for volume, tracks and profiles. The center button on a wired headset plays, pauses and skips.
- **Phone control.** Browsers without USB access, such as those on an iPhone, send changes to the DAC as short, quiet, high-pitched tones. You can add the page to your home screen and use it like an app, without an app store.
- PCM playback from 44.1 to 384 kHz, and DSD64 and DSD128 over DoP. Speaker effects work up to 96 kHz.
- **Digital output** (S/PDIF) from the 3.5 mm jack. **Untested**, and off unless you turn it on.

## What has been tested

Everything tried on real hardware was tried on a single DAC, with Chrome on macOS for installing.

| | Status |
|---|---|
| Backing up a DAC and updating Timbre from the page | Worked on a real DAC |
| First installation over the original FiiO firmware V1.3.0 from the page | Worked once, on a real DAC |
| **Going back to the original FiiO firmware** | **Simulated only** |
| Command line: reading and changing settings, backup, restore, factory reset, save | Worked on a real DAC, macOS |
| DSD64 and DSD128 | Test tones played on both headphone jacks |
| Control from an iPhone, in Safari and from the home screen, including Read from DAC | Worked on a real DAC |
| **Digital output (S/PDIF)** | **Never tried with a receiver** |
| Windows and Linux | Not tested |

The EQ, soundstage, phone control and installer code also have automated tests that run on a computer. Those tests do not cover the parts that drive the DAC's hardware.

## Quick start

1. Read the [installation guide](docs/INSTALL.md). It explains the risks and how to make a backup first.
2. Open the **[Timbre page](https://bdemsky.github.io/timbre/)** in Chrome or Edge on a computer and click **Flash firmware**.
3. When Timbre is installed, go back to the main page and click **Connect DAC**. Import an EQ, pick a soundstage, then press **Save**.
4. On an iPhone, plug in the DAC and open the same page in Safari. To keep it as an app that also works offline, tap **Share**, then **Add to Home Screen**. See [how to install it](docs/USAGE.md#install-the-page-as-an-app) on other devices.

The [user guide](docs/USAGE.md) covers the rest. The page needs no internet once it is open or installed as an app, and it does not send your settings anywhere. To keep a copy, download [index.html](docs/index.html) and [flash.html](docs/flash.html) into one folder.

## Limits

- **The DAC remembers changes about ten seconds after audio stops.** If you unplug the DAC sooner, you lose them. Volume is not saved.
- **From a phone you can change almost everything.** Installing firmware and changing the USB class need Chrome or Edge on a computer. Volume stays with the phone.
- Volume buttons work on some wired headsets only.
- It works on the SNOWSKY Melody and no other DAC. The page can only replace original firmware version 1.3.0.

## For developers

| Folder | Contents |
|---|---|
| `firmware/` | The DAC firmware in C and RISC-V assembly |
| `web/` | Source of the web page. `docs/index.html` and `docs/flash.html` are built from it. |
| `host/` | macOS command line tool, run as `./timbre` |
| `release/` | Prebuilt firmware and its SHA-256 |
| `tests/` | Tests that run on a computer without a DAC |

See [Building Timbre](docs/BUILD.md), [the command line tool](docs/CLI.md), [how control by sound works](docs/SOUND-LINK.md) and [Contributing](CONTRIBUTING.md).

## License

The firmware is [GPL-3.0-only](LICENSES/GPL-3.0-only.txt). The web page and command line tool are [Apache-2.0](LICENSES/Apache-2.0.txt). [LICENSE.md](LICENSE.md) lists what applies to each part, and [THIRD-PARTY.md](THIRD-PARTY.md) credits the acoustic measurements and compiler libraries.

## Not a FiiO product

Timbre is not made, approved or supported by FiiO. FiiO, SNOWSKY and Melody are names of their respective owners, used here only to say which device this is for. This project does not distribute FiiO firmware, logos or artwork.

A DAC running Timbre keeps its original USB name and ID, so your computer still lists it as **SNOWSKY MELODY** by **FiiO**. Please do not ask FiiO for help with it.
