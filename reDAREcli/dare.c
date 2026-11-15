/* reDARE -- core: codec sniff, generic file decode, WAV writer, cleanup. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include "dare.h"

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}

static DareLogFn g_logfn; static void *g_loguser;
void dare_log_set(DareLogFn fn, void *user){ g_logfn=fn; g_loguser=user; }
void dare_log(int level, const char *fmt, ...)
{
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (g_logfn) { g_logfn(level, buf, g_loguser); return; }
    FILE *o = level ? stderr : stdout;
    fputs(buf, o);
    if (!level) fflush(o);
}

int dare_sniff(const uint8_t *d, size_t n)
{
    if (n < 4) return DARE_CODEC_UNKNOWN;
    uint32_t v = rd32(d);
    if (v == 8) return DARE_CODEC_ADPCM8;
    if (v == 7) return DARE_CONTAINER_SM;
    if (v == 2) return DARE_CONTAINER_SS;
    if (d[0] == 3 || d[0] == 5 || d[0] == 6) return DARE_CODEC_IMA;
    return DARE_CODEC_UNKNOWN;
}

static void wr32(FILE *f, uint32_t v){ fputc(v&255,f); fputc((v>>8)&255,f); fputc((v>>16)&255,f); fputc((v>>24)&255,f); }
static void wr16(FILE *f, uint16_t v){ fputc(v&255,f); fputc((v>>8)&255,f); }

int dare_write_wav(const char *path, const int16_t *pcm, size_t nsamp,
                   int channels, int rate)
{
    FILE *o = fopen(path, "wb");
    if (!o) return 1;
    uint32_t dsz = (uint32_t)(nsamp * 2);
    wr32(o, 0x46464952u);                 /* "RIFF" */
    wr32(o, 36 + dsz);
    wr32(o, 0x45564157u);                 /* "WAVE" */
    wr32(o, 0x20746d66u);                 /* "fmt " */
    wr32(o, 16);
    wr16(o, 1);                           /* PCM */
    wr16(o, (uint16_t)channels);
    wr32(o, (uint32_t)rate);
    wr32(o, (uint32_t)(rate * channels * 2));
    wr16(o, (uint16_t)(channels * 2));
    wr16(o, 16);
    wr32(o, 0x61746164u);                 /* "data" */
    wr32(o, dsz);
    fwrite(pcm, 2, nsamp, o);
    fclose(o);
    return 0;
}

/* The block size is not in the record: ATRAC3 codes 1024 sample frames per block, so it falls out
 * of n and frames. A block narrower than 152 bytes per channel is the joint-stereo mode, and
 * declaring that wrongly makes a decoder reject the stream. */
int dare_write_at3(const char *path, const unsigned char *d, uint32_t n,
                   int ch, int rate, uint32_t frames)
{
    if (ch < 1 || ch > 2) ch = 1;
    uint32_t blocks = (frames >= 1024) ? frames/1024 : 0;
    uint32_t ba = (blocks && n/blocks) ? n/blocks : (uint32_t)(152*ch);
    uint16_t joint = (ba != (uint32_t)(152*ch));
    FILE *o = fopen(path, "wb");
    if (!o) return 1;
    wr32(o, 0x46464952u);                 /* "RIFF" */
    wr32(o, 20 + 32 + 8 + n);
    wr32(o, 0x45564157u);                 /* "WAVE" */
    wr32(o, 0x20746d66u);                 /* "fmt " */
    wr32(o, 32);
    wr16(o, 0x0270);                      /* WAVE_FORMAT_SONY_SCX */
    wr16(o, (uint16_t)ch);
    wr32(o, (uint32_t)rate);
    wr32(o, (uint32_t)((uint64_t)ba * (uint32_t)rate / 1024));
    wr16(o, (uint16_t)ba);
    wr16(o, 0);
    wr16(o, 14);                          /* cbSize */
    wr16(o, 1); wr16(o, 0x0800); wr16(o, 0);
    wr16(o, joint);
    wr16(o, 0); wr16(o, 1); wr16(o, 0);
    wr32(o, 0x61746164u);                 /* "data" */
    wr32(o, n);
    fwrite(d, 1, n, o);
    fclose(o);
    return 0;
}

int dare_decode_file(const char *path, int rate_override, DareResult *res)
{
    memset(res, 0, sizeof(*res));
    FILE *f = fopen(path, "rb");
    if (!f) return 1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return 1; }
    uint8_t *d = (uint8_t*)malloc((size_t)n);
    if (!d) { fclose(f); return 2; }
    if (fread(d, 1, (size_t)n, f) != (size_t)n) { free(d); fclose(f); return 3; }
    fclose(f);

    int codec = dare_sniff(d, (size_t)n);
    int rc;
    if (codec == DARE_CODEC_ADPCM8) {
        rc = codec8_decode_each(d, (size_t)n, &res->banks, &res->count);
        res->codec = DARE_CODEC_ADPCM8;
    } else if (codec == DARE_CODEC_IMA) {
        /* type-3 banks store no rate; 36000 is the MAPS index rate for these */
        res->codec = DARE_CODEC_IMA;
        if (dare_is_ubi_v(d, (long)n)) {
            rc = dare_decode_ubi_v_each(d, (long)n, &res->banks, &res->count);
            int sr = rate_override > 0 ? rate_override : 36000;
            for (int i = 0; i < res->count; i++) res->banks[i].sample_rate = sr;
            if (rc) { dare_free_banks(res->banks, res->count); res->banks = NULL; res->count = 0; }
        } else {
            rc = 11;
        }
    } else {
        res->codec = codec;     /* container or unknown: the caller dispatches */
        rc = 10;
    }
    free(d);
    return rc;
}

void dare_free_banks(DareBank *banks, int count)
{
    if (!banks) return;
    for (int i = 0; i < count; i++) free(banks[i].pcm);
    free(banks);
}

void dare_free(DareResult *res)
{
    if (!res) return;
    dare_free_banks(res->banks, res->count);
    res->banks = NULL; res->count = 0;
}
