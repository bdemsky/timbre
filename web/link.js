// SPDX-License-Identifier: Apache-2.0
// Encoder for src/audio_link.c. Returns mono samples at the page's own rate.
function linkCRC(bytes) {
  let crc = 0xffff;
  for (const b of bytes) {
    crc ^= b << 8;
    for (let k = 0; k < 8; k++) crc = (crc & 0x8000 ? crc << 1 ^ 0x1021 : crc << 1) & 0xffff;
  }
  return crc;
}
function linkFrame(bytes) {
  const crc = linkCRC([bytes.length, ...bytes]);
  const word = n => {
    const [a, b, c, d] = [n >> 3 & 1, n >> 2 & 1, n >> 1 & 1, n & 1];
    return [a, b, c, d, a ^ b ^ c, a ^ b ^ d, a ^ c ^ d, b ^ c ^ d];
  };
  const bits = [];
  for (let i = 31; i >= 0; i--) bits.push(0x1acffc1d >>> i & 1);
  bits.push(...word(bytes.length >> 4), ...word(bytes.length & 15));
  const words = [...bytes, crc >> 8, crc & 255].flatMap(b => [word(b >> 4), word(b & 15)]);
  for (let i = 0; i < 8; i++) for (const w of words) bits.push(w[i]);
  return bits;
}
function linkSound(bytes, rate, level) {
  // A long 17 kHz lead wakes the DAC, which listens only now and then.
  const bits = linkFrame(bytes), lead = Math.round(rate * .15), fade = Math.round(rate * .02);
  const count = Math.round(bits.length * .004 * rate);
  // The decoder needs 1 ms per code word before it listens again.
  const pause = Math.round(rate * .002 * (bytes.length + 2));
  const out = new Float32Array(lead + count + fade + pause), end = lead + count + fade;
  let phase = 0;
  for (let i = 0; i < end; i++) {
    const at = Math.floor((i - lead) / rate / .004);
    const bit = at < 0 ? 0 : bits[Math.min(bits.length - 1, at)];
    phase += 2 * Math.PI * (bit ? 18000 : 17000) / rate;
    const edge = Math.min(1, i / fade, (end - 1 - i) / fade); // no clicks
    out[i] = level * edge * Math.sin(phase);
  }
  return out;
}
