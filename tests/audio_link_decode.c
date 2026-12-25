// SPDX-License-Identifier: GPL-3.0-only
/* decode RATE < s32le mono samples holding 24-bit values */
#include "timbre/audio_link.h"
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char **argv)
{
    static struct link l;
    int32_t v[6], s[12];
    size_t got;
    if (argc!=2 || !link_open(&l,(unsigned)atoi(argv[1]))) return 2;
    while ((got=fread(v,sizeof *v,6,stdin))) {
        for (size_t i=0;i<got;i++) s[2*i]=s[2*i+1]=v[i]*256;
        unsigned n=link_feed(&l,s,(unsigned)got);
        for (unsigned i=0;i<n;i++) printf("%02x%s",l.data[i],i+1==n ? "\n" : "");
    }
    fprintf(stderr,"synced %u rejected %u wakes %u state %zu\n",l.synced,l.rejected,l.wakes,sizeof l);
    return 0;
}
