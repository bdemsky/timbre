// SPDX-License-Identifier: Apache-2.0
// Short explanations behind the ? buttons, by the name shown on the page.
const helpTopics={
  'Balance':'Makes one side quieter.',
  'Output range':'How strongly the DAC can drive headphones. High can play up to 6 dB louder. Switching keeps the loudness the same: the DAC lowers its level and presses volume down on your device, so there is more room above. If your volume was already near the top, turn it down once to make room.',
  'Output':'Volume and converter settings. They apply to all three profiles and are kept without Save.',
  'EQ':'Off plays the music without the equalizer, which is handy for comparing. Your bands stay.',
  'Equalizer':'Makes chosen parts of the sound louder or quieter. Each band has a frequency (Hz), an amount (dB) and a width: a higher Q affects a narrower range. A peak changes the area around its frequency. A shelf changes everything below or above it. One EQ works at every sample rate. Shelves follow the usual convention, the same one AutoEQ uses: the frequency is the middle of the slope, where half of the gain applies. The DAC keeps music about equally loud with any EQ, so you can compare fairly. Near full volume there is no room left for that: the volume then stops rising, and the page says it is at maximum for this EQ. You need no preamp.',
  'Import AutoEQ':'AutoEQ is a free collection of corrections for many headphone models. Find yours, download its parametric EQ text file, and open it here.',
  'Match another headphone':'Makes your headphones sound closer to another model by combining two AutoEQ files. It changes tone only. It cannot copy comfort, detail or soundstage.',
  'Create a three-profile listening set':'Makes a file with the same EQ in all three profiles but a different soundstage in each, so you can compare them with the DAC buttons.',
  'Arrange profiles for the DAC buttons':'Makes a backup file with the profiles you choose, in the order the DAC buttons step through them. You can mix profiles from several backups.',
  'Profiles':'The DAC holds three. Load plays one. Everything else on this page changes what is playing, and Save keeps it in a profile. Until you save, Load brings back the old version. After you unplug the DAC, it goes on with what was playing, saved or not. That takes about ten seconds without music first. The profile buttons on the DAC work like Load.',
  'DAC filter':'How the converter smooths the signal. FAST keeps more of the highest treble, SLOW rolls it off gently. LL has the lowest delay and PC corrects phase. NON-OS skips the usual smoothing. Differences are usually subtle.',
  'Supply':'How the headphone amplifier is powered. Class H follows the loudness of the music and uses less power. Class AB keeps a fixed supply and uses more.',
  'DRE':'Dynamic range enhancement, a converter feature meant to reduce noise in quiet passages. Its effect on this DAC has not been measured. After turning it off, unplug the DAC for a few seconds to be sure it is fully off.',
  'Playback indicator':'The light on the DAC. When on, it pulses to show the sample rate and the selected profile.',
  'Volume keys':'What the + and − buttons on the DAC do. Your device: your computer or phone changes its volume. The DAC: the DAC changes its own.',
  'Volume steps':'With 120 steps each press changes 0.5 dB. With 60 steps it changes 1 dB.',
  'EQ presets':'Ready-made EQ for a style of music. It is added to your own EQ, so a headphone correction keeps working. The line in the graph shows both together. The loudness stays about the same. They are not part of a profile, and Load turns them off. Above 192 kHz a preset needs an equalizer with seven bands or fewer.',
  'Strength':'How much of the effect you hear. Lower is subtler.',
  'Soundstage':'Makes headphones sound wider, or more like speakers in front of you. Click one to hear it. Everyone hears these differently, so try a few with music you know. Off plays the recording as it is, with your EQ.',
  'Strength':'How much of the effect to use. Lower is more subtle.',
  'Lab effects':'Experiments based on measurements of different ears and rooms, plus a few other methods. None is recommended over the main choices.',
  'Level':'Turns this effect down, to match its loudness to the others.',
  'Direct sound':'How much of the sound comes straight from the imitated speakers.',
  'Reflections':'The first echoes from nearby walls.',
  'Reverb':'The room sound that lingers afterwards.',
  'Headset microphone':'On whenever a headset with a microphone is plugged in. Your computer or phone decides which apps can record. Choose 48 kHz there if you can: it is flat up to 20 kHz. 44.1 kHz loses a little of the highest treble.',
  'Microphone gain':'How sensitive the microphone is. 0 dB is the highest. Lower it if your voice distorts.',
  'Digital output':'S/PDIF on the 3.5 mm jack, for a receiver or another DAC. It needs a coaxial adapter. Nobody has tried it on a real receiver yet.',
  'USB Audio':'How the DAC talks to your device. Class 2 supports up to 384 kHz and suits nearly everything. Class 1 is for older devices and stops at 96 kHz.',
  'Match profile levels':'The DAC already plays every EQ about equally loud. This also estimates what the soundstage changes and lowers the louder profiles, so you can compare them fairly. Louder often seems better even when it is not.',
  'Compare or restore a backup':'Shows what differs between a backup and the DAC, and can load the backup into the DAC. By sound this can take up to two minutes. It is much quicker if you tap Read from DAC first, because only the differences are sent.',
  'Reset all settings':'Puts all three profiles and settings back to defaults. This removes each EQ.',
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
