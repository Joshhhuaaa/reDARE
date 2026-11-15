/* Xbox/MS IMA ADPCM block decoder for the inline samples of Xbox MAPS.SM2/LM2
 * (codec 1 on the 0x78-record build). */
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "dare.h"

static const int STEP[89] = {
 7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,
 97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,
 658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,
 3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,
 13899,15289,16818,18500,20350,22385,24623,27086,29794,32767 };
static const int IDX[16] = { -1,-1,-1,-1,2,4,6,8,-1,-1,-1,-1,2,4,6,8 };

static int step_decode(int *vp, int *ix, int d)
{
    int step = STEP[*ix];
    int diff = ((2*(d&7)+1)*step) >> 3;
    *vp += (d&8) ? -diff : diff;
    if (*vp > 32767) *vp = 32767; else if (*vp < -32768) *vp = -32768;
    *ix += IDX[d];
    if (*ix < 0) *ix = 0; else if (*ix > 88) *ix = 88;
    return *vp;
}

/* MS/Xbox IMA ADPCM, blockAlign = 36*channels: a 4-byte seed preamble per channel, then the
 * data dwords round-robin across channels, low nibble first. nframes_max>0 trims to the
 * record's +0x30 (0 keeps all blocks, e.g. MENU). */
int16_t* dare_decode_xbox_ima(const uint8_t *b, size_t n, int channels,
                              size_t nframes_max, int *ns)
{
    *ns = 0;
    if (channels < 1) channels = 1; else if (channels > 2) channels = 2;
    const size_t SUB = 36;
    size_t blockAlign = SUB * (size_t)channels;
    size_t headerBytes = 4 * (size_t)channels;
    size_t dataBytes   = blockAlign - headerBytes;
    size_t perChan     = dataBytes / (size_t)channels;
    size_t FPB         = perChan * 2;
    if (n < blockAlign || FPB == 0) return NULL;
    size_t nblocks   = n / blockAlign;
    size_t maxFrames = nblocks * FPB;
    size_t outFrames = (nframes_max > 0 && nframes_max < maxFrames) ? nframes_max : maxFrames;
    if (outFrames == 0) return NULL;
    int16_t *pcm = (int16_t*)malloc(outFrames * (size_t)channels * sizeof(int16_t));
    if (!pcm) return NULL;
    uint8_t cbuf[2][64];
    size_t fr = 0;
    for (size_t blk = 0; blk < nblocks && fr < outFrames; blk++) {
        const uint8_t *base = b + blk * blockAlign;
        for (int c = 0; c < channels; c++) {
            size_t w = 0;
            for (size_t word = (size_t)c; word * 4 < dataBytes; word += (size_t)channels) {
                memcpy(cbuf[c] + w, base + headerBytes + word * 4, 4);
                w += 4;
            }
        }
        size_t framesThis = FPB;
        if (fr + framesThis > outFrames) framesThis = outFrames - fr;
        for (int c = 0; c < channels; c++) {
            const uint8_t *h = base + (size_t)c * 4;
            int v  = (int16_t)(h[0] | (h[1] << 8));
            int ix = h[2];
            if (ix < 0) ix = 0; else if (ix > 88) ix = 88;
            /* the block's first frame is the header's sample itself; nibbles 0..62 give frames 1..63
             * and the 64th nibble is not played */
            if (framesThis) pcm[fr * (size_t)channels + c] = (int16_t)v;
            for (size_t f = 1; f < framesThis; f++) {
                size_t q = f - 1;
                int byte = cbuf[c][q >> 1];
                int nib  = (q & 1) ? (byte >> 4) : (byte & 0xF);
                int s = step_decode(&v, &ix, nib);
                pcm[(fr + f) * (size_t)channels + c] = (int16_t)s;
            }
        }
        fr += framesThis;
    }
    *ns = (int)(fr * (size_t)channels);
    return pcm;
}

/* Encoder for the layout above (Double Agent v2 Xbox, codec 0), choosing each code through
 * step_decode itself with a two-sample look-ahead so the step index survives transients.
 * Returns 0 and a malloc'd buffer of ceil(frames / 64) x 36 x channels bytes. */
static int ima_pick(int v, int ix, int t0, int t1, int has1)
{
    int best = 0; int64_t be = -1;
    for (int c = 0; c < 16; c++) {
        int v1 = v, x1 = ix; step_decode(&v1, &x1, c);
        int64_t e = (int64_t)(v1 - t0) * (v1 - t0);
        if (has1) {
            int64_t e2 = -1;
            for (int c2 = 0; c2 < 16; c2++) { int v2 = v1, x2 = x1; step_decode(&v2, &x2, c2);
                int64_t f = (int64_t)(v2 - t1) * (v2 - t1); if (e2 < 0 || f < e2) e2 = f; }
            e = e * 2 + e2;              /* the sample itself counts double */
        }
        if (be < 0 || e < be) { be = e; best = c; }
    }
    return best;
}
int dare_encode_xbox_ima(const int16_t *pcm, long frames, int channels, uint8_t **out, size_t *out_n)
{
    *out = NULL; *out_n = 0;
    if (frames <= 0 || channels < 1 || channels > 2) return 1;
    long nblocks = (frames + 63) / 64;
    size_t n = (size_t)nblocks * 36u * (size_t)channels;
    uint8_t *o = (uint8_t *)calloc(n ? n : 1, 1); if (!o) return 1;
    int v[2] = { 0, 0 }, ix[2] = { 0, 0 };
    /* the first block starts from the first sample, at a step that suits the opening */
    for (int c = 0; c < channels; c++) {
        v[c] = pcm[c];
        int d = frames > 1 ? abs(pcm[channels + c] - pcm[c]) : 0, k = 0;
        while (k < 88 && STEP[k] < d) k++;
        ix[c] = k;
    }
    for (long b = 0; b < nblocks; b++) {
        uint8_t *base = o + (size_t)b * 36u * (size_t)channels;
        for (int c = 0; c < channels; c++) {
            uint8_t *h = base + (size_t)c * 4;
            /* the header's sample is the block's first frame, exactly; nibbles 0..62 code frames
             * 1..63 and the 64th is left 0 (the decoder above does not play it) */
            long f0 = b * 64; v[c] = pcm[(f0 < frames ? f0 : frames - 1) * channels + c];
            h[0] = (uint8_t)(v[c] & 0xFF); h[1] = (uint8_t)((v[c] >> 8) & 0xFF); h[2] = (uint8_t)ix[c]; h[3] = 0;
            uint8_t cb[32]; memset(cb, 0, sizeof cb);
            for (int q = 0; q < 63; q++) {
                long fr = f0 + 1 + q;
                int t0 = pcm[(fr < frames ? fr : frames - 1) * channels + c];
                long fr1 = fr + 1; int t1 = pcm[(fr1 < frames ? fr1 : frames - 1) * channels + c];
                int code = ima_pick(v[c], ix[c], t0, t1, q < 62);
                step_decode(&v[c], &ix[c], code);
                cb[q >> 1] |= (uint8_t)((q & 1) ? (code << 4) : code);
            }
            /* round-robin dwords across channels */
            for (int word = 0; word < 8; word++)
                memcpy(base + 4u * (size_t)channels + ((size_t)word * (size_t)channels + (size_t)c) * 4u, cb + word * 4, 4);
        }
    }
    *out = o; *out_n = n; return 0;
}
