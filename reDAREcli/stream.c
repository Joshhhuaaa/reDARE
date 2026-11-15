/* STREAM.SS0/SS2 v2-interleaved containers: decode, per-container preview decode, and the
 * type-3 IMA encoders for STREAM layers and bare voice banks. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "dare.h"

#ifdef _WIN32
  #include <direct.h>
  #define MKDIR(p) _mkdir(p)
#else
  #include <sys/stat.h>
  #define MKDIR(p) mkdir(p,0755)
#endif

static const int STEP[89]={
 7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,
 97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,
 658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,
 3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,
 13899,15289,16818,18500,20350,22385,24623,27086,29794,32767 };
static const int IMIDX[16]={-1,-1,-1,-1,2,4,6,8,-1,-1,-1,-1,2,4,6,8};

static uint32_t rd32(const uint8_t*p,size_t o){ return p[o]|(p[o+1]<<8)|(p[o+2]<<16)|((uint32_t)p[o+3]<<24); }
static uint16_t rd16(const uint8_t*p,size_t o){ return (uint16_t)(p[o]|(p[o+1]<<8)); }
static uint16_t rdBE16(const uint8_t*p,size_t o){ return (uint16_t)((p[o]<<8)|p[o+1]); }

static long deinterleave(const uint8_t*d,long n,long base,int layer,int nlayers,long totalsize,uint8_t*out){
    long pos=base+24, w=0, end=base+totalsize; if(end>n)end=n;
    while(pos+8+4*(long)nlayers<=end){
        pos+=8;
        long off=pos+4*nlayers;
        for(int i=0;i<nlayers;i++){
            uint32_t sz=rd32(d,pos+i*4);
            if(i==layer && off+(long)sz<=end){ memcpy(out+w,d+off,sz); w+=sz; }
            off+=sz;
        }
        pos=off;
    }
    return w;
}

static int16_t* decode_type3(const uint8_t*lay,long len,int*ns,int*ch){
    if(len<28){ *ns=0; *ch=1; return NULL; }
    int stereo=(lay[12]!=0);   /* [0x0C]==1 is stereo (the demo layers), not >=2 */
    int nes=rdBE16(lay,14);
    int ls=(int16_t)rdBE16(lay,16), li=lay[18];
    int rs=(int16_t)rdBE16(lay,20), ri=lay[22];
    if(li>88) li=0;
    if(ri>88) ri=0;
    long cap=(len-28)*2 + (long)nes*2 + 32;
    int16_t*out=(int16_t*)malloc(cap*sizeof(int16_t)); if(!out){*ns=0;*ch=1;return NULL;}
    long w=0, p=28;
    if(!stereo){
        for(int k=0;k<nes && p+2<=len;k++){ out[w++]=(int16_t)rdBE16(lay,p); p+=2; }
        int v=ls,ix=li;
        for(;p<len;p++){ uint8_t b=lay[p]; int c;
            c=(b>>4)&0xF; { int diff=((2*(c&7)+1)*STEP[ix])>>3; v+=(c&8)?-diff:diff; if(v>32767)v=32767; else if(v<-32768)v=-32768; out[w++]=(int16_t)v; ix+=IMIDX[c]; if(ix<0)ix=0; else if(ix>88)ix=88; }
            c=b&0xF;     { int diff=((2*(c&7)+1)*STEP[ix])>>3; v+=(c&8)?-diff:diff; if(v>32767)v=32767; else if(v<-32768)v=-32768; out[w++]=(int16_t)v; ix+=IMIDX[c]; if(ix<0)ix=0; else if(ix>88)ix=88; }
        }
        *ch=1;
    } else {
        int ne=nes*2;
        for(int k=0;k<ne && p+2<=len;k++){ out[w++]=(int16_t)rdBE16(lay,p); p+=2; }
        int vl=ls,il=li,vr=rs,ir=ri;
        for(;p<len;p++){ uint8_t b=lay[p]; int hi=(b>>4)&0xF, lo=b&0xF;
            { int diff=((2*(hi&7)+1)*STEP[il])>>3; vl+=(hi&8)?-diff:diff; if(vl>32767)vl=32767; else if(vl<-32768)vl=-32768; out[w++]=(int16_t)vl; il+=IMIDX[hi]; if(il<0)il=0; else if(il>88)il=88; }
            { int diff=((2*(lo&7)+1)*STEP[ir])>>3; vr+=(lo&8)?-diff:diff; if(vr>32767)vr=32767; else if(vr<-32768)vr=-32768; out[w++]=(int16_t)vr; ir+=IMIDX[lo]; if(ir<0)ir=0; else if(ir>88)ir=88; }
        }
        *ch=2;
    }
    *ns=(int)w;
    return out;
}

int dare_extract_stream(const char *path, const char *out_dir){
    FILE*f=fopen(path,"rb"); if(!f){ fprintf(stderr,"cannot open %s\n",path); return 1; }
    fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
    uint8_t*d=(uint8_t*)malloc(n>0?n:1); if(!d||fread(d,1,n,f)!=(size_t)n){ fclose(f); free(d); return 1; } fclose(f);
    MKDIR(out_dir);
    if(n<24 || rd16(d,0)!=2){ fprintf(stderr,"%s: not a v2 interleaved STREAM (u16!=2)\n",path); free(d); return 1; }

    uint8_t*scratch=NULL; long scratch_cap=0;
    long pos=0, total_wav=0; int cidx=0;
    while(pos+24<=n && rd16(d,pos)==2){
        int nl=(int)rd32(d,pos+4);
        long ts=(long)rd32(d,pos+8);
        if(nl<1 || nl>8 || ts<24){ break; }
        if(ts>scratch_cap){ scratch_cap=ts; scratch=(uint8_t*)realloc(scratch,scratch_cap); }
        for(int L=0;L<nl;L++){
            long lw=deinterleave(d,n,pos,L,nl,ts,scratch);
            int ns=0,ch=1,sr=36000; int16_t*pcm=NULL;
            /* the demo-disc STREAM stores its layers as codec-8, retail as type-3 */
            if(lw>=0x40 && rd32(scratch,0)==8){
                DareBank*banks=NULL; int cnt=0;
                if(codec8_decode_each(scratch,(size_t)lw,&banks,&cnt)==0 && cnt>0){
                    size_t tot=0; for(int i=0;i<cnt;i++) tot+=banks[i].nsamp;
                    pcm=(int16_t*)malloc((tot>0?tot:1)*sizeof(int16_t)); size_t pp=0;
                    for(int i=0;i<cnt;i++){ memcpy(pcm+pp,banks[i].pcm,banks[i].nsamp*sizeof(int16_t)); pp+=banks[i].nsamp; }
                    ns=(int)tot; ch=banks[0].channels; sr=banks[0].sample_rate;
                    dare_free_banks(banks,cnt);
                } else dare_free_banks(banks,cnt);
            } else {
                pcm=decode_type3(scratch,lw,&ns,&ch);
            }
            if(pcm && ns>0){
                char outp[1024]; snprintf(outp,sizeof(outp),"%s%cc%03d_l%d_%dch.wav",out_dir,
#ifdef _WIN32
                    '\\'
#else
                    '/'
#endif
                    ,cidx,L,ch);
                dare_write_wav(outp,pcm,(size_t)ns,ch,sr); total_wav++;
            }
            free(pcm);
        }
        long nxt=pos+ts;
        while(nxt+2<=n && rd16(d,nxt)!=2) nxt++;
        if(nxt<=pos){ break; }
        pos=nxt; cidx++;
        if(cidx>5000){ break; }
    }
    free(scratch); free(d);
    printf("stream: %d containers -> %ld wavs in %s\n", cidx, total_wav, out_dir);
    return 0;
}

/* Essentials' <level>Amb.SS4: a 0x40-byte header, then blocks of [index from 1, own offset, layers,
 * per-layer byte count] and the chunks; each layer is a 16-bit PCM byte stream cut at arbitrary points.
 * Validated, not sniffed: the first block must name its own offset. */
static long v7_first(const uint8_t *d, long n, long off){
    if(off<0 || off+0x40>n || rd32(d,off)!=7) return -1;
    uint32_t nl=rd32(d,off+4), fs=rd32(d,off+12), hs=rd32(d,off+20), gap=rd32(d,off+60);
    if(nl<1 || nl>8 || hs!=12+4*nl || (long)fs>n-off || gap>0x1000) return -1;
    long b=off+0x40+(long)gap;
    if(b+(long)hs>n || rd32(d,b)!=1 || rd32(d,b+4)!=(uint32_t)(b-off) || rd32(d,b+8)!=nl) return -1;
    return b;
}
static long v7_layer(const uint8_t *d, long n, long off, int layer, uint8_t *out){
    long b=v7_first(d,n,off), w=0;
    if(b<0) return -1;
    uint32_t nl=rd32(d,off+4); long end=off+(long)rd32(d,off+12); if(end>n) end=n;
    while(b+12+4*(long)nl<=end && rd32(d,b+4)==(uint32_t)(b-off) && rd32(d,b+8)==nl){
        long p=b+12+4*(long)nl;
        for(uint32_t i=0;i<nl;i++){
            uint32_t sz=rd32(d,b+12+4*(long)i);
            if(p+(long)sz>end) return w;
            if((int)i==layer){ if(out) memcpy(out+w,d+p,sz); w+=sz; }
            p+=sz;
        }
        b=p;
    }
    return w;
}

/* a v2 container's layer count, 0 when `off` is not a container */
int dare_stream_layers(const uint8_t *d, long n, long off){
    if(v7_first(d,n,off)>=0) return (int)rd32(d,off+4);
    if(off>=0 && off<n && dare_is_da_mus(d+off,n-off)) return (int)rd32(d,off+8);   /* DA v2 Xbox mus_*.SS2 */
    if(off<0 || off+24>n || rd16(d,off)!=2) return 0;
    int nl=(int)rd32(d,off+4); long ts=(long)rd32(d,off+8);
    if(nl<1 || nl>8 || ts<24) return 0;
    return nl;
}

/* one layer of one container (layer -1 = the first that decodes to nonzero PCM, the preview rule).
 * *io_rate in = type-3 fallback rate, out = the codec-8 header rate when that path is taken. */
int16_t* dare_decode_stream_layer(const uint8_t *d, long n, long off, int layer,
                                  int *ns, int *ch, int *io_rate){
    *ns=0; *ch=1;
    int nl=dare_stream_layers(d,n,off);
    if(!nl || layer>=nl) return NULL;
    if(v7_first(d,n,off)<0 && dare_is_da_mus(d+off,n-off)){
        /* Double Agent v2 Xbox: every layer a stereo type-5 stream cut into the blocks */
        long ln=0; uint8_t *ly=dare_da_mus_layer(d+off,n-off,layer<0? 0 : layer,&ln);
        if(!ly) return NULL;
        int16_t *pcm=dare_decode_ubi_v(ly,ln,ns,ch); free(ly);
        return pcm;
    }
    if(v7_first(d,n,off)>=0){
        /* PCM throughout: stereo is what all 35 Essentials descriptors say, and the caller's
         * *ch on entry is ignored -- the tree passes the descriptor's count through e->ch */
        int L=layer<0? 0 : layer;
        long lw=v7_layer(d,n,off,L,NULL);
        if(lw<4) return NULL;
        uint8_t *buf=(uint8_t*)malloc((size_t)lw);
        if(!buf) return NULL;
        v7_layer(d,n,off,L,buf);
        *ns=(int)(lw/2); *ch=2;
        return (int16_t*)buf;
    }
    long ts=(long)rd32(d,off+8);
    uint8_t *scratch=(uint8_t*)malloc(ts>0?(size_t)ts:1); if(!scratch) return NULL;
    int16_t *pcm=NULL;
    int L0 = layer<0? 0 : layer, L1 = layer<0? nl-1 : layer;
    for(int L=L0; L<=L1 && !pcm; L++){
        long lw=deinterleave(d,n,off,L,nl,ts,scratch);
        if(lw>=0x40 && rd32(scratch,0)==8){
            DareBank *banks=NULL; int cnt=0;
            if(codec8_decode_each(scratch,(size_t)lw,&banks,&cnt)==0 && cnt>0){
                size_t tot=0; for(int i=0;i<cnt;i++) tot+=banks[i].nsamp;
                pcm=(int16_t*)malloc((tot>0?tot:1)*sizeof(int16_t));
                if(pcm){ size_t pp=0;
                    for(int i=0;i<cnt;i++){ memcpy(pcm+pp,banks[i].pcm,banks[i].nsamp*sizeof(int16_t)); pp+=banks[i].nsamp; }
                    *ns=(int)tot; *ch=banks[0].channels;
                    if(io_rate && banks[0].sample_rate>0) *io_rate=banks[0].sample_rate;
                }
            }
            dare_free_banks(banks,cnt);
        } else if(lw>=28){
            pcm=decode_type3(scratch,lw,ns,ch);
        }
        /* an explicit layer that decodes to silence is still that layer: only the preview
         * rule (layer -1) skips ahead */
        if(pcm && *ns<=0){ free(pcm); pcm=NULL; }
    }
    free(scratch);
    return pcm;
}

/* one container's first decodable layer, for previews */
int16_t* dare_decode_stream_at(const uint8_t *d, long n, long off,
                               int *ns, int *ch, int *io_rate){
    return dare_decode_stream_layer(d,n,off,-1,ns,ch,io_rate);
}

/* encoder: type-3 IMA layers in 361-byte chunks. Code selection is two-stage (canonical quantizer
 * over the NES priming frames, then nearest-value) or the header seeds differ from shipped files. */
#define STREAM_NES     10
#define STREAM_BASE    361
#define STREAM_FLOAT4  0x3d663c3au

static void wr16le(uint8_t*p,unsigned v){ p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); }
static void wr32le(uint8_t*p,uint32_t v){ p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24); }
static void wr16be(uint8_t*p,unsigned v){ p[0]=(uint8_t)(v>>8); p[1]=(uint8_t)v; }

/* decoder-ignored header bytes, not derivable from PCM; each packaging has its own */
typedef struct {
    uint8_t  b1,b2,b3;   /* @1..3   */
    uint32_t float4;     /* @4..7   authored gain float */
    uint32_t tag8;       /* @8..11  */
    uint8_t  b13;        /* @13     */
    uint8_t  b19;        /* @19     */
    uint8_t  b23;        /* @23     */
    uint32_t w24;        /* @24..27 */
} T3Soft;

static const T3Soft T3_STREAM = {
    0x1d,0x45,0x00, STREAM_FLOAT4, 0u, 0xc9, 0x00, 0x02, 0x0000e000u
};
/* the Music_*.LS0 walkie convention; -template supplies exact per-bank values */
static const T3Soft T3_VOICE = {
    0x00,0x00,0x00, 0x3d6be4aeu, 0u, 0x00, 0x00, 0x00, 0x00000000u
};

/* nearest reconstruction, lowest code on ties (matches the shipped encoder) */
static int enc_ima_nearest(int *v, int *ix, int t){
    int bestc=0, bestv=*v, bestx=*ix; int64_t beste=-1;
    for(int c=0;c<16;c++){
        int nv=*v, nx=*ix;
        int diff=((2*(c&7)+1)*STEP[nx])>>3;
        nv += (c&8)? -diff : diff;
        if(nv>32767)nv=32767; else if(nv<-32768)nv=-32768;
        nx += IMIDX[c]; if(nx<0)nx=0; else if(nx>88)nx=88;
        int64_t d=(int64_t)nv-(int64_t)t, e=d*d;
        if(beste<0 || e<beste){ beste=e; bestc=c; bestv=nv; bestx=nx; }
    }
    *v=bestv; *ix=bestx;
    return bestc;
}

/* canonical bit-by-bit quantizer, used only over the NES priming frames */
static int enc_ima_canon_prime(int *v, int *ix, int t){
    int step=STEP[*ix];
    int d=t-*v, sign=(d<0)?8:0; if(d<0) d=-d;
    int code=0;
    if(d>=step){ code|=4; d-=step; } step>>=1;
    if(d>=step){ code|=2; d-=step; } step>>=1;
    if(d>=step){ code|=1; }
    code|=sign;
    int diff=((2*(code&7)+1)*STEP[*ix])>>3;
    int nv=*v + ((code&8)? -diff : diff);
    if(nv>32767)nv=32767; else if(nv<-32768)nv=-32768;
    int nx=*ix+IMIDX[code]; if(nx<0)nx=0; else if(nx>88)nx=88;
    *v=nv; *ix=nx;
    return code;
}

/* one layer: 28-byte header + NES verbatim frames + nibbles; frames must be > NES */
static int enc_type3_bank(const int16_t *pcm, long frames, int channels,
                          const T3Soft *sf, uint8_t **out, size_t *out_n, int type){
    /* type 3 keeps its 16-bit fields big-endian, type 5 little-endian (the decoder's rule) */
    void (*w16)(uint8_t*,unsigned) = (type==3)? wr16be : wr16le;
    if(frames<=STREAM_NES || (channels!=1 && channels!=2)) return 1;
    int stereo = (channels==2);
    long nib = frames - STREAM_NES;
    size_t verb = (size_t)STREAM_NES*channels*2;
    size_t nibbytes = stereo ? (size_t)nib
                             : (size_t)((nib+1)/2);
    size_t cap = 28 + verb + nibbytes;
    uint8_t *o = (uint8_t*)malloc(cap?cap:1); if(!o) return 1;
    memset(o,0,28);
    o[0]=(uint8_t)type; o[1]=sf->b1; o[2]=sf->b2; o[3]=sf->b3;
    wr32le(o+4, sf->float4);
    wr32le(o+8, sf->tag8);
    o[12]=(uint8_t)(stereo?1:0); o[13]=sf->b13;
    w16(o+14, (unsigned)STREAM_NES);

    if(stereo){
        int vl=0,il=0,vr=0,ir=0;
        for(long k=0;k<STREAM_NES;k++) enc_ima_canon_prime(&vl,&il,pcm[2*k]);
        for(long k=0;k<STREAM_NES;k++) enc_ima_canon_prime(&vr,&ir,pcm[2*k+1]);
        w16(o+16,(unsigned)(vl&0xFFFF)); o[18]=(uint8_t)il; o[19]=sf->b19;
        w16(o+20,(unsigned)(vr&0xFFFF)); o[22]=(uint8_t)ir; o[23]=sf->b23;
        wr32le(o+24, sf->w24);
        size_t w=28;
        for(long k=0;k<STREAM_NES;k++){ w16(o+w,(unsigned)(pcm[2*k]&0xFFFF)); w+=2;
                                        w16(o+w,(unsigned)(pcm[2*k+1]&0xFFFF)); w+=2; }
        for(long fr=STREAM_NES; fr<frames; fr++){
            int cL=enc_ima_nearest(&vl,&il,pcm[2*fr]);
            int cR=enc_ima_nearest(&vr,&ir,pcm[2*fr+1]);
            o[w++] = (uint8_t)(((cL&0xF)<<4)|(cR&0xF));
        }
        *out_n=w;
    } else {
        int v=0,ix=0;
        for(long k=0;k<STREAM_NES;k++) enc_ima_canon_prime(&v,&ix,pcm[k]);
        w16(o+16,(unsigned)(v&0xFFFF)); o[18]=(uint8_t)ix; o[19]=sf->b19;
        w16(o+20,0u); o[22]=0; o[23]=sf->b23;
        wr32le(o+24, sf->w24);
        size_t w=28;
        for(long k=0;k<STREAM_NES;k++){ w16(o+w,(unsigned)(pcm[k]&0xFFFF)); w+=2; }
        for(long fr=STREAM_NES; fr<frames; fr+=2){
            int hi=enc_ima_nearest(&v,&ix,pcm[fr]);
            int lo=(fr+1<frames)? enc_ima_nearest(&v,&ix,pcm[fr+1]) : 0;
            o[w++] = (uint8_t)(((hi&0xF)<<4)|(lo&0xF));
        }
        *out_n=w;
    }
    *out=o;
    return 0;
}

static int stream_encode_layer(const int16_t *pcm, long frames, int channels,
                               uint8_t **out, size_t *out_n){
    return enc_type3_bank(pcm, frames, channels, &T3_STREAM, out, out_n, 3);
}

/* bare voice bank (no container); tmpl_hdr supplies the soft bytes for a byte-exact round-trip */
int stream_encode_voice_bank(const int16_t *pcm, long frames, int channels,
                             const uint8_t *tmpl_hdr, uint8_t **out, size_t *out_n){
    T3Soft sf = T3_VOICE;
    if(tmpl_hdr){
        sf.b1=tmpl_hdr[1]; sf.b2=tmpl_hdr[2]; sf.b3=tmpl_hdr[3];
        sf.float4=rd32(tmpl_hdr,4); sf.tag8=rd32(tmpl_hdr,8);
        sf.b13=tmpl_hdr[13]; sf.b19=tmpl_hdr[19]; sf.b23=tmpl_hdr[23];
        sf.w24=rd32(tmpl_hdr,24);
    }
    return enc_type3_bank(pcm, frames, channels, &sf, out, out_n, 3);
}
int dare_encode_ubi_v(const int16_t *pcm, long frames, int channels, int type,
                      const uint8_t *tmpl_hdr, uint8_t **out, size_t *out_n){
    if(type!=3 && type!=5) return 1;
    T3Soft sf = T3_VOICE;
    if(tmpl_hdr){
        sf.b1=tmpl_hdr[1]; sf.b2=tmpl_hdr[2]; sf.b3=tmpl_hdr[3];
        sf.float4=rd32(tmpl_hdr,4); sf.tag8=rd32(tmpl_hdr,8);
        sf.b13=tmpl_hdr[13]; sf.b19=tmpl_hdr[19]; sf.b23=tmpl_hdr[23];
        sf.w24=rd32(tmpl_hdr,24);
    }
    return enc_type3_bank(pcm, frames, channels, &sf, out, out_n, type);
}

/* interleave encoded layers into a v2 container (no trailing pad; the caller adds it) */
static int stream_build_container(const uint8_t * const *layers, const size_t *lens,
                                  int nlayers, uint8_t **out, size_t *out_n){
    if(nlayers<1) return 1;
    int blk_hdr = 8 + 4*nlayers;
    uint32_t full_blk = (uint32_t)(blk_hdr + nlayers*STREAM_BASE + 1);

    size_t *rem=(size_t*)malloc(sizeof(size_t)*nlayers);
    size_t *off=(size_t*)calloc(nlayers,sizeof(size_t));
    if(!rem||!off){ free(rem); free(off); return 1; }
    for(int i=0;i<nlayers;i++) rem[i]=lens[i];

    size_t body_cap=0; {
        size_t *r2=(size_t*)malloc(sizeof(size_t)*nlayers);
        for(int i=0;i<nlayers;i++) r2[i]=lens[i];
        long b=0; int any=1;
        while(any){ any=0; size_t blk=(size_t)blk_hdr;
            for(int i=0;i<nlayers;i++){
                size_t want=(size_t)STREAM_BASE+((i==(b%nlayers))?1:0);
                size_t s=(r2[i]<want)?r2[i]:want; blk+=s; r2[i]-=s; if(r2[i]>0)any=1;
            }
            body_cap+=blk; b++;
            int alldone=1; for(int i=0;i<nlayers;i++) if(r2[i]>0) alldone=0;
            if(alldone) break;
        }
        free(r2);
    }

    size_t cap = 24 + body_cap;
    uint8_t *o=(uint8_t*)malloc(cap?cap:1);
    if(!o){ free(rem); free(off); return 1; }
    size_t w=24;
    long b=0;
    for(;;){
        int alldone=1; for(int i=0;i<nlayers;i++) if(rem[i]>0) alldone=0;
        if(alldone) break;
        size_t block_off = w;
        wr32le(o+w, (uint32_t)(b+1)); w+=4;
        wr32le(o+w, (uint32_t)(block_off-4)); w+=4;
        size_t szpos=w; w += 4*nlayers;
        for(int i=0;i<nlayers;i++){
            size_t want=(size_t)STREAM_BASE+((i==(b%nlayers))?1:0);
            size_t s=(rem[i]<want)?rem[i]:want;
            wr32le(o+szpos+4*i,(uint32_t)s);
            memcpy(o+w, layers[i]+off[i], s); w+=s; off[i]+=s; rem[i]-=s;
        }
        b++;
    }
    free(rem); free(off);

    uint32_t ts=(uint32_t)w;
    wr16le(o+0,2); wr16le(o+2,0);
    wr32le(o+4,(uint32_t)nlayers);
    wr32le(o+8,ts);
    wr32le(o+12,(uint32_t)blk_hdr);
    wr32le(o+16,full_blk);
    wr32le(o+20,(uint32_t)STREAM_BASE);

    *out=o; *out_n=w;
    return 0;
}

int stream_encode_container(const int16_t * const *layer_pcm,
                            const long *layer_frames, const int *layer_ch,
                            int nlayers, uint8_t **out, size_t *out_n){
    if(nlayers<1||nlayers>8) return 1;
    /* shorter layers are padded with silence: the interleave assumes equal lengths */
    long maxframes=layer_frames[0];
    for(int i=1;i<nlayers;i++) if(layer_frames[i]>maxframes) maxframes=layer_frames[i];

    const int16_t **pcm   = (const int16_t**)calloc(nlayers,sizeof(int16_t*));
    int16_t      **padded = (int16_t**)calloc(nlayers,sizeof(int16_t*));
    uint8_t      **subs   = (uint8_t**)calloc(nlayers,sizeof(uint8_t*));
    size_t        *lens   = (size_t*)calloc(nlayers,sizeof(size_t));
    if(!pcm||!padded||!subs||!lens){ free(pcm); free(padded); free(subs); free(lens); return 1; }

    int rc=0;
    for(int i=0;i<nlayers;i++){
        if(layer_frames[i]>=maxframes){ pcm[i]=layer_pcm[i]; continue; }
        size_t nsamp=(size_t)maxframes*(size_t)layer_ch[i];
        int16_t *b=(int16_t*)calloc(nsamp?nsamp:1,sizeof(int16_t));
        if(!b){ rc=1; break; }
        size_t have=(size_t)layer_frames[i]*(size_t)layer_ch[i];
        if(layer_pcm[i]&&have) memcpy(b,layer_pcm[i],have*sizeof(int16_t));
        padded[i]=b; pcm[i]=b;
    }
    if(!rc) for(int i=0;i<nlayers;i++){
        if(stream_encode_layer(pcm[i],maxframes,layer_ch[i],&subs[i],&lens[i])){ rc=1; break; }
    }
    if(!rc) rc=stream_build_container((const uint8_t* const*)subs,lens,nlayers,out,out_n);
    for(int i=0;i<nlayers;i++){ free(subs[i]); free(padded[i]); }
    free(pcm); free(padded); free(subs); free(lens);
    return rc;
}
