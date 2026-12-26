# Command line tool

`./timbre` does most of what the web page does, from a macOS terminal. It cannot install firmware. Use the [web page](INSTALL.md) for that.

It needs Python 3 and the Xcode command line tools. Build it once, from the top folder of this project:

```sh
make cli
./timbre --help
```

Run `./timbre COMMAND --help` for one command. Output is JSON. Files you name must be inside the project folder.

## Without a DAC

These commands never connect to a DAC:

```sh
./timbre lab-list
./timbre eq-load headphones.txt --dry-run
./timbre listening-set headphones.txt profiles.json
./timbre restore profiles.json --dry-run
```

`headphones.txt` is a parametric EQ file from AutoEQ. `listening-set` puts that EQ in all three profiles with a different soundstage in each: Off, Normal 30° and Panorama 3D.

`./timbre prepare-settings profiles.json my-timbre.bin` makes a copy of the prebuilt firmware that starts with your profiles. You can install that file from the web page with **Restore a backup or install a file**.

## With a DAC

Close the web page first. These commands only read:

```sh
./timbre discover
./timbre snapshot
./timbre backup my-profiles.json
```

File names are relative to the folder you are in. Existing files are never overwritten.

Most commands that change a setting need `--yes`, and `--expect` with the revision number of the profile, as shown by `./timbre snapshot`. This stops the tool from overwriting a change it has not seen. Settings that apply to all profiles use the revision of USER1. For example, if USER2 is at revision 4:

```sh
./timbre eq-load headphones.txt --slot USER2 --expect 4 --yes
```

A command that changes a profile also saves it in that profile. `./timbre store USER3 --yes` saves what is playing as USER3, like **Save** on the page. Selecting a profile loads it as last saved.

The DAC [saves changes by itself](USAGE.md#keep-your-settings) about ten seconds after audio stops. `./timbre save --yes` saves them at once, and `./timbre journal` shows whether anything is waiting. Settings that you build into a firmware file with `prepare-settings` apply only to a DAC that has not saved any of its own.

The help text calls the USB control protocol between the DAC and these tools **OMEL**.
