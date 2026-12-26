// SPDX-License-Identifier: Apache-2.0
/* Opt-in OMEL macOS bridge */
#include <IOKit/hid/IOHIDManager.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint8_t buf[128], reply[64];
static int ready;
static uint8_t q[64];
static unsigned uac = 2;
static bool matches(const uint8_t *p)
{
    return !memcmp(p, q, 8) && p[8] == q[8]+128 && !memcmp(p+9, q+9, 8) &&
           (q[8] == 1 || !memcmp(p+17, q+17, 3));
}
static void got(void *ctx, IOReturn rc, void *s, IOHIDReportType type, uint32_t id, uint8_t *p,
                CFIndex len)
{
    if (!rc && id == 7 && len == 64 && p[0] == 7 && matches(p)) {
        memcpy(reply, p, 64);
        ready = 1;
    }
}
static bool readable(void)
{
    /* What plays, and whether it was saved. */
    if (q[8] == 15 && !memcmp(q + 26, (uint8_t[34]){2,'K','E','E','P'}, 34))
        return true;
    if (memcmp(q + 26, (uint8_t[34]){0}, 34))
        return false;
    switch (q[8]) {
    case 1: case 2: case 6: case 8: case 9: case 13: case 15: case 16:
    case 17: case 19: case 20: case 21: case 23:
        return true;
    case 24:
        if (q[19] >= 96 && q[19] <= 120)
            return q[18] == 1 && !memcmp(q+20, (uint8_t[4]){0}, 4);
        return q[19] != 3 && q[19] != 4 && q[19] <= 95;
    default:
        return false;
    }
}

static bool writable(void)
{
    if (!q[17] || q[18] < 1 || q[18] > 3 || q[24] != uac || (q[19] && q[8] != 3))
        return false;
    switch (q[8]) {
    case 3: return q[19] <= 2; /* staging */
    case 4: case 12: return !memcmp(q+26, (uint8_t[34]){0}, 34);
    case 14: {
        /* Exactly one volatile preference. Never authorize unmute. */
        unsigned offset, limit;
        switch (q[26]) {
        case 2: return q[18] == 1 && !memcmp(q+27, (uint8_t[33]){0,1}, 33);
        case 1: offset = 27; limit = 120; break;
        case 4: offset = 29; limit = 100; break;
        case 8: offset = 30; limit = 1; break;
        case 16: offset = 31; limit = 1; break;
        case 32: offset = 32; limit = 4; break;
        case 64: offset = 33; limit = 1; break;
        default: return false;
        }
        for (unsigned i = 27; i < 60; ++i)
            if (q[i] > (i == offset ? limit : 0))
                return false;
        return q[18] == 1;
    }
    case 18: /* All three expected revisions, no storage operation. */
        return q[18] == 1 && !memcmp(q+26, "DEFAULTS", 8) &&
               !memcmp(q+34, q+20, 4) && !memcmp(q+46, (uint8_t[14]){0}, 14);
    case 16: {
        unsigned mask = q[26] | ((unsigned)q[27] << 8);
        if (mask == 512)
            return q[18] == 1 && q[37] <= 7 && !memcmp(q+28, (uint8_t[9]){0}, 9)
                   && !memcmp(q+38, (uint8_t[22]){0}, 22);
        return q[18] == 1 && mask && mask <= 256 && !(mask & (mask - 1));
    }
    case 15:
        if (!memcmp(q+26, (uint8_t[34]){2,'K','E','E','P',1}, 34))
            return true;
        /* fall through */
    case 19: case 21: case 23: return q[26] == 1;
    default: return false;
    }
}

int main(int argc, char **argv)
{
    bool save = argc == 2 && !strcmp(argv[1], "--save");
    bool journal = save || (argc == 2 && !strcmp(argv[1], "--journal"));
    bool authorized = false, saved = false, idle = false;
    unsigned sequence = 0;
    uint8_t slot = 0, brightness = 0, revision[4] = {0}, generation[4] = {0};
    bool edits = argc == 2 && !strcmp(argv[1], "--volatile");
    bool download = (argc == 2 || argc == 3) && !strcmp(argv[1], "--enter-rom");
    bool classes = argc == 3 && (!strcmp(argv[1],"--uac-0") ||
                   !strcmp(argv[1],"--uac-1") || !strcmp(argv[1],"--uac-2"));
    unsigned target = classes ? argv[1][6]-'0' : 0;
    bool digital = argc == 2 && (!strcmp(argv[1],"--spdif-0") ||
                   !strcmp(argv[1],"--spdif-1") || !strcmp(argv[1],"--spdif-2"));
    unsigned route = digital ? argv[1][8]-'0' : 0;
    bool routed = false, probed = false, fresh = false;
    if (argc != 1 && !edits && !download && !classes && !digital && !journal)
        return 4;
    bool editor = false, capture = false, adaptive_rom = false;
    uint8_t token[8] = {0};
    IOHIDManagerRef m = IOHIDManagerCreate(NULL, 0);
    if (!m)
        return 1;
    CFMutableArrayRef filters = CFArrayCreateMutable(NULL, 2, &kCFTypeArrayCallBacks);
    if (!filters)
        return 1;
    int vendor = 0x2972;
    const void *keys[] = {CFSTR("VendorID"), CFSTR("ProductID")};
    for (int product = 0x126; product <= 0x127; ++product) {
        const void *vals[] = {CFNumberCreate(NULL, kCFNumberIntType, &vendor),
                              CFNumberCreate(NULL, kCFNumberIntType, &product)};
        if (!vals[0] || !vals[1])
            return 1;
        CFDictionaryRef match = CFDictionaryCreate(NULL, keys, vals, 2,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (!match)
            return 1;
        CFArrayAppendValue(filters, match);
        CFRelease(match);
        CFRelease(vals[0]);
        CFRelease(vals[1]);
    }
    IOHIDManagerSetDeviceMatchingMultiple(m, filters);
    CFRelease(filters);
    CFSetRef set = IOHIDManagerCopyDevices(m);
    if (!set || CFSetGetCount(set) > 16 || !CFSetGetCount(set))
        return 1;
    const void *dev[16];
    CFSetGetValues(set, dev);
    IOHIDDeviceRef d = NULL;
    for (int i = 0; i < CFSetGetCount(set); i++) {
        IOHIDDeviceRef t = (IOHIDDeviceRef)dev[i];
        if (IOHIDDeviceConformsTo(t, 0xff00, 1)) {
            if (d)
                return 2;
            d = t;
        }
    }
    if (!d)
        return 3;
    int pid = 0;
    CFTypeRef productID = IOHIDDeviceGetProperty(d, CFSTR("ProductID"));
    if (!productID || CFGetTypeID(productID) != CFNumberGetTypeID() ||
        !CFNumberGetValue((CFNumberRef)productID, kCFNumberIntType, &pid) ||
        (pid != 0x126 && pid != 0x127))
        return 2;
    uac = pid == 0x127 ? 1 : 2;
    if ((download || classes) && argc == 3) {
        char *end;
        unsigned long port = strtoul(argv[2], &end, 10);
        int32_t value = 0;
        CFTypeRef location = IOHIDDeviceGetProperty(d, CFSTR("LocationID"));
        if (*end || !port || port > UINT32_MAX || !location ||
            CFGetTypeID(location) != CFNumberGetTypeID() ||
            !CFNumberGetValue((CFNumberRef)location, kCFNumberSInt32Type, &value) ||
            (uint32_t)value != port)
            return 2;
    }
    if (IOHIDDeviceOpen(d, 0))
        return 3;
    IOHIDDeviceScheduleWithRunLoop(d, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    IOHIDDeviceRegisterInputReportCallback(d, buf, sizeof buf, got, NULL);
    puts(uac == 1 ? "uac-1" : "ready");
    fflush(stdout);
    while (fread(q, 1, 64, stdin) == 64) {
        if (memcmp(q, "\007OMEL\0\0\001", 8) || q[25] || q[24] != (q[8] == 1 ? 0 : uac))
            return 4;
        bool enter = download && editor && (uac == 2 || adaptive_rom) && q[8] == 25 && !memcmp(q+9, token, 8) &&
                     !memcmp(q+17, (uint8_t[]){1,1,0,0,0,0,0,uac,0}, 9) &&
                     (!memcmp(q+26, "MELODY-ROM", 10) || !memcmp(q+26, "MELODY-RUN", 10)) && !memcmp(q+36, (uint8_t[24]){0}, 24);
        bool mic = capture && q[8] == 27 && !memcmp(q+9,token,8) &&
                   q[17] && q[18] == 1 && !q[19] &&
                   ((!memcmp(q+20, (uint8_t[4]){0}, 4) && !memcmp(q+26, (uint8_t[34]){0}, 34)) ||
                    (edits && ((!memcmp(q+26,"MIC",3) && q[29] <= 1) ||
                               (!memcmp(q+26,"MGL",3) && q[29] <= 16)) &&
                     !memcmp(q+30, (uint8_t[30]){0},30)));
        bool mode = classes && editor && q[8] == 28 && !memcmp(q+9,token,8) &&
                    q[17] && !memcmp(q+18,(uint8_t[6]){1},6) &&
                    !memcmp(q+26,"TIMBRE-UAC",10) && !memcmp(q+37,(uint8_t[23]){0},23) &&
                    (!q[36] || (probed && fresh && q[17]==1 && q[36]==target && target!=uac));
        bool changing = mode && q[36];
        bool coax = digital && editor && q[8] == 29 && !memcmp(q+9,token,8) &&
                    q[17] && !memcmp(q+18,(uint8_t[6]){1},6) &&
                    !memcmp(q+26,"TIMBRE-SPDIF",12) && !memcmp(q+39,(uint8_t[21]){0},21) &&
                    (!q[38] || (probed && fresh && !routed && q[17]==1 && q[38]==route));
        bool selecting = coax && q[38];
        /* One preflight, one optional commit, one readback. Only permit
         * values directly observed in this session. No retries on commit. */
        bool commit = journal && q[8] == 10;
        if (journal && q[8] != 1) {
            if (!authorized || memcmp(q+9,token,8) || q[17]!=sequence || q[19] ||
                q[18]!=(sequence<=2 ? 1 : slot) ||
                (sequence!=1 && sequence!=3 && memcmp(q+20,revision,4)) ||
                (!commit && memcmp(q+26,(uint8_t[34]){0},34)))
                return 4;
            switch (sequence) {
            case 1: case 3: if (q[8]!=6) return 4; break;
            case 2: if (q[8]!=13) return 4; break;
            case 4: if (q[8]!=11) return 4; break;
            case 5:
                if (!commit || !save || !idle || saved || memcmp(q+26,generation,4) ||
                    brightness!=q[30] || memcmp(q+31,(uint8_t[29]){0},29)) return 4;
                saved = true;
                break;
            default: if (q[8]!=11) return 4; /* poll until written */
            }
        } else if (!coax && !mode && !mic && !enter && !readable() && !(edits && editor && !memcmp(q+9, token, 8) && writable()))
            return 4;
        ready = 0;
        /* One identical retry within OMEL's two-second response cache.
         * Never open another connection or mint a new sequence for a retry. */
        for (unsigned attempt = 0; !ready && attempt < ((enter || changing || selecting || commit) ? 1u : 2u); ++attempt) {
            if (IOHIDDeviceSetReport(d, kIOHIDReportTypeOutput, 7, q, 64))
                return 5;
            for (int i = 0; !ready && i < 50; i++)
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, .01, true);
        }
        if (!ready)
            return 6;
        if (selecting) routed = true;
        if (coax && !selecting)
            probed = !memcmp(reply+20,(uint8_t[12]){0,0,0,0,uac,0,1,route==1,0,0,1,0},12) &&
                     !memcmp(reply+32,(uint8_t[28]){0},28);
        if (mode && !changing)
            probed = !memcmp(reply+20,(uint8_t[10]){0,0,0,0,uac,0,uac,0,1},10) &&
                     !memcmp(reply+38,(uint8_t[22]){0},22);
        fresh = q[8] == 1 && memcmp(token,q+9,8);
        if (q[8] == 1) {
            adaptive_rom = uac == 1 && (reply[20] == 152 || reply[20] == 184);
            editor = !memcmp(reply+17, (uint8_t[]){0,1,0}, 3) &&
                     (adaptive_rom || (reply[20] & ~64u) == 24 || (reply[20] & ~64u) == 56) &&
                     !memcmp(reply+21, (uint8_t[39]){0}, 39);
            authorized = journal && editor && (reply[20] & 32u);
            sequence = 1;
            capture = editor && (reply[20] & 64u);
            memcpy(token, reply+9, 8);
        }
        if (journal && q[8]!=1) {
            if (reply[24]!=uac || reply[25]) authorized = false;
            if (sequence==1 || sequence==3) {
                idle = (sequence==1 || idle) && reply[26]==1;
                memcpy(revision,reply+20,4);
            } else if (memcmp(reply+20,revision,4)) authorized = false;
            if (sequence==2) {
                slot = reply[26];
                brightness = reply[29];
                if (!slot || slot>3 || brightness>100) authorized = false;
            }
            if (sequence==4) memcpy(generation,reply+26,4);
            ++sequence;
        }
        fwrite(reply, 1, 64, stdout);
        fflush(stdout);
        if (enter || changing) break;
    }
    IOHIDDeviceClose(d, 0);
    return 0;
}
