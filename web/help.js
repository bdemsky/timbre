// SPDX-License-Identifier: Apache-2.0
// Short explanations behind the ? buttons, by the name shown on the page.
const helpTopics={
  'Equalizer':'Makes chosen parts of the sound louder or quieter. Each band has a frequency (Hz), an amount (dB) and a width: a higher Q affects a narrower range. A peak changes the area around its frequency. A shelf changes everything below or above it. One EQ works at every sample rate. Shelves follow the usual convention, the same one AutoEQ uses: the frequency is the middle of the slope, where half of the gain applies.',
  'Preamp':'Turns everything down to make room for boosted bands, so loud music does not distort. Timbre adds more reduction if your bands need it.',
  'Import AutoEQ':'AutoEQ is a free collection of corrections for many headphone models. Find yours, download its parametric EQ text file, and open it here. You can adjust the filters before saving.',
  'Match another headphone':'Makes your headphones sound closer to another model by combining two AutoEQ files. It changes tone only. It cannot copy comfort, detail or soundstage.',
  'Create a three-profile listening set':'Makes a file with the same EQ in all three profiles but a different speaker effect in each, so you can compare them with the DAC buttons.',
  'Arrange profiles for the DAC buttons':'Builds a file with the profiles you choose, in the order the DAC buttons step through them. You can mix profiles from several backups.',
  'Profiles':'The DAC holds three: USER1, USER2 and USER3. Each has its own EQ and sound effects. Choose one here to view it. Activate makes it the one you hear. The DAC saves changes about ten seconds after audio stops.',
  'Profile name':'Up to eight characters, to help you tell profiles apart.',
  'Output & device preferences':'Volume and converter settings. They apply to all three profiles.',
  'DAC filter':'How the converter smooths the signal. FAST keeps more of the highest treble, SLOW rolls it off gently. LL has the lowest delay and PC corrects phase. NON-OS skips the usual smoothing. Differences are usually subtle. Applies the next time playback starts.',
  'Supply':'How the headphone amplifier is powered. Class H follows the loudness of the music and uses less power. Class AB keeps a fixed supply and uses more. Applies the next time playback starts.',
  'DRE':'Dynamic range enhancement, a converter feature meant to reduce noise in quiet passages. Its effect on this DAC has not been measured. Applies the next time playback starts. After turning it off, unplug the DAC for a few seconds to be sure it is fully off.',
  'Playback indicator':'The light on the DAC. When on, it pulses to show the sample rate and the selected profile.',
  'Requested range':'How strongly the DAC can drive headphones. High can play up to 6 dB louder. Switching keeps the loudness the same: the DAC lowers its level and presses volume down on your device, so there is more room above. If your volume was already near the top, turn it down once to make room.',
  'Global balance & bypass':'Balance makes one side quieter. Bypass turns the EQ off in every profile without deleting it, which is handy for comparing. Speaker effects stay on.',
  'Volume buttons & steps':'What the + and − buttons on the DAC do, and how fine each volume step is.',
  'Volume keys':'Host HID tells your computer or phone to change its volume. Device volume changes the volume inside the DAC instead.',
  'Volume steps':'With 120 steps each press changes 0.5 dB. With 60 steps it changes 1 dB.',
  'EQ presets':'Ready-made EQ for a style of music. It temporarily replaces the EQ of the active profile. Your own EQ is kept: choose USER EQ to return to it.',
  'Listening mode':'An older version of Soundstage, kept so saved profiles still work. Makes headphones sound more like speakers. Dry is EQ only. Studio, Front and Room imitate speakers ahead of you with increasing room sound. Deep adds distance. Panorama widens the sound. XL and Panorama 3D are the widest. Natural, Wide and Expansive use the same recipes as Studio, Panorama and XL. Direct modes imitate speakers without a room.',
  'Strength':'How much of the effect you hear. Lower is subtler.',
  'Trim':'Lowers this profile, so that switching between profiles does not change the loudness.',
  'EQ strength':'Scales every band in this profile. 50% would halve each boost and cut.',
  'Depth':'Moves the imitated speakers further away.',
  'Room':'Adds reflections and reverb, as if you were listening in a room.',
  'Soundstage':'Makes headphones sound wider, or more like speakers in front of you. Pick one, then press the button below it. Everyone hears these differently, so try a few with music you know. Off plays the recording as it is, with your EQ. It is saved separately in each profile.',
  'Strength':'How much of the effect to use. Lower is more subtle.',
  'Lab effects':'Experiments based on measurements of different ears and rooms, plus a few other methods. Click one to pick it, then use the button below. None is recommended over the main choices.',
  'Level':'Turns this effect down, to match its loudness to the others.',
  'Direct sound':'How much of the sound comes straight from the imitated speakers.',
  'Reflections':'The first echoes from nearby walls.',
  'Reverb':'The room sound that lingers afterwards.',
  'LAB 24':'Three extra EQ bands for each ear, for fine-tuning left and right separately. Only heard when the soundstage is LAB 24.',
  'Custom spatial scene':'Build your own speaker effect: width, speaker angle, reflections and reverb. Start from a preset and change one thing at a time.',
  'Stereo & speakers':'Stereo settings shared by all profiles. Most have no effect in a profile that uses a soundstage other than Off.',
  'Speaker rendering':'Turns speaker imitation in the listening modes and custom scenes on or off, for all profiles.',
  'Stereo width':'100% leaves the sound as recorded. Lower is narrower, down to mono at 0%. Higher is wider.',
  'Crossfeed':'Lets each ear hear a little of the other side, as with speakers. It can make old recordings with hard left and right sounds less tiring.',
  'Spatial slot':'Widens the higher sounds in one profile and leaves deep bass centered.',
  'Reference':'A different way of widening stereo that shifts timing instead of loudness. Works in USER1 only, and replaces its other speaker effects.',
  'Headset microphone':'On whenever a headset with a microphone is plugged in. Your computer or phone decides which apps can record. Choose 48 kHz there if you can: it is flat up to 20 kHz. 44.1 kHz loses a little of the highest treble.',
  'Microphone gain':'How sensitive the microphone is. 0 dB is the highest. Lower it if your voice distorts.',
  'Digital output':'S/PDIF on the 3.5 mm jack, for a receiver or another DAC. It needs a coaxial adapter. Nobody has tried it on a real receiver yet.',
  'USB Audio':'How the DAC talks to your device. Class 2 supports up to 384 kHz and suits nearly everything. Class 1 is for older devices and stops at 96 kHz.',
  'Match profile levels':'Estimates how loud each profile is and lowers the louder ones, so you can compare them fairly. Louder often seems better even when it is not.',
  'Compare or restore a backup':'Shows what differs between a saved backup and the DAC, and can load the backup into the DAC. By sound this can take up to two minutes. It is much quicker if you tap Read from DAC first, because only the differences are sent.',
  'Back up':'Saves all three profiles and settings to a file on this device. Restore it later under Compare, restore & manage profiles.',
  'Reset all settings':'Puts all three profiles and settings back to defaults. This removes each EQ and its preamp, so music can get louder.',
  'Read from DAC':'Shows the settings the DAC is really using. Your browser asks for the microphone, because the DAC sends its answer that way. No headset is needed. Without one, the DAC reconnects once after each power-up to turn its microphone on, which cuts the music briefly. It takes about five seconds, or fifteen with that reconnect. An iPhone pauses your music meanwhile. Another app recording from the DAC would hear the tones. This page keeps no recording.',
  'Control by sound':'For browsers without USB access. The page plays short, very high tones that the DAC understands. They are quiet, and your music keeps playing. Most changes take about two seconds, an EQ up to 13. Check by listening, or with Read from DAC.',
};
// Page titles add details such as "· USER1" or "(dB)".
const helpKey=title=>title.split(' · ')[0].replace(/ \(.*\)$/,'').trim();
function helpButton(title) {
  const key=helpKey(title);
  if(!Object.hasOwn(helpTopics,key)) return null;
  const b=document.createElement('button');
  b.type='button';
  b.className='help-button';
  b.textContent='?';
  b.setAttribute('aria-label','About '+key);
  b.setAttribute('aria-haspopup','dialog');
  b.onclick=e=>{
    // Inside a section title, do not also open or close the section.
    e.preventDefault();
    e.stopPropagation();
    const box=document.getElementById('help');
    document.getElementById('helpTitle').textContent=key;
    document.getElementById('helpText').textContent=helpTopics[key];
    box.showModal();
  };
  return b;
}
function addHelp(target,title) {
  const b=helpButton(title);
  if(b) target.append(b);
}
