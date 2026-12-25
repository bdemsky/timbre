// SPDX-License-Identifier: GPL-3.0-only
#include "string.h"

void *memset(void *out, int byte, size_t n)
{
    unsigned char *p=out;
    while (n--) *p++=(unsigned char)byte;
    return out;
}

void *memcpy(void *restrict out, const void *restrict in, size_t n)
{
    unsigned char *p=out;
    const unsigned char *s=in;
    while (n--) *p++=*s++;
    return out;
}

int memcmp(const void *left, const void *right, size_t n)
{
    const unsigned char *p=left,*q=right;
    for (size_t i=0;i<n;++i)
        if (p[i]!=q[i]) return (int)p[i]-(int)q[i];
    return 0;
}
