/* audio_ring.h -- the preview's sample feed, apart from the device. A loop wraps inside a buffer, so
 * the device never stops between passes. Plain C++ with no Win32, so the seam is tested on any platform. */
#ifndef REDARE_AUDIO_RING_H
#define REDARE_AUDIO_RING_H
#include <stdint.h>
#include <string.h>

struct AudioRing {
    const int16_t *pcm = nullptr;   /* interleaved, owned by the caller */
    long total = 0;                 /* frames */
    int  ch = 1;
    long cursor = 0;                /* the next frame to hand out */
    long loopfrom = -1;             /* -1: play to the end once; else wrap to this frame */
    /* what the device was given, in order: `at` counts frames from the last reset, so a device
     * position maps back to a frame of the clip even across a wrap */
    struct Seg { unsigned long long at; long src, n; };
    enum { NSEG = 64 };
    Seg seg[NSEG]; int nseg = 0;
    unsigned long long queued = 0;

    void start(const int16_t *p, long frames, int channels) { pcm = p; total = frames; ch = channels < 1 ? 1 : channels; reset(0); }
    void reset(long frame) {
        if (frame < 0) frame = 0;
        if (frame > total) frame = total;
        cursor = frame; nseg = 0; queued = 0;
    }
    /* a loop point at or past the end has nothing to repeat: the whole clip repeats instead */
    long wrap_to() const { return (loopfrom >= 0 && loopfrom < total) ? loopfrom : 0; }
    bool exhausted() const { return loopfrom < 0 && cursor >= total; }

    /* up to cap frames into out; 0 when there is nothing left to play */
    long fill(int16_t *out, long cap) {
        long got = 0;
        while (got < cap && total > 0) {
            if (cursor >= total) { if (loopfrom < 0) break; cursor = wrap_to(); }
            long take = total - cursor; if (take > cap - got) take = cap - got;
            memcpy(out + (size_t)got * ch, pcm + (size_t)cursor * ch, (size_t)take * ch * sizeof(int16_t));
            note(queued + (unsigned long long)got, cursor, take);
            cursor += take; got += take;
        }
        queued += (unsigned long long)got;
        return got;
    }
    /* the clip frame playing when the device has played `played` frames since the last reset */
    long position(unsigned long long played) const {
        for (int i = nseg - 1; i >= 0; i--)
            if (played >= seg[i].at) {
                unsigned long long d = played - seg[i].at;
                return d < (unsigned long long)seg[i].n ? seg[i].src + (long)d : seg[i].src + seg[i].n;
            }
        return nseg ? seg[0].src : cursor;
    }
private:
    void note(unsigned long long at, long src, long n) {
        if (nseg == NSEG) { memmove(seg, seg + 1, sizeof(Seg) * (NSEG - 1)); nseg--; }
        seg[nseg].at = at; seg[nseg].src = src; seg[nseg].n = n; nseg++;
    }
};
#endif
