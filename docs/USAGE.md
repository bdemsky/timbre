# Using Timbre

There is one [Timbre page](https://bdemsky.github.io/timbre/) for every browser. In Chrome or Edge on a computer it talks to the DAC over USB and offers every setting. In other browsers, including every browser on an iPhone, it [sends changes as sound](#iphone-and-other-browsers) and offers fewer.

## Connect

In Chrome or Edge, click **Connect DAC** and pick the DAC. After the first time, the page connects by itself when you open it or plug in the DAC. Close any other program that controls the DAC.

Click **?** next to a feature for a short explanation. Meters and diagnostics are hidden until you click **Show technical details** at the bottom of the page.

## Volume

The DAC follows the volume of your computer or phone. If your device sets none, Timbre starts quietly at −40 dB, not muted. If you hear little, turn the volume up on your device. **Always start low and turn up slowly.**

**Requested range**, under **Output & device preferences**, sets how strongly the DAC can drive headphones. **High** can play up to 6 dB louder than **Low**. Switching keeps the loudness about the same: the DAC lowers its own level and presses volume keys on your device to match, so its volume slider moves and you gain room above. The sound pauses for a moment. If your volume was already near the top, turn it down once to make room. The range goes back to Low when the DAC loses power.

## Equalizer

- **Edit:** drag a numbered point on the curve to change its frequency and gain, or type the numbers. You can use up to 10 bands. The preamp lowers automatically to make room for boosts.
- **Import AutoEQ:** open or paste a parametric EQ file for your headphones from [AutoEQ](https://github.com/jaakkopasanen/AutoEq).
- **Load** copies the EQ from a profile into the editor. **Save EQ** stores it in the profile you choose.

One EQ works at every sample rate.

**Shelf filters** follow the usual convention, as AutoEQ and most EQ apps do: the frequency is the middle of the slope, where half of the gain applies. AutoEQ settings work as published.

## Soundstage

Pick an effect, then press the **Use** button below the choices. It applies to the profile you are viewing. **Off** plays the recording as it is, with your EQ.

| Group | Choices | Works up to |
|---|---|---|
| Wider stereo | Natural, Wide, Expansive | 192 kHz |
| Speakers in front of you | Close 15°, Normal 30°, Far apart 75° | 96 kHz |
| Speakers in a room | Studio, Front, Room, Deep, Panorama, Panorama 3D, XL | 96 kHz |

Start with **Natural**, **Normal · 30°** or **Panorama 3D**. Everyone hears these differently, so try a few with music you know. Above the listed sample rate you hear plain stereo with your EQ. **Lab effects** holds 27 more experiments.

## Profiles

USER1, USER2 and USER3 each hold an EQ and a soundstage. Click one to view it, and **Activate** to hear it. **Back up all slots** saves all three to a file, which you can load later under **Compare, restore & manage profiles**.

## Keep your settings

Changes are active immediately. **The DAC saves them by itself about ten seconds after audio stops**, and starts with them the next time you plug it in. If you unplug it sooner, you lose the latest changes. It waits for as long as an app keeps the audio connection open, even in silence.

Everything is saved except volume and mute. The DAC always starts unmuted at a low volume.

To protect its memory, the DAC writes at most once a minute, and only if something changed. It keeps two copies, each with a checksum. If power fails while it writes, it uses the previous copy.

If saved settings cause trouble, hold **+** while you plug the DAC in. It then starts with the default settings. **Reset all settings** on the page makes that permanent.

## iPhone and other browsers

The page looks the same in every browser. In one without WebHID, a note at the top says so, and your changes are sent as sound. Almost everything works this way: all soundstage choices, EQ, device settings, backups and reset. Volume stays with your phone. Installing firmware and changing the USB class need a computer. Connect the DAC to the phone, keep your music playing, and tap a control. The page plays quiet tones at 17 and 18 kHz. You may hear a faint whistle.

- **Nothing happens?** Check that sound comes out of the DAC, turn silent mode off, raise the volume to at least a quarter, and send the change again. If that fails, choose the stronger signal.
- **Music pauses?** Another Safari tab that played sound or video can cause this. Close it, swipe Safari away in the app switcher, and open the page again.

### Read from DAC

The DAC does not confirm changes sent by sound. The page starts from the default settings and then shows what you sent, which can differ from what the DAC is using. To check, tap **Read from DAC**. The browser asks for the microphone, because the DAC answers that way. This takes a few seconds, and an iPhone pauses your music meanwhile. The page keeps no recording.

You do not need a headset. If none was plugged in, the DAC first turns its microphone on. It mutes, reconnects by itself once, and the page asks again. That takes about fifteen seconds. If the page shows **Tap to continue**, tap it. The microphone then stays available until you unplug the DAC. If you turned the microphone off over USB, it stays off.

Most changes take about two seconds to send. A ten-band EQ takes 13 seconds and a whole backup up to two minutes. The page tells you before it sends. Keep it open until it is done. To make a backup, tap **Read from DAC** first. If you read the DAC before restoring, only the differences are sent.

## Buttons on the DAC

| Press | Result |
|---|---|
| Tap + or − | Volume |
| Hold + or − | Next or previous track |
| Tap both together | Next profile, EQ on |
| Hold both for 0.6 to 1.5 seconds | Soundstage off |
| Hold both for longer | Next soundstage: Off, Normal 30° or Panorama 3D |

Do not hold **−** or both buttons while you plug the DAC in. That can start its update mode, where it plays no sound. Unplug it to leave.

## Light

| Color | Meaning |
|---|---|
| Blue | Ready, nothing playing |
| Green | Playing at 44.1 or 48 kHz |
| Yellow | 88.2 or 96 kHz |
| Purple | 176.4 or 192 kHz |
| White | 352.8 or 384 kHz |
| Cyan | A headset microphone is recording |
| One to three white flashes | You switched to that profile |

You can turn the light off on the page. It is also off while the computer sleeps.

## DSD

Timbre plays DSD64 and DSD128 sent as DoP. In your music player, choose DoP and exclusive or bit-perfect output for the DAC. If anything else changes the sound on its way, such as a volume slider in the player, DSD cannot be recognized and you hear quiet noise instead.

The DAC switches to DSD by itself, which takes about a second. Volume, mute, balance and the headroom of your profile still apply. EQ and soundstage do not, because they need PCM. To use them, let your player convert DSD to PCM.

DSD256 and native DSD without DoP are not supported.

## Digital output

> **Untested.** Nobody has connected a receiver to this output yet. It may not work at all.

The DAC can send S/PDIF from the 3.5 mm jack through a coaxial adapter. It is off by default.

1. Stop playback and unplug headphones from the 3.5 mm jack. The DAC cannot tell them from an adapter.
2. Open **Digital output** on the page and choose **Turn on**, or run `timbre spdif on --yes`.
3. Connect the adapter and start playback at 44.1 or 48 kHz first. Many receivers do not accept more than 192 kHz.

EQ, soundstage and volume apply, so turn the DAC's volume up for full level. The headphone outputs keep playing. DSD is not sent. While this is on, the DAC does not look for a headset microphone. The setting is saved like the others. If you test it, please report what happened.

## Headset

The microphone is on whenever a wired headset is plugged in. Your computer or phone decides which apps may record. If you plug the headset in after the DAC is connected, the microphone appears once playback has stopped for about three seconds, and the DAC reconnects briefly. After **Read from DAC** has turned the microphone on, a headset works right away.

The center button plays or pauses with one tap, skips forward with two and back with three. Volume buttons work on some headsets, but not on Apple-style ones.

The microphone records at 44.1 or 48 kHz through a filter made for Timbre. **48 kHz is the better choice:** there it is flat up to 20 kHz. At 44.1 kHz it is flat up to 18 kHz and 5 dB down at 20 kHz. From half the sample rate up, sounds are at least 90 dB quieter, so they do not come back as false tones.

## If playback stops by itself

If the DAC finds a fault, it turns its output off and restarts after about three seconds, so you should not need to unplug it. Your computer sees it as if it had just been plugged in, and changes it had not saved yet are lost. After two such faults in a row, each soon after starting, it may start with the default settings.

If the fault comes within a minute of starting, the DAC waits 30 seconds before it restarts. If it cannot confirm that its output is off, it stays off until you unplug it.
