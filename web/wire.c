// SPDX-License-Identifier: Apache-2.0
/* Freestanding OMEL wire primitives for the browser. Report ID is passed
 * separately to WebHID. All offsets below exclude the ID byte. */
typedef unsigned char byte;
#define EXPORT(name) __attribute__((export_name(#name))) unsigned name
static unsigned crc32(const byte *data, unsigned length) {
    unsigned crc = ~0u;
    for (unsigned i = 0; i < length; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((0u - (crc & 1)) & 0xedb88320u);
    }
    return ~crc;
}

EXPORT(checksum)(const byte *data) { return crc32(data, 59); }
EXPORT(settings_crc)(const byte *data) { return crc32(data, 480); }
EXPORT(sector_crc)(const byte *data) { return crc32(data, 4096); }

EXPORT(valid_eq)(const byte *p) {
    if (p[0] > 10 || p[1] > 3 || p[6] > 1 || p[7]) return 0;
    unsigned db = p[2] | p[3] << 8;
    if ((db && db < 65536-6000) || (p[4] | p[5] << 8) > 5000) return 0;
    for (unsigned i = 0; i < 10; ++i) {
        const byte *b = p + 8 + i*6;
        unsigned hz = b[0] | b[1] << 8, q = b[2] | b[3] << 8;
        unsigned gain = b[4] | b[5] << 8;
        if (i >= p[0]) {
            if (hz | q | gain) return 0;
            continue;
        }
        if (hz & q & 0x8000) return 0;
        hz &= 32767;
        q &= 32767;
        if (hz < 20 || hz > 20000 || q < 100 || q > 20000 ||
            (gain > 1800 && gain < 65536-1800)) return 0;
    }
    return 1;
}

/* Read-only RMS analysis for the standalone controller. Each band has
 * five normalized biquad coefficients followed by two states per ear.
 * The caller retains those states between chunks of the same file. */
__attribute__((export_name("stereo_energy")))
double stereo_energy(const short *pcm, unsigned frames, double *bands, unsigned count)
{
    if (frames>8192 || count>10) return -1;
    double energy=0;
    for (unsigned i=0;i<frames;++i) {
        double l=pcm[2*i], r=pcm[2*i+1];
        for (unsigned j=0;j<count;++j) {
            double *b=bands+9*j;
            double x=b[0]*l+b[5], y=b[0]*r+b[7];
            b[5]=b[1]*l-b[3]*x+b[6];
            b[6]=b[2]*l-b[4]*x;
            b[7]=b[1]*r-b[3]*y+b[8];
            b[8]=b[2]*r-b[4]*y;
            l=x;
            r=y;
        }
        energy+=l*l+r*r;
    }
    return energy;
}

/* OMEL 28 payload only. Queries may carry a previous switch token.
 * A switch acceptance never carries one. */
EXPORT(valid_uac)(const byte *p, unsigned current, unsigned requested) {
    if ((current!=1 && current!=2) || requested>2 ||
        p[0]!=current || p[1]!=requested || p[2]!=1 ||
        p[3]!=(requested && requested!=current)) return 0;
    for (unsigned i=requested ? 4 : 12; i<34; ++i)
        if (p[i]) return 0;
    return 1;
}

/* Journal replies carry generation, brightness, selected startup slot,
 * state and reason (enum journal_state, journal_reason). */
EXPORT(valid_journal)(const byte *p) {
    if (p[4]>100 || !p[5] || p[5]>3 || !p[6] || p[6]>4 || p[7]>5) return 0;
    for (unsigned i=8;i<34;++i) if (p[i]) return 0;
    return 1;
}
