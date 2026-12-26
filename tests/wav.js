// SPDX-License-Identifier: GPL-3.0-only
// A quiet 48 kHz stereo WAV with an unrelated chunk in front.
'use strict';
module.exports=frames=>{
  const wav=Buffer.alloc(54+frames*4);
  wav.write('RIFF'); wav.writeUInt32LE(wav.length-8,4);
  wav.write('WAVEJUNK',8); wav.writeUInt32LE(1,16);
  wav.write('fmt ',22); wav.writeUInt32LE(16,26);
  wav.writeUInt16LE(1,30); wav.writeUInt16LE(2,32);
  wav.writeUInt32LE(48000,34); wav.writeUInt32LE(192000,38);
  wav.writeUInt16LE(4,42); wav.writeUInt16LE(16,44);
  wav.write('data',46); wav.writeUInt32LE(frames*4,50);
  for(let i=0;i<2*frames;i++) wav.writeInt16LE(Math.round(900*Math.sin(i*i*1e-5)),54+2*i);
  return wav;
};
