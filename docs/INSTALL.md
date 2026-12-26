# Installing Timbre

> [!CAUTION]
> **This can permanently break your DAC, and nobody will repair or replace it for you.** You do it entirely at your own risk. The authors accept no responsibility for any damage or loss. Read this whole page first, and continue only if you accept that.

## What has been tested

| | Status |
|---|---|
| Reading and backing up a DAC from the page | Worked on a real DAC, Chrome on macOS |
| Updating Timbre to a newer Timbre from the page | Worked on a real DAC, Chrome on macOS |
| First installation over the original firmware from the page | Worked once on a real DAC, Chrome on macOS |
| Going back to the original firmware from the page | **Simulated only** |
| Windows and Linux | Not tested |

All of this was on a single DAC. *Simulated* means the page's installer ran against a program that imitates the DAC, including failed writes and unplugging.

The page can only replace original firmware V1.3.0. It refuses any version it does not recognize. The backup in the steps below tells you which one you have.

## Before you start

- You need a FiiO SNOWSKY Melody. **No other model will work.**
- Use Chrome or Edge on a computer. Phones, Safari and Firefox cannot install firmware.
- Plug the DAC directly into the computer, not through a hub. Use a cable that does not wiggle loose.
- Plug a laptop into power and stop it from sleeping.
- Take headphones off your ears and disconnect speakers. Stop all audio.

## Install

First make a backup without changing anything:

1. Open the [Timbre page](https://bdemsky.github.io/timbre/) and click **Flash firmware**. To work from downloaded files, keep `index.html` and `flash.html` in the same folder.
2. Leave **Back up only, change nothing** selected. Under **The DAC now runs**, choose **Original FiiO firmware**. Tick the box to accept the risk.
3. Press button **1** and pick the Melody when your browser asks. The DAC restarts in update mode.
4. Press button **2** and pick **USB20**, which is the DAC's name in update mode. It can take a few seconds to appear.
5. Press button **2** again and choose where to save the backup. Wait until the page says it is saved and checked.
6. Read the result. It must say **Installed: FiiO V1.3.0**. If it says **not recognized**, stop here. The page cannot install Timbre on that DAC. Unplug it and plug it back in to use it as before.

Keep that file somewhere safe. **It is your only way back to the original firmware**, and it belongs to this one DAC. Do not use someone else's, and do not share it.

Then install:

1. Choose **Install Timbre** and press the two buttons as before.
2. Confirm the replacement and wait. **Do not touch the cable or the computer until the page says it is finished.**
3. The DAC restarts by itself. If the page asks you to, unplug it and plug it back in.
4. Before you put your headphones on, play something and check that the volume is low.

The page saves another backup before it writes. It then replaces only the parts that differ, reads everything back to compare, and puts the previous firmware back if a write fails. It never writes the part of the memory that holds saved settings and data specific to your DAC.

## Update

On the **Flash firmware** page, choose **Update Timbre and keep my profiles** and press the same two buttons. The DAC keeps its saved settings, and your current profiles are also built into the new firmware. The browser also downloads a copy of them as `timbre-before-update.json`. If the update stops halfway, you can load that file later under **Compare or restore a backup**. If you have not connected this DAC in this browser before, it also asks you to pick the Melody.

## Go back to the original firmware

Under **The DAC now runs**, choose **Timbre**. Then choose **Restore a backup or install a file** and select the backup you saved before you first installed Timbre. This has only been simulated, so the same risk applies. This project does not distribute FiiO firmware and cannot give you a copy. Settings saved by Timbre stay in a part of the memory that the page does not change. In one test, they were still there after the original firmware had run and Timbre was installed again.

## If something goes wrong

- **The page reports an error before writing.** Nothing was changed. Unplug the DAC, plug it back in and try again. If you were repairing an incomplete installation, leave the DAC plugged in instead and repair it again.
- **The page says the previous firmware was restored.** The DAC should work as before.
- **The page says the installation is incomplete.** **Leave the DAC plugged in.** Reload the page. Set **The DAC now runs** to **Already in update mode, repair with my backup**. Set **What to do** to **Restore a backup or install a file**. Select the backup the page saved just before the installation, not one saved during a repair, tick the box and press the two buttons.
- **The DAC does not start.** Hold both volume buttons while you plug it in, and keep holding for about two seconds. If it appears as **USB20**, repair it as above. This is a feature of Timbre. If it never appears, the DAC may not be recoverable.
