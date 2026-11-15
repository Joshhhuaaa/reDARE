/* Double Agent (Xbox 360) walker: MAPS.SM4 / <lang>\MAPS.LM4 with the co-located STREAM.SS4 / .LS4.
 * The index is big-endian; codec headers keep their own endianness. XMA2 is wrapped as RIFF .xma. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#ifdef _WIN32
  #include <direct.h>
  #define MKDIR(p) _mkdir(p)
  #define PATHSEP '\\'
#else
  #include <sys/stat.h>
  #include <sys/types.h>
  #define MKDIR(p) mkdir((p),0777)
  #define PATHSEP '/'
#endif

#define SCDA_MAGIC        0x00180006u   /* u32 @0 of MAPS.SM4/LM4          */
#define SCDA_DESC_STRIDE  0x34          /* map descriptor (PC 0x30, PS3 0x34) */
#define SCDA_REC_STRIDE   0x78          /* resource record (PC 0x80, Xbox1 0x78) */
#define SCDA_EVT_STRIDE   0x68          /* event/group record (SC1 0x58)    */
#define SCDA_XMA_BLOCK    2048          /* XMA2 packet size                 */
#define SCDA_IDX_MASK     0x0FFFFFFFu   /* table-B record index mask        */

/* map descriptor */
#define MD_OFFSET 0x08
#define MD_SIZE   0x0C
#define MD_NAME   0x10   /* 36 bytes */

/* per-map block header */
#define MB_ID      0x00
#define MB_EVTOFF  0x04
#define MB_EVTCNT  0x08
#define MB_RESOFF  0x0C
#define MB_RESCNT  0x10
#define MB_NODEOFF 0x14
#define MB_NODECNT 0x18
#define MB_TBLOFF  0x1C
#define MB_NODESZ  0x28

/* resource record (block-relative) */
#define RR_ID      0x00
#define RR_ETYPE   0x04   /* 1 = SAMPLE */
#define RR_DSIZE   0x08
#define RR_VOLUME  0x14
#define RR_FRAMESA 0x40
#define RR_PCMSZA  0x44
#define RR_FRAMESB 0x48
#define RR_PCMSZB  0x4C
#define RR_BYTERATE 0x50
#define RR_FREQ    0x54
#define RR_BITS    0x58
#define RR_CHANS   0x5C
#define RR_CHMASK  0x60
#define RR_ZIP     0x74

#define ETYPE_SAMPLE 1

static uint32_t be32(const unsigned char *p){
    return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
}
static uint32_t le32(const unsigned char *p){
    return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}
static void put16le(unsigned char *p, uint16_t v){ p[0]=(unsigned char)v; p[1]=(unsigned char)(v>>8); }
static void put32le(unsigned char *p, uint32_t v){
    p[0]=(unsigned char)v; p[1]=(unsigned char)(v>>8); p[2]=(unsigned char)(v>>16); p[3]=(unsigned char)(v>>24);
}

static unsigned char *slurp(const char *path, size_t *len){
    FILE *f = fopen(path,"rb");
    if(!f) return NULL;
    fseek(f,0,SEEK_END); long n = ftell(f); fseek(f,0,SEEK_SET);
    if(n < 0){ fclose(f); return NULL; }
    unsigned char *b = (unsigned char*)malloc((size_t)n?(size_t)n:1);
    if(!b){ fclose(f); return NULL; }
    if(n && fread(b,1,(size_t)n,f)!=(size_t)n){ free(b); fclose(f); return NULL; }
    fclose(f); *len=(size_t)n; return b;
}

static const int UV_STEP[89] = {
    7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,
    88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,
    544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,
    2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,
    10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767
};
static const int UV_IDX[8] = { -1,-1,-1,-1,2,4,6,8 };

typedef struct { int pred, index; } uv_state;

static int uv_step(uv_state *s, int code){
    int st = UV_STEP[s->index];
    int diff = ((2*(code&7)+1) * st) >> 3;
    s->pred += (code & 8) ? -diff : diff;
    if(s->pred >  32767) s->pred =  32767;
    if(s->pred < -32768) s->pred = -32768;
    s->index += UV_IDX[code & 7];
    if(s->index < 0)  s->index = 0;
    if(s->index > 88) s->index = 88;
    return s->pred;
}

typedef struct {
    int type, hdr, stereo, nes;
    int ls, li, rs, ri;
    float gain;
} uv_hdr;

/* type 3 stores its 16-bit header fields big-endian; types 5/6 little-endian. */
static int uv_parse(const unsigned char *b, size_t n, uv_hdr *h){
    if(n < 28) return 0;
    int t = b[0];
    if(t!=3 && t!=5 && t!=6) return 0;
    if(b[1]) return 0;
    if(b[0x0D]) return 0;
    if(b[0x0C] > 1) return 0;
    int be = (t==3);
    #define R16(o) (be ? (int16_t)((b[o]<<8)|b[(o)+1]) : (int16_t)(b[o]|(b[(o)+1]<<8)))
    #define U16(o) (be ? (uint16_t)((b[o]<<8)|b[(o)+1]) : (uint16_t)(b[o]|(b[(o)+1]<<8)))
    h->type   = t;
    h->hdr    = (t==6) ? 36 : 28;
    h->stereo = b[0x0C] == 1;
    h->nes    = U16(0x0E);
    h->ls     = R16(0x10); h->li = b[0x12];
    h->rs     = R16(0x14); h->ri = b[0x16];
    #undef R16
    #undef U16
    { uint32_t g = le32(b+4); float f; memcpy(&f,&g,4); h->gain = f; }
    if(h->nes > 64) return 0;
    if(h->li > 88 || h->ri > 88) return 0;
    if(!(h->gain > 1e-4f && h->gain < 1e5f)) return 0;
    return 1;
}

/* *nsamp = total interleaved sample count, *nch = channels */
static int16_t *uv_decode(const unsigned char *b, size_t n, int *nsamp, int *nch){
    uv_hdr h;
    if(!uv_parse(b,n,&h)) return NULL;
    int ch = h.stereo ? 2 : 1;
    size_t p = (size_t)h.hdr;
    size_t lead = (size_t)h.nes * (size_t)ch;
    if(p + lead*2 > n) return NULL;
    size_t body = n - (p + lead*2);
    size_t cap  = lead + body*2;
    int16_t *out = (int16_t*)malloc(cap*2 + 2);
    if(!out) return NULL;
    size_t o = 0;
    int be = (h.type==3);
    for(size_t i=0;i<lead;i++){
        out[o++] = be ? (int16_t)((b[p]<<8)|b[p+1]) : (int16_t)(b[p]|(b[p+1]<<8));
        p += 2;
    }
    if(h.stereo){
        uv_state L={h.ls,h.li}, R={h.rs,h.ri};
        for(; p<n; p++){
            out[o++] = (int16_t)uv_step(&L, b[p]>>4);
            out[o++] = (int16_t)uv_step(&R, b[p]&15);
        }
    } else {
        uv_state L={h.ls,h.li};
        for(; p<n; p++){
            out[o++] = (int16_t)uv_step(&L, b[p]>>4);
            out[o++] = (int16_t)uv_step(&L, b[p]&15);
        }
    }
    *nsamp = (int)o; *nch = ch;
    return out;
}

static int write_wav(const char *path, const int16_t *s, int nsamp, int ch, int rate){
    FILE *f = fopen(path,"wb");
    if(!f) return 0;
    uint32_t dsz = (uint32_t)nsamp*2;
    unsigned char h[44];
    memcpy(h,"RIFF",4);            put32le(h+4, 36+dsz);
    memcpy(h+8,"WAVEfmt ",8);      put32le(h+16,16);
    put16le(h+20,1);               put16le(h+22,(uint16_t)ch);
    put32le(h+24,(uint32_t)rate);  put32le(h+28,(uint32_t)(rate*ch*2));
    put16le(h+32,(uint16_t)(ch*2));put16le(h+34,16);
    memcpy(h+36,"data",4);         put32le(h+40,dsz);
    fwrite(h,1,44,f);
    fwrite(s,2,(size_t)nsamp,f);
    fclose(f);
    return 1;
}

/* RIFF wrapper with XMA2WAVEFORMATEX (wFormatTag 0x0166, cbSize 34) */
int dare_write_xma(const char *path, const unsigned char *d, uint32_t n,
                   int ch, int rate, uint32_t frames){
    FILE *f = fopen(path,"wb");
    if(!f) return 0;
    uint32_t blocks = (n + SCDA_XMA_BLOCK - 1) / SCDA_XMA_BLOCK;
    unsigned char fmt[18+34];
    put16le(fmt+0,0x0166);                 /* wFormatTag = WAVE_FORMAT_XMA2  */
    put16le(fmt+2,(uint16_t)ch);
    put32le(fmt+4,(uint32_t)rate);
    put32le(fmt+8,(uint32_t)(rate*ch*2));
    put16le(fmt+12,2);                     /* nBlockAlign                    */
    put16le(fmt+14,16);
    put16le(fmt+16,34);                    /* cbSize                         */
    unsigned char *x = fmt+18;
    put16le(x+0, 1);                       /* NumStreams                     */
    put32le(x+2, ch==2?3u:4u);             /* ChannelMask                    */
    put32le(x+6, frames);                  /* SamplesEncoded                 */
    put32le(x+10, blocks*SCDA_XMA_BLOCK);  /* BytesPerBlock                  */
    put32le(x+14, 0);                      /* PlayBegin                      */
    put32le(x+18, frames);                 /* PlayLength                     */
    put32le(x+22, 0);                      /* LoopBegin                      */
    put32le(x+26, 0);                      /* LoopLength                     */
    x[30]=0;                               /* LoopCount                      */
    x[31]=4;                               /* EncoderVersion                 */
    put16le(x+32,(uint16_t)blocks);        /* BlockCount                     */
    unsigned char hdr[12];
    memcpy(hdr,"RIFF",4);
    put32le(hdr+4, 4 + (8+sizeof fmt) + (8+n));
    memcpy(hdr+8,"WAVE",4);
    fwrite(hdr,1,12,f);
    fwrite("fmt ",1,4,f); { unsigned char t[4]; put32le(t,(uint32_t)sizeof fmt); fwrite(t,1,4,f); }
    fwrite(fmt,1,sizeof fmt,f);
    fwrite("data",1,4,f); { unsigned char t[4]; put32le(t,n); fwrite(t,1,4,f); }
    fwrite(d,1,n,f);
    fclose(f);
    return 1;
}

typedef struct { uint32_t id; uint32_t off; } id_off;

static void join(char *dst, size_t cap, const char *a, const char *b){
    snprintf(dst,cap,"%s%c%s",a,PATHSEP,b);
}

int dare_extract_map_scda(const char *maps_path, const char *out_dir){
    size_t mlen; unsigned char *m = slurp(maps_path,&mlen);
    if(!m){ fprintf(stderr,"scda: cannot read %s\n",maps_path); return 0; }
    if(mlen < 12 || be32(m) != SCDA_MAGIC){
        fprintf(stderr,"scda: %s is not a SCDA MAPS bigfile (magic %08x)\n",maps_path,mlen>=4?be32(m):0);
        free(m); return 0;
    }
    /* locate the co-located STREAM megafile */
    char dir[1024]; snprintf(dir,sizeof dir,"%s",maps_path);
    char *sl = strrchr(dir,'/');
#ifdef _WIN32
    { char *b2 = strrchr(dir,'\\'); if(b2 > sl) sl = b2; }
#endif
    const char *base = sl ? sl+1 : dir;
    int is_voice = (strstr(base,".LM4") != NULL) || (strstr(base,".lm4") != NULL);
    if(sl) *sl = 0; else strcpy(dir,".");
    char spath[1200];
    join(spath,sizeof spath,dir, is_voice ? "STREAM.LS4" : "STREAM.SS4");
    size_t slen=0; unsigned char *sbuf = slurp(spath,&slen);

    uint32_t descOff = be32(m+4), nmaps = be32(m+8);
    MKDIR(out_dir);
    char mpath[1200];
    join(mpath,sizeof mpath,out_dir,"manifest.tsv");
    FILE *man = fopen(mpath,"wb");
    if(man) fprintf(man,"map\trec\tid\tcodec\tchannels\trate\tframes\tdatasize\tsource\toffset\tfile\n");

    /* STREAM cursor: untabled samples, map order then record order, deduped by Id */
    id_off *seen = (id_off*)calloc(65536,sizeof(id_off)); size_t nseen=0;
    uint32_t scursor = 0;
    int n_xma=0, n_uv=0, n_fail=0;

    for(uint32_t mi=0; mi<nmaps; mi++){
        const unsigned char *md = m + descOff + (size_t)mi*SCDA_DESC_STRIDE;
        uint32_t boff = be32(md+MD_OFFSET), bsize = be32(md+MD_SIZE);
        char mapname[40]; memcpy(mapname, md+MD_NAME, 36); mapname[36]=0;
        for(char *c=mapname;*c;c++) if(*c=='/'||*c=='\\'||*c==':') *c='_';
        if(boff+bsize > mlen) continue;
        const unsigned char *blk = m + boff;
        uint32_t resOff = be32(blk+MB_RESOFF), resCnt = be32(blk+MB_RESCNT);
        uint32_t tblOff = be32(blk+MB_TBLOFF);
        uint32_t dataStart = boff + bsize;
        uint32_t dataEnd   = (mi+1 < nmaps)
            ? be32(m + descOff + (size_t)(mi+1)*SCDA_DESC_STRIDE + MD_OFFSET)
            : (uint32_t)mlen;

        /* table B: [-1][hdrSize][count][totalSize][nRegions] then count*(idx,off) */
        uint32_t tcount = 0, thdr = 20, *tidx = NULL, *toff = NULL;
        if(tblOff && tblOff + 20 <= bsize && be32(blk+tblOff) == 0xFFFFFFFFu){
            thdr   = be32(blk+tblOff+4);
            tcount = be32(blk+tblOff+8);
            if(tblOff + thdr + tcount*8 <= bsize){
                tidx = (uint32_t*)malloc(tcount*4);
                toff = (uint32_t*)malloc(tcount*4);
                for(uint32_t i=0;i<tcount;i++){
                    tidx[i] = be32(blk+tblOff+thdr+i*8) & SCDA_IDX_MASK;
                    toff[i] = be32(blk+tblOff+thdr+i*8+4);
                }
            } else tcount = 0;
        }

        /* XMA offsets are relative to the end of the leading ADPCM sub-region */
        uint32_t spanA = 0;
        for(uint32_t i=0;i<tcount;i++){
            uint32_t ri = tidx[i];
            if(ri >= resCnt) continue;
            const unsigned char *r = blk + resOff + (size_t)ri*SCDA_REC_STRIDE;
            if(be32(r+RR_ETYPE) != ETYPE_SAMPLE) continue;
            uint32_t dsz = be32(r+RR_DSIZE);
            if(dsz % SCDA_XMA_BLOCK){
                uint32_t e = toff[i] + dsz;
                if(e > spanA) spanA = e;
            }
        }

        char mdir[1200]; join(mdir,sizeof mdir,out_dir,mapname); MKDIR(mdir);

        for(uint32_t ri=0; ri<resCnt; ri++){
            const unsigned char *r = blk + resOff + (size_t)ri*SCDA_REC_STRIDE;
            if(be32(r+RR_ETYPE) != ETYPE_SAMPLE) continue;
            uint32_t id   = be32(r+RR_ID);
            uint32_t dsz  = be32(r+RR_DSIZE);
            uint32_t rate = be32(r+RR_FREQ);
            uint32_t brate= be32(r+RR_BYTERATE);
            uint32_t frames = be32(r+RR_FRAMESA);
            if(!frames) frames = be32(r+RR_FRAMESB);
            int ch = (rate && brate) ? (int)((brate + rate) / (rate*2)) : (int)be32(r+RR_CHANS);
            if(ch < 1) ch = (int)be32(r+RR_CHANS);
            if(ch < 1) ch = 1;
            if(ch > 6) ch = (int)be32(r+RR_CHANS);
            int is_xma = (dsz % SCDA_XMA_BLOCK) == 0;

            const unsigned char *src = NULL; uint32_t soff = 0; const char *where = "?";
            int found = 0;
            for(uint32_t i=0;i<tcount;i++) if(tidx[i]==ri){
                uint32_t base = is_xma ? (dataStart + spanA) : dataStart;
                soff = base + toff[i];
                if((size_t)soff + dsz <= dataEnd){ src = m; where = "maps"; found = 1; }
                break;
            }
            if(!found){
                /* untabled -> STREAM megafile */
                uint32_t o = 0xFFFFFFFFu;
                for(size_t k=0;k<nseen;k++) if(seen[k].id==id){ o = seen[k].off; break; }
                if(o == 0xFFFFFFFFu){
                    o = scursor; scursor += dsz;
                    if(nseen < 65536){ seen[nseen].id=id; seen[nseen].off=o; nseen++; }
                }
                if(sbuf && (size_t)o + dsz <= slen){ src = sbuf; soff = o; where = "stream"; found = 1; }
            }
            if(!found){ n_fail++; continue; }

            char fname[64], fpath[1400];
            if(is_xma){
                snprintf(fname,sizeof fname,"%08X_%uhz.xma",id,rate);
                join(fpath,sizeof fpath,mdir,fname);
                dare_write_xma(fpath, src+soff, dsz, ch, (int)rate, frames);
                n_xma++;
            } else {
                int ns=0, nc=1;
                int16_t *pcm = uv_decode(src+soff, dsz, &ns, &nc);
                if(!pcm){ n_fail++; continue; }
                if(frames && (uint32_t)(ns/nc) > frames) ns = (int)frames * nc;
                snprintf(fname,sizeof fname,"%08X_%uhz.wav",id,rate);
                join(fpath,sizeof fpath,mdir,fname);
                write_wav(fpath, pcm, ns, nc, (int)rate);
                free(pcm);
                n_uv++;
            }
            if(man) fprintf(man,"%s\t%u\t%08X\t%s\t%d\t%u\t%u\t%u\t%s\t%u\t%s/%s\n",
                            mapname, ri, id, is_xma?"xma2":"ubi_v5", ch, rate, frames, dsz,
                            where, soff, mapname, fname);
        }
        free(tidx); free(toff);
    }
    if(man) fclose(man);
    free(seen); free(sbuf); free(m);
    fprintf(stderr,"scda: %s -> xma2=%d ubi_v5=%d unresolved=%d\n", maps_path, n_xma, n_uv, n_fail);
    return 1;
}
