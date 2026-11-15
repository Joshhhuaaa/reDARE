/* Bare UbiSoft type-3/5/6 IMA voice banks (Music_*.LS0 walkie files, Xbox .LS2/.SS2 music):
 * decode and bank splitting. The encoder is stream_encode_voice_bank in stream.c. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "dare.h"
#ifdef _WIN32
  #include <windows.h>
#else
  #include <dirent.h>
  #include <strings.h>
#endif

static const int UV_STEP[89]={
 7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,
 97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,
 658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,
 3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,
 13899,15289,16818,18500,20350,22385,24623,27086,29794,32767 };
static const int UV_IMIDX[16]={-1,-1,-1,-1,2,4,6,8,-1,-1,-1,-1,2,4,6,8};

static int16_t uv_r16(const uint8_t*p,long o,int be){
    return be ? (int16_t)((p[o]<<8)|p[o+1]) : (int16_t)(p[o]|(p[o+1]<<8));
}
static int uv_clamp(int v){ return v>32767?32767:(v<-32768?-32768:v); }

int16_t* dare_decode_ubi_v(const uint8_t*b,long len,int*ns,int*ch){
    if(len<28){ *ns=0; *ch=1; return NULL; }
    int type=b[0];
    int be=(type==3);
    int hdr=(type==6)?36:28;
    int stereo=(b[12]!=0);
    int nes=(int)(uint16_t)uv_r16(b,14,be);
    int ls=uv_r16(b,16,be), li=b[18];
    int rs=uv_r16(b,20,be), ri=b[22];
    if(li<0||li>88) li=0; if(ri<0||ri>88) ri=0;
    long cap=(len-hdr)*2 + (long)nes*2 + 32;
    int16_t*out=(int16_t*)malloc((cap>0?cap:1)*sizeof(int16_t)); if(!out){*ns=0;*ch=1;return NULL;}
    long w=0, p=hdr;
    if(!stereo){
        for(int k=0;k<nes && p+2<=len;k++){ out[w++]=uv_r16(b,p,be); p+=2; }
        int v=ls,ix=li;
        for(;p<len;p++){ uint8_t by=b[p];
            for(int half=0;half<2;half++){
                int c=half? (by&0xF) : ((by>>4)&0xF);
                int diff=((2*(c&7)+1)*UV_STEP[ix])>>3;
                v=uv_clamp(v + ((c&8)?-diff:diff)); out[w++]=(int16_t)v;
                ix+=UV_IMIDX[c]; ix=ix<0?0:(ix>88?88:ix);
            }
        }
        *ch=1;
    } else {
        int ne=nes*2;
        for(int k=0;k<ne && p+2<=len;k++){ out[w++]=uv_r16(b,p,be); p+=2; }
        int vl=ls,il=li,vr=rs,ir=ri;
        for(;p<len;p++){ uint8_t by=b[p]; int hi=(by>>4)&0xF, lo=by&0xF;
            int dl=((2*(hi&7)+1)*UV_STEP[il])>>3; vl=uv_clamp(vl+((hi&8)?-dl:dl)); out[w++]=(int16_t)vl;
            il+=UV_IMIDX[hi]; il=il<0?0:(il>88?88:il);
            int dr=((2*(lo&7)+1)*UV_STEP[ir])>>3; vr=uv_clamp(vr+((lo&8)?-dr:dr)); out[w++]=(int16_t)vr;
            ir+=UV_IMIDX[lo]; ir=ir<0?0:(ir>88?88:ir);
        }
        *ch=2;
    }
    *ns=(int)w; return out;
}

/* split a concatenated run of banks at each plausible header; the caller sets the rate */
int dare_decode_ubi_v_each(const uint8_t*b,long len,DareBank**out_banks,int*out_count){
    *out_banks=NULL; *out_count=0;
    enum { MAXB=8192 };
    long *starts=(long*)malloc(sizeof(long)*MAXB); if(!starts) return 1;
    int ns=0;
    for(long p=0; p+28<=len && ns<MAXB; ){
        if(dare_is_ubi_v(b+p,len-p)){
            int be=(b[p]==3);
            int nes=be ? ((b[p+14]<<8)|b[p+15]) : (b[p+14]|(b[p+15]<<8));
            float g; memcpy(&g,b+p+4,4);
            /* real headers have nes=10 and gain 0.04..0.09; a looser gate split music payloads */
            if(nes>0 && nes<=64 && g>=1.0e-4f && g<16.0f){
                starts[ns++]=p; p+=28; continue;
            }
        }
        p++;
    }
    if(ns==0){ free(starts); return 1; }
    DareBank*banks=(DareBank*)calloc((size_t)ns,sizeof(DareBank));
    if(!banks){ free(starts); return 1; }
    int cnt=0;
    for(int i=0;i<ns;i++){
        long s=starts[i], e=(i+1<ns)?starts[i+1]:len;
        int n2=0,ch=1; int16_t*pcm=dare_decode_ubi_v(b+s,e-s,&n2,&ch);
        if(pcm && n2>0){ banks[cnt].pcm=pcm; banks[cnt].nsamp=(size_t)n2; banks[cnt].channels=ch; banks[cnt].sample_rate=0; cnt++; }
        else free(pcm);
    }
    free(starts);
    *out_banks=banks; *out_count=cnt;
    return cnt>0?0:1;
}

/* strict, so a stray 3/5/6 byte inside music data cannot pass */
int dare_is_ubi_v(const uint8_t*p,long len){
    if(len<28) return 0;
    int t=p[0]; if(t!=3&&t!=5&&t!=6) return 0;
    if(p[12]!=0 && p[12]!=1) return 0;
    int be=(t==3);
    int nes=be ? ((p[14]<<8)|p[15]) : (p[14]|(p[15]<<8));
    if(nes>4096) return 0;
    if(p[18]>88 || p[22]>88) return 0;
    if(p[12]==0 && (p[20]||p[21]||p[22])) return 0;
    return 1;
}

/* Double Agent v2 Xbox mus_<NN>_<level>.SS2: layered tracks and the level's stingers (single type-5
 * streams), each on 0x800; a layer is its type-5 header and its chunk of every block, end to end. */
static uint32_t dm_u32(const uint8_t*p){ return p[0]|p[1]<<8|p[2]<<16|(uint32_t)p[3]<<24; }
int dare_is_da_mus(const uint8_t*b,long len){
    if(len<0x100) return 0;
    uint32_t L=dm_u32(b+8), end=dm_u32(b+12), nb=dm_u32(b+16);
    if(dm_u32(b)!=7 || L<1 || L>8 || nb==0 || end>(uint32_t)len) return 0;
    if(dm_u32(b+20)!=4*(L+3) || dm_u32(b+60)!=0x20*L) return 0;
    long ho=4*(16+(long)L), bo=ho+28*(long)L;
    if(bo+4*((long)L+3)>(long)end) return 0;
    for(uint32_t i=0;i<L;i++) if(b[ho+28*i]!=5) return 0;
    return dm_u32(b+bo)==1 && dm_u32(b+bo+4)==(uint32_t)bo;
}
int dare_da_mus_scan(const uint8_t*b,long len,DareMusTrack*out,int max){
    int n=0;
    for(long o=0;o+0x100<=len && n<max;o+=0x800)
        if(dare_is_da_mus(b+o,len-o)){
            out[n].off=o; out[n].layers=(int)dm_u32(b+o+8);
            out[n].size=dm_u32(b+o+12); out[n].blocks=dm_u32(b+o+16); n++;
            o+=((long)out[n-1].size+0x7FF)/0x800*0x800-0x800;
        }
    return n;
}
/* one layer's type-5 stream: its header, then its chunk of every block. NULL when the chain is
 * broken (a block that does not name its own offset, a chunk past the data end). */
uint8_t* dare_da_mus_layer(const uint8_t*b,long len,int layer,long*out_n){
    *out_n=0;
    if(!dare_is_da_mus(b,len)) return NULL;
    int L=(int)dm_u32(b+8); uint32_t end=dm_u32(b+12), nb=dm_u32(b+16);
    if(layer<0 || layer>=L) return NULL;
    long ho=4*(16+(long)L), bh=4*((long)L+3);
    uint8_t *o8=(uint8_t*)malloc((size_t)end/(size_t)L+28+0x10000); long cap=(long)end/L+0x10000, w=28;
    if(!o8) return NULL;
    memcpy(o8,b+ho+28*layer,28);
    long o=ho+28*(long)L;
    for(uint32_t k=0;k<nb;k++){
        if(o+bh>(long)end || dm_u32(b+o)!=k+1 || dm_u32(b+o+4)!=(uint32_t)o){ free(o8); return NULL; }
        long p=o+bh;
        for(int i=0;i<L;i++){ uint32_t sz=dm_u32(b+o+12+4*i);
            if(p+(long)sz>(long)end){ free(o8); return NULL; }
            if(i==layer){
                if(w+(long)sz>cap){ long nc=(w+(long)sz)*2; uint8_t *q=(uint8_t*)realloc(o8,(size_t)nc); if(!q){ free(o8); return NULL; } o8=q; cap=nc; }
                memcpy(o8+w,b+p,sz); w+=sz; }
            p+=sz; }
        o=p;
    }
    if(o!=(long)end){ free(o8); return NULL; }
    *out_n=w; return o8;
}
int dare_decode_da_mus(const uint8_t*b,long len,int rate,DareBank**out,int*count){
    *out=NULL; *count=0;
    if(!dare_is_da_mus(b,len)) return 1;
    int L=(int)dm_u32(b+8);
    DareBank *bk=(DareBank*)calloc(L,sizeof(DareBank)); if(!bk) return 1;
    for(int i=0;i<L;i++){
        long n=0; uint8_t *ly=dare_da_mus_layer(b,len,i,&n);
        if(!ly){ for(int j=0;j<i;j++) free(bk[j].pcm); free(bk); return 1; }
        int ns=0,ch=0;
        bk[i].pcm=dare_decode_ubi_v(ly,n,&ns,&ch); free(ly);
        bk[i].nsamp=(size_t)ns; bk[i].channels=ch; bk[i].sample_rate=rate>0?rate:28000;
    }
    *out=bk; *count=L; return 0;
}

/* a MultiTrack's record names STREAM.SS2 at a placeholder offset; its music is found by the layer
 * count (+0x20) and data size (+0x2C) the track's own header repeats. The first match wins. */
typedef struct { char dir[1200]; int n; struct { char name[96]; long off; int layers; uint32_t size; } t[64]; } MusDir;
static MusDir g_musdir[8]; static int g_nmusdir;
static void mus_walk(MusDir *m, const char *dir, const char *name){
    char path[1400]; snprintf(path,sizeof path,"%s/%s",dir,name);
    FILE *f=fopen(path,"rb"); if(!f) return;
    uint8_t h[0x200]; long o=0;
    for(;;){
        if(fseek(f,o,SEEK_SET) || fread(h,1,sizeof h,f)!=sizeof h) break;
        if(dm_u32(h)==7 && dare_is_da_mus(h,(long)sizeof h+(long)dm_u32(h+12)) && m->n<64){
            snprintf(m->t[m->n].name,sizeof m->t[m->n].name,"%s",name);
            m->t[m->n].off=o; m->t[m->n].layers=(int)dm_u32(h+8); m->t[m->n].size=dm_u32(h+12); m->n++;
            o+=((long)dm_u32(h+12)+0x7FF)/0x800*0x800; continue;
        }
        o+=0x800;
    }
    fclose(f);
}
static int mus_name(const char *n){
    size_t L=strlen(n);
    return L>8 && !strncasecmp(n,"mus_",4) && !strcasecmp(n+L-4,".SS2");
}
static MusDir* mus_dir(const char *dir){
    for(int i=0;i<g_nmusdir;i++) if(!strcmp(g_musdir[i].dir,dir)) return &g_musdir[i];
    MusDir *m=&g_musdir[g_nmusdir<8? g_nmusdir++ : 7];
    memset(m,0,sizeof *m); snprintf(m->dir,sizeof m->dir,"%s",dir);
#ifdef _WIN32
    char pat[1300]; snprintf(pat,sizeof pat,"%s\\mus_*.SS2",dir);
    WIN32_FIND_DATAA fd; HANDLE h=FindFirstFileA(pat,&fd);
    if(h!=INVALID_HANDLE_VALUE){ do{ if(mus_name(fd.cFileName)) mus_walk(m,dir,fd.cFileName); }while(FindNextFileA(h,&fd)); FindClose(h); }
#else
    DIR *dp=opendir(dir);
    if(dp){ struct dirent *de; while((de=readdir(dp))) if(mus_name(de->d_name)) mus_walk(m,dir,de->d_name); closedir(dp); }
#endif
    return m;
}
int dare_da_mus_find(const char *dir, int layers, uint32_t size, char *name, size_t cap, long *off){
    if(!dir || !*dir) return 1;
    MusDir *m=mus_dir(dir);
    for(int i=0;i<m->n;i++) if(m->t[i].layers==layers && m->t[i].size==size){
        if(name) snprintf(name,cap,"%s",m->t[i].name);
        if(off) *off=m->t[i].off;
        return 0; }
    return 1;
}

/* a CT / DA type-5 Sample with nonzero intro and body holds two complete streams, each with its
 * header; intro_bytes 0, or no header where the body should start, is one stream */
int16_t* dare_decode_ubi_v_slots(const uint8_t *b, long len, long intro_bytes, long intro_frames, int *ns, int *ch){
    if(intro_bytes<=28 || intro_bytes+28>len || !dare_is_ubi_v(b+intro_bytes,len-intro_bytes))
        return dare_decode_ubi_v(b,len,ns,ch);
    int n1=0,c1=0,n2=0,c2=0;
    int16_t *a=dare_decode_ubi_v(b,intro_bytes,&n1,&c1), *z=dare_decode_ubi_v(b+intro_bytes,len-intro_bytes,&n2,&c2);
    if(!a || !z || c1!=c2){ free(a); free(z); return dare_decode_ubi_v(b,len,ns,ch); }
    /* a mono slot of odd length pads its last byte with a nibble that is not a frame */
    if(intro_frames>0 && intro_frames*c1<n1) n1=(int)(intro_frames*c1);
    int16_t *o=(int16_t*)malloc((size_t)(n1+n2+1)*sizeof(int16_t));
    if(!o){ free(a); free(z); *ns=0; return NULL; }
    memcpy(o,a,(size_t)n1*2); memcpy(o+n1,z,(size_t)n2*2); free(a); free(z);
    *ns=n1+n2; *ch=c1; return o;
}
