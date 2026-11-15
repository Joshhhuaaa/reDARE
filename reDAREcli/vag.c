/* vag.c -- Sony PS-ADPCM ("VAG"): 16-byte blocks of 28 samples, and for stereo one block per
 * channel in turn. Double Agent's PS3 codec 2. */
#include <stdlib.h>
#include <stdint.h>
#include <stddef.h>
#include "dare.h"

static const int vag_f[5][2] = { {0,0}, {60,0}, {115,-52}, {98,-55}, {122,-60} };

int16_t* dare_decode_ps_adpcm(const uint8_t *b, size_t n, int channels, int *ns)
{
    int ch = (channels==2) ? 2 : 1;
    size_t blocks = n/16;
    blocks -= blocks % (size_t)ch;
    if(!blocks) return NULL;
    size_t tot = blocks*28;
    int16_t *out = (int16_t*)malloc(tot*sizeof(int16_t));
    if(!out) return NULL;
    for(int c=0;c<ch;c++){
        int h1=0, h2=0;
        size_t w=(size_t)c;
        for(size_t k=(size_t)c; k<blocks; k+=(size_t)ch){
            const uint8_t *p=b+k*16;
            int pr=p[0]>>4, sh=p[0]&0x0F;
            if(pr>4) pr=0;
            if(sh>12) sh=9;         /* the shift is 0..12; nothing in the corpus exceeds it */
            int f0=vag_f[pr][0], f1=vag_f[pr][1];
            for(int j=2;j<16;j++)
                for(int half=0; half<2; half++){
                    int s=(half ? (p[j]>>4) : (p[j]&0x0F)) << 12;
                    if(s & 0x8000) s -= 0x10000;
                    s >>= sh;
                    int v = s + ((h1*f0 + h2*f1 + 32) >> 6);
                    if(v>32767) v=32767; else if(v<-32768) v=-32768;
                    out[w]=(int16_t)v; w+=(size_t)ch;
                    h2=h1; h1=v;
                }
        }
    }
    *ns=(int)tot;
    return out;
}
