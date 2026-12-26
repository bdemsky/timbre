# Control by sound

This page is for developers. For using it, see the [user guide](USAGE.md#iphone-and-other-browsers).

Some browsers, including every browser on iOS, give pages no USB access. There the page plays commands as sound, and the DAC picks them out of its playback stream. The encoder is `web/link.js` and `web/phone.js`. The decoder is `firmware/src/audio_link.c` and `firmware/src/phone.c`.

## Signal

A 150 ms lead at 17 kHz comes first, then a 32-bit marker, then one bit every 4 ms: 17 kHz for 0 and 18 kHz for 1. The bits hold a length byte, a message of up to 32 bytes, and a CRC-16 over both. Every four of these bits are sent as an extended Hamming (8,4) word, and the words after the length are interleaved. The DAC normally listens for 4 ms in every 44 ms. Four matching windows in a row wake the decoder. Above 48 kHz it uses every second, fourth or eighth sample.

## Commands

These are all the commands there are. Every other setting needs USB.

| Command | Bytes after `0xA1` |
|---|---|
| Load a profile | 1, slot |
| EQ off or on | 2, 0 or 1 |
| Dry, 30° speakers, Panorama 3D | 3, slot, 0 to 2 |
| EQ, in up to three parts | 4, slot + 16 × part, transfer number, data. Part 0 starts with the band count and preamp. |
| Read the settings | 5, any number that identifies the request |
| Change a setting | 6, kind, slot, values |
| One profile's EQ off or on | 7, slot, 0 or 1 |
| Custom scene, in up to two parts | 8, slot + 16 × part, CRC-16, data |
| Default settings | 9, `RESET` |
| Microphone on or off, or its gain | 10, 0 or 1, value |
| Save what is playing as a profile | 11, slot |

Slot 0 in commands 3, 4, 6 and 7 is whichever profile is playing. The page uses it for live changes, because the buttons on the DAC may have loaded another one.

Command 6 is a short form of the USB edits and goes through the same code and range checks. The kinds are the USB operation numbers: 14 device preferences, 15 name, 16 shared settings, 19 older listening mode, 21 soundstage and 23 personal EQ. Kinds 14 and 16 send a bit mask of fields, then one value for each bit, for slot 1. Personal EQ leaves out trailing bands that are off. In command 4, adding 128 to the band count stores the EQ switched off.

A scene is the older stereo switch, the crossfeed and the 34 scene bytes. The CRC-16 covers the slot and all of the data, so parts of two different scenes never combine. The value 128 in place of the stereo switch leaves it and the crossfeed as they are.

| Action | Seconds, sent twice |
|---|---|
| Load, save, bypass, one EQ on or off, microphone | 1.5 |
| Any shared setting, device preference, EQ preset or reset | 1.9 |
| Soundstage or Lab effect, older listening mode, name | 2.4 |
| Personal EQ, both ears | up to 4.7 |
| Custom scene | 8.2 |
| EQ with 3, 7 or 10 bands | 4, 9 or 13 |
| Restore a backup | up to about 110, less after Read from DAC |

Any audio could contain these tones, so the DAC does not trust them. There is no command for volume, mute, writing to flash at once, firmware or USB class. An EQ is refused if its preamp does not cover its largest boost. The rest cannot make the DAC louder than the same app could by playing louder, and a change of output range keeps the level. A microphone turned off over USB cannot be turned on by sound. Every command names a final state, so the page can safely send each one twice, and a recording of a command repeats only that command.

An accidental command needs the 32-bit marker, a valid length, a matching CRC-16 and a complete valid command. After an accidental marker the chance is below 1 in 10^13, and for the high output range far smaller.

## Reading the settings

**Read from DAC** gets an answer. The page opens the microphone, sends command 5, and the DAC puts tones into its USB microphone stream for up to eight seconds in place of the headset microphone. They exist only in that stream and are not played. The DAC answers only while the microphone is open. Closing it cancels the answer.

If no headset has been plugged in, USB offers no microphone yet. The first command 5 then makes the DAC stop its converters, as for a new sample rate, and reconnect with one. That takes about 0.6 seconds plus the time the computer or phone needs. The page waits for the new input and sends command 5 again. The interface carries silence or the answer until a headset is plugged in. The DAC does this once until power off, so a recording of the command cannot make it reconnect again and again. It ignores the request in USB class 1, during a firmware download, during a profile write over USB and when the microphone was turned off over USB.

The answer is 512 bytes in 16 frames, sent three times. Each frame has a 32-bit marker, the request number, the frame number, 32 bytes of data and a CRC-16, at 2,000 bits per second: two cycles of 4 kHz for 0 and three of 6 kHz for 1. The first 488 bytes are the settings record from `firmware/src/settings.c`. The rest holds live values such as volume and sample rate. Byte 504 names the supported commands: 0 for firmware that knows only commands 1 to 5, 1 for commands 1 to 10 without slot 0, and 2 for this list. Bytes 507 to 510 say whether the playing profile has changed since it was loaded or saved, and give the three numbers of the firmware version. The page greys out what older firmware lacks.

Any app that records from the DAC at that moment hears the tones. An app that may already record could also ask, and would learn your settings but nothing else.

## Mixing with music on iOS

The page uses Web Audio with `navigator.audioSession.type = 'ambient'`. Safari applies the strongest audio mode among all its tabs, so a tab that plays an `audio` or `video` element makes this page pause music too. For that reason the page never uses those elements.
