/* Themes made from WAVs: a Theme (et 12) over MultiTrack segments (et 13), each three layer WAVs encoded into a
 * stream file the project carries, fired by a Play and optionally ended by a Stop. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "dare.h"
#include "ops_int.h"

#define T_THEME  "0b000d000c00000001000000005e1a00c40a000010e02c010000000000000000000000000dd162000000000005000000ffffffff00000100000000000000ffff000000000000ffff00000000010000004d757369635f47656f726769652e535330000000000000000000000000000000000000000000000001000000ffffffff"
#define T_ET13   "09000d000d00000001000000562c2100c80b0000000000000000000000000000e9a501000300000000000000000000000100000053545245414d2e5353300000000000000000000000000000000000000000000000000000000000000000000000000000562c21000000000000000000000000000000000001000000ffffffff"
#define T_TRIG   "03000d00010000004100000000000000000001000000010000000000fffffffffefffffffefffffffefffffffeffffff64000000010000000100000000000000010000000100000000000000010000000000000000000000"
#define T_PART   "4200000000000000000000000000000000000000000001000000000069c313000000ffff000000000000ffff00000000ffffffff"
#define T_DESC   "a08c000010000200040000000000faff0000000038db0a00a08c000010000200040000000000feff0000000038db0a00a08c000010000200040000000000f6ff0000000038db0a00"
#define T_TSTOP  "0e000800010000001001000000000000000001000000000000000000fffffffffefffffffefffffffefffffffeffffff00000000010000000100000000000000010000000100000000000000010000000000000000000000"

/* the bank's themes, kept so they can be listed and removed: name, trigger id, stop id, Theme uid, segments */
#define TH_ENT 80
static int th_list(const DmBank *B, const uint8_t **kv){ uint32_t L=0; *kv=dm_kv_get(&B->kv,"themes",&L); return *kv? (int)(L/TH_ENT) : 0; }

/* the engine plays a MultiTrack at 36000 Hz whatever its descriptor says, and the descriptor is always stereo */
#define MT_RATE 36000

static double bessel_i0(double x){
    double s=1.0, t=1.0;
    for(int k=1;k<200;k++){ const double h=x/(2.0*k); t*=h*h; s+=t; if(t<1e-17*s) break; }
    return s;
}
/* band-limited interpolation (J. O. Smith): Kaiser-windowed sinc, beta 10, 64 zero crossings a side, cut off at
 * 94.5% of the lower Nyquist, tabled at 4096 steps per crossing. Caller frees. */
static int16_t* resample(const int16_t *in, long frames, int ch, int from, int to, long *out_frames){
    enum { NZ=64, NP=4096 };
    static double *tab=NULL;
    if(!tab){
        double *t=(double*)malloc(sizeof(double)*((size_t)NZ*NP+2)); if(!t) return NULL;
        const double beta=10.0, i0b=bessel_i0(beta), pi=3.14159265358979323846;
        for(long i=0;i<=(long)NZ*NP+1;i++){ const double x=(double)i/NP, r=x/NZ;
            t[i]= (i? sin(pi*x)/(pi*x) : 1.0) * (r<1.0? bessel_i0(beta*sqrt(1.0-r*r))/i0b : 0.0); }
        tab=t;
    }
    const double fc=0.945*(to<from? (double)to/from : 1.0), hw=NZ/fc;
    const long n=(long)((double)frames*to/from+0.5);
    int16_t *out=(int16_t*)malloc(sizeof(int16_t)*(size_t)(n>0? n : 1)*(size_t)ch);
    double *wt=(double*)malloc(sizeof(double)*((size_t)(2.0*hw)+4));
    if(!out || !wt){ free(out); free(wt); return NULL; }
    for(long j=0;j<n;j++){
        if(!(j&4095)){ op_theme_progress[1]=(long)(1000.0*(double)j/(double)n); if(op_theme_cancel){ free(out); free(wt); return NULL; } }
        const double t=(double)j*from/to;
        long k0=(long)ceil(t-hw), k1=(long)floor(t+hw); if(k0<0) k0=0; if(k1>frames-1) k1=frames-1;
        int m=0;
        for(long k=k0;k<=k1;k++){ const double u=fabs(t-(double)k)*fc*NP; const long i=(long)u;
            wt[m++]= i<(long)NZ*NP? fc*(tab[i]+(u-(double)i)*(tab[i+1]-tab[i])) : 0.0; }
        for(int c=0;c<ch;c++){ double a=0.0; const int16_t *p=in+k0*ch+c;
            for(int q=0;q<m;q++) a+=wt[q]*p[(long)q*ch];
            const long v=lrint(a); out[j*ch+c]=(int16_t)(v>32767? 32767 : v<-32768? -32768 : v); }
    }
    free(wt);
    *out_frames=n; return out;
}

/* MultiTracks encoded ahead of the op that writes them, so a GUI can do the slow part on a worker
 * thread: encode_seg takes an entry whose three paths match instead of encoding again */
typedef struct { char key[3][1024]; uint8_t *enc; size_t n; long frames; } SegCache;
static SegCache g_seg[64]; static int g_nseg;
volatile long op_theme_progress[2];
volatile int  op_theme_cancel;
static int seg_cached(const char wavs[3][1024]){
    for(int i=0;i<g_nseg;i++) if(!memcmp(g_seg[i].key,wavs,sizeof g_seg[i].key)) return i;
    return -1;
}

static int encode_seg(const char wavs[3][1024], uint8_t **out, size_t *on, long *frames, long *rate){
    int16_t *pcm[3]={0}; long frm[3]={0}; int chs[3]={0}; int rc=0; *rate=MT_RATE;
    {   const int c=seg_cached(wavs);
        if(c>=0){ *out=(uint8_t*)malloc(g_seg[c].n? g_seg[c].n : 1); if(!*out) return op_fail("out of memory");
            memcpy(*out,g_seg[c].enc,g_seg[c].n); *on=g_seg[c].n; *frames=g_seg[c].frames; return 0; } }
    for(int L=0;L<3 && !rc;L++,op_theme_progress[0]++){ int rt=0;
        op_theme_progress[1]=0;
        /* an empty track 1 or 2 is silence of track 0's length: the descriptor always lists three */
        if(L && !wavs[L][0]){ frm[L]=frm[0]; chs[L]=chs[0]; pcm[L]=(int16_t*)calloc((size_t)(frm[0]>0? frm[0] : 1)*(size_t)chs[0],sizeof(int16_t)); continue; }
        pcm[L]=op_read_wav(wavs[L],&frm[L],&chs[L],&rt);
        if(!pcm[L]){ op_fail("%s is not a 16-bit PCM WAV",wavs[L]); rc=1; break; }
        if(rt!=MT_RATE){ long n=0; int16_t *r=resample(pcm[L],frm[L],chs[L],rt,MT_RATE,&n); free(pcm[L]); pcm[L]=r; frm[L]=n;
            if(!r){ op_fail(op_theme_cancel? "cancelled" : "out of memory resampling %s",wavs[L]); rc=1; break; } }
        if(chs[L]==1){ int16_t *s=(int16_t*)malloc(sizeof(int16_t)*2*(size_t)(frm[L]>0? frm[L] : 1));
            if(!s){ op_fail("out of memory"); rc=1; break; }
            for(long i=0;i<frm[L];i++) s[2*i]=s[2*i+1]=pcm[L][i];
            free(pcm[L]); pcm[L]=s; chs[L]=2; } }
    if(!rc){
        if(stream_encode_container((const int16_t* const*)pcm,frm,chs,3,out,on) || !*out){ op_fail("the stream encoder failed"); rc=1; }
        else { long mf=frm[0]; for(int L=1;L<3;L++) if(frm[L]>mf) mf=frm[L]; *frames=mf; } }
    for(int L=0;L<3;L++) free(pcm[L]);
    return rc;
}
int op_theme_prepare(const char (*mts)[3][1024], int nmt){
    op_theme_progress[0]=op_theme_progress[1]=0;
    for(int g=0;g<nmt && g_nseg<64;g++){
        if(!mts[g][0][0] || seg_cached(mts[g])>=0){ op_theme_progress[0]+=3; continue; }
        SegCache *c=&g_seg[g_nseg]; long r=0;
        if(encode_seg(mts[g],&c->enc,&c->n,&c->frames,&r)) return 1;
        memcpy(c->key,mts[g],sizeof c->key); g_nseg++;
    }
    return 0;
}
void op_theme_prepared_clear(void){
    for(int i=0;i<g_nseg;i++) free(g_seg[i].enc);
    g_nseg=0;
}

/* a new theme appends to the stream file the project carries or the one beside the container; one further up is
 * the base folder's, so it starts its own -- unless a MultiTrack streams from that one, which it would hide */
static int stream_check(DareProj *p, const char *sfile, int *beside){
    *beside=dp_has_file(p,sfile);
    const char *src=dp_source_path(p), *s=src? strrchr(src,'/') : NULL, *s2=src? strrchr(src,'\\') : NULL; if(s2>s) s=s2;
    if(!*beside && s){ char path[1600]; snprintf(path,sizeof path,"%.*s%s",(int)(s-src+1),src,sfile);
        FILE *f=fopen(path,"rb"); if(f){ fclose(f); *beside=1; } }
    if(*beside) return 0;
    DmModel *m=dp_model(p);
    for(int bi=0;bi<m->nb;bi++) for(int i=0;i<m->b[bi].nrs;i++){ const DmRes *r=&m->b[bi].rs[i]; char nm[0x19];
        memcpy(nm,r->rec+0x34,0x18); nm[0x18]=0;
        if(rd32(r->rec,4)==13 && !strcasecmp(nm,sfile))
            return op_fail("this container already streams themes from a %s outside its folder; a new one beside it would hide that one, so name another stream file",sfile); }
    return 0;
}

/* the stream file rewritten with only the segments its MultiTracks name, each re-pointed (+0x14, +0x5C); only a
 * map folder's own, since the base STREAM.SS0 is read at fixed offsets by every container. Inside an open step. */
typedef struct { uint32_t uid, off, size; int b; } CompactSeg;
static int cs_cmp(const void *a, const void *b){ const CompactSeg *x=(const CompactSeg*)a, *y=(const CompactSeg*)b; return x->off<y->off? -1 : x->off>y->off; }
static void stream_compact_in(DareProj *p, const char *sfile){
    const char *src=dp_source_path(p), *s=src? strrchr(src,'/') : NULL, *s2=src? strrchr(src,'\\') : NULL; if(s2>s) s=s2;
    if(!s) return;
    { char up[1600]; snprintf(up,sizeof up,"%.*s..%cMAPS.SM0",(int)(s-src+1),src,*s); FILE *f=fopen(up,"rb"); if(!f) return; fclose(f); }
    long n=0; int own=0; uint8_t *d=dp_file(p,sfile,&n,&own); if(!d) return;
    DmModel *m=dp_model(p); int ns=0, cap=64;
    CompactSeg *sg=(CompactSeg*)malloc(sizeof(CompactSeg)*(size_t)cap);
    for(int bi=0;sg && bi<m->nb;bi++) for(int i=0;i<m->b[bi].nrs;i++){ const DmRes *r=&m->b[bi].rs[i]; char nm[0x19];
        if(rd32(r->rec,4)!=13) continue;
        memcpy(nm,r->rec+0x34,0x18); nm[0x18]=0; if(strcasecmp(nm,sfile)) continue;
        if(ns==cap){ cap*=2; CompactSeg *g=(CompactSeg*)realloc(sg,sizeof(CompactSeg)*(size_t)cap); if(!g){ free(sg); sg=NULL; break; } sg=g; }
        sg[ns].uid=r->uid; sg[ns].off=rd32(r->rec,0x14); sg[ns].size=rd32(r->rec,0x0C); sg[ns].b=bi; ns++; }
    if(!sg || !ns){
        /* nothing streams from it any more: it empties */
        if(sg && n>0){ dp_touch(p,-1); dp_set_file(p,sfile,(const uint8_t*)"",0); dare_log(DARE_LOG_INFO,"stream: %s no longer streams anything, emptied\n",sfile); }
        free(sg); if(own) free(d); return; }
    qsort(sg,(size_t)ns,sizeof sg[0],cs_cmp);
    size_t tot=0; for(int k=0;k<ns;k++) tot+=((size_t)sg[k].size+3)&~(size_t)3;
    uint8_t *o=(uint8_t*)calloc(tot? tot : 1,1); size_t w=0; uint32_t *nw=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)ns); int same=1;
    for(int k=0;o && nw && k<ns;k++){
        if((long)sg[k].off+(long)sg[k].size>n){ free(o); o=NULL; break; }   /* a segment past the end: leave the file as it is */
        if(k && sg[k].off==sg[k-1].off){ nw[k]=nw[k-1]; continue; }
        w=(w+3)&~(size_t)3; memcpy(o+w,d+sg[k].off,sg[k].size); nw[k]=(uint32_t)w; w+=sg[k].size;
        if(nw[k]!=sg[k].off) same=0; }
    if(own) free(d);
    if(o && nw && !(same && (long)w==n)){
        for(int k=0;k<ns;k++){ dp_touch(p,sg[k].b); DmBank *B=&m->b[sg[k].b]; DmRes *r=&B->rs[dm_res_index(B,sg[k].uid)];
            wr32(r->rec,0x14,nw[k]); wr32(r->rec,0x5C,nw[k]); }
        dp_touch(p,-1); dp_set_file(p,sfile,o,(long)w);
        dare_log(DARE_LOG_INFO,"stream: %s kept %d segment(s), %ld bytes down to %ld\n",sfile,ns,n,(long)w);
    }
    free(o); free(nw); free(sg);
}

int op_add_theme(DareProj *p, int b, const char *name, const char *sfile, uint32_t trigger, uint32_t stop, long stopfade16,
                 const char (*segs)[3][1024], int nseg, const int *playlist, int np){
    op_clear_error();
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(!name || !*name || strlen(name)>63) return op_fail("a theme needs a name of 1..63 characters");
    { const uint8_t *kv; int n=th_list(B,&kv); for(int i=0;i<n;i++) if(!strcasecmp((const char*)kv+i*TH_ENT,name)) return op_fail("this sound map already has a theme '%s'",name); }
    if(!sfile || !*sfile || strlen(sfile)>0x17) return op_fail("the stream file needs a name of 1..23 characters");
    for(const char *c=sfile;*c;c++) if(*c=='\\'||*c=='/') return op_fail("the stream file is a name beside the container, not a path");
    if(!trigger) return op_fail("a theme needs the event that fires it");
    if(op_ev_by_id(B,trigger)>=0) return op_fail("event 0x%08x is already in this sound map",trigger);
    if(stop && (stop==trigger || op_ev_by_id(B,stop)>=0)) return op_fail("event 0x%08x is already in this sound map",stop);
    if(nseg<1 || nseg>256) return op_fail("a theme has 1..256 segments");
    int pl[256], npl=0;
    if(playlist && np>0){ if(np>256) return op_fail("a playlist has at most 256 parts");
        for(int k=0;k<np;k++){ if(playlist[k]<0 || playlist[k]>=nseg) return op_fail("playlist part %d names segment %d of %d",k,playlist[k],nseg); pl[npl++]=playlist[k]; } }
    else for(int g=0;g<nseg;g++) pl[npl++]=g;

    /* the audio, appended at align 4 to the stream file as the project has it */
    int beside; if(stream_check(p,sfile,&beside)) return 1;
    long sn=0; int own=0; uint8_t *sf0= beside? dp_file(p,sfile,&sn,&own) : NULL;
    size_t cap=(size_t)sn+(1u<<20), n=(size_t)sn; uint8_t *sf=(uint8_t*)malloc(cap); if(sn>0) memcpy(sf,sf0,(size_t)sn);
    if(own) free(sf0);
    uint32_t off[256], sz[256], fr[256], rate[256];
    for(int g=0;g<nseg;g++){
        uint8_t *enc=NULL; size_t en=0; long f=0, r=0;
        if(encode_seg(segs[g],&enc,&en,&f,&r)){ free(sf); return 1; }
        size_t at=(n+3)&~(size_t)3;
        while(at+en>cap){ cap*=2; sf=(uint8_t*)realloc(sf,cap); }
        memset(sf+n,0,at-n); memcpy(sf+at,enc,en); n=at+en; free(enc);
        off[g]=(uint32_t)at; sz[g]=(uint32_t)en; fr[g]=(uint32_t)f; rate[g]= r? (uint32_t)r : 36000u;
    }

    DmModel *m=dp_model(p);
    dp_step(p,"New theme"); dp_touch(p,-1); B=&m->b[b];
    dp_set_file(p,sfile,sf,(long)n); free(sf);
    uint32_t pkg=trigger>>16;
    /* the segments, each with its 72-byte descriptor (rate and frames per layer) */
    uint32_t seg[256];
    for(int g=0;g<nseg;g++){
        DmNode *x=dm_new_node(m,B,-1); uint32_t nu=x->uid;
        x->et=13; x->stride=0; x->n=72; x->bytes=(uint8_t*)malloc(72); op_unhex(T_DESC,x->bytes,72);
        x->w=NULL; x->nw=0; x->wcap=0;
        for(int L=0;L<3;L++){ wr32(x->bytes,(size_t)L*24,rate[g]); wr32(x->bytes,(size_t)L*24+20,fr[g]); }
        uint32_t id=op_mint_res_id(p,b,pkg);
        DmRes *r=dm_new_res(m,B,-1); op_unhex(T_ET13,r->rec,DM_S2);
        wr32(r->rec,0,id); wr32(r->rec,0x0C,sz[g]); wr32(r->rec,0x14,off[g]); wr32(r->rec,0x5C,off[g]); wr32(r->rec,0x64,sz[g]);
        memset(r->rec+0x34,0,0x18); memcpy(r->rec+0x34,sfile,strlen(sfile));
        r->node=nu; r->inl=0; memset(&r->body,0,sizeof r->body); r->padn=0;
        seg[g]=r->uid;
    }
    /* the Theme: one part per playlist slot, its duration the segment's length in 16.16 s */
    DmNode *x=dm_new_node(m,B,-1); uint32_t tn=x->uid; x->et=12; x->stride=52; x->n=0; x->bytes=NULL; x->w=NULL; x->nw=0; x->wcap=0;
    uint32_t tid=op_mint_res_id(p,b,pkg);
    DmRes *T=dm_new_res(m,B,-1); op_unhex(T_THEME,T->rec,DM_S2);
    wr32(T->rec,0,tid); T->node=tn; T->inl=0; memset(&T->body,0,sizeof T->body); T->padn=0;
    uint32_t host=T->uid, len=0;
    for(int k=0;k<npl;k++){ uint8_t el[52]; op_unhex(T_PART,el,52); int g=pl[k];
        uint32_t d=(uint32_t)(((uint64_t)fr[g]<<16)/rate[g]); len+=d;
        wr32(el,0x1C,d);
        int ti=dm_res_index(B,host); dm_elem_insert(B,&B->rs[ti],k,el,seg[g]); }
    wr32(B->rs[dm_res_index(B,host)].rec,0x2C,(uint32_t)npl);
    /* the length EMusic hands over by (GetSoundDuration) */
    wr32(B->rs[dm_res_index(B,host)].rec,0x24,len);
    /* the Play that fires it, and the Stop that ends it */
    DmEvent *e=dm_new_event(m,B,-1); op_unhex(T_TRIG,e->rec,DM_S1); uint32_t tu=e->uid;
    wr32(e->rec,0,trigger); wr32(e->rec,4,1); wr32(e->rec,0x0C,0); wr32(e->rec,0x10,65536); wr32(e->rec,0x14,0); wr32(e->rec,0x18,0);
    e->a.kind=DM_REF_RES; e->a.uid=host; e->a.raw=0; e->b.kind=DM_REF_RAW; e->b.uid=0; e->b.raw=0;
    if(stop){ DmEvent *s=dm_new_event(m,B,-1); op_unhex(T_TSTOP,s->rec,DM_S1);
        wr32(s->rec,0,stop); wr32(s->rec,4,2); wr32(s->rec,0x0C,98304); wr32(s->rec,0x10,0); wr32(s->rec,0x14,(uint32_t)(stopfade16>0? stopfade16 : 0)); wr32(s->rec,0x18,0);
        s->a.kind=DM_REF_EV; s->a.uid=tu; s->a.raw=0; s->b.kind=DM_REF_RAW; s->b.uid=0; s->b.raw=98304; }
    {   const uint8_t *kv; int k=th_list(B,&kv);
        uint8_t *buf=(uint8_t*)calloc((size_t)(k+1),TH_ENT); if(k) memcpy(buf,kv,(size_t)k*TH_ENT);
        uint8_t *q=buf+(size_t)k*TH_ENT; snprintf((char*)q,64,"%s",name);
        wr32(q,64,trigger); wr32(q,68,stop); wr32(q,72,host); wr32(q,76,(uint32_t)nseg);
        dm_kv_set(&B->kv,"themes",buf,(uint32_t)(k+1)*TH_ENT); free(buf); }
    dp_commit(p);
    dare_log(DARE_LOG_INFO,"theme: '%s' -> %d segment(s), %d part(s) in %s, trigger 0x%08x%s\n",name,nseg,npl,sfile,trigger,stop?" (+stop)":"");
    return 0;
}

/* each MultiTrack's track levels, the descriptor rows' +0x0C (rVolume_dB); part k plays MultiTrack
 * parts[k] (none: k), as op_add_theme laid them out */
static int theme_levels(DareProj *p, int b, const char *name, const int32_t (*lv16)[3], int nmt, const int *parts, int np){
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    const uint8_t *kv; int n=th_list(B,&kv), at=-1;
    for(int i=0;i<n;i++) if(!strcasecmp((const char*)kv+(size_t)i*TH_ENT,name)) at=i;
    if(at<0) return op_fail("the new theme '%s' is not in the list",name);
    uint32_t host=rd32(kv,(size_t)at*TH_ENT+72);
    dp_step(p,"Track levels"); dp_touch(p,b); B=&dp_model(p)->b[b];
    DmRes *T=&B->rs[dm_res_index(B,host)];
    for(int k=0;k<dm_elem_count(B,T);k++){ int g= parts && np>0? parts[k] : k; if(g<0 || g>=nmt) continue;
        int ti=dm_res_index(B,dm_elem_target(B,T,k,NULL)); if(ti<0) continue;
        DmNode *x=dm_node_of(B,&B->rs[ti]); if(!x || x->n<72) continue;
        for(int L=0;L<3;L++) wr32(x->bytes,(size_t)L*24+0x0C,(uint32_t)lv16[g][L]); }
    dp_commit(p); return 0;
}
static int name_ok(const char *s){
    if(!s || !*s) return 0;
    for(;*s;s++) if(!((*s>='a'&&*s<='z')||(*s>='A'&&*s<='Z')||(*s>='0'&&*s<='9')||*s=='_')) return 0;
    return 1;
}
int op_theme_cue_set(DareThemeCue *out){
    static const char *const fam[3]={"Init","VolIn","VolOut"}; int n=0;
    for(int f=0;f<3;f++) for(int t=0;t<3;t++,n++){ long a=0,c=0,d=0;
        snprintf(out[n].prefix,sizeof out[n].prefix,"%s",fam[f]); out[n].track=t;
        op_cue_defaults(fam[f],t,&a,&c,&d); out[n].target16=(int32_t)a; out[n].fade16=(uint32_t)c; out[n].curve=(uint32_t)d; }
    return n;
}
/* what both theme ops take (keep[g]: track 0 may be empty, its audio kept); every WAV is read here, before
 * anything is written */
static int theme_input_check(const char (*mts)[3][1024], const uint32_t *keep, int nmt, const int *parts, int np, const DareThemeCue *cues, int ncue){
    if(nmt<1 || nmt>64) return op_fail("a theme has 1..64 MultiTracks");
    if(ncue<0 || ncue>32) return op_fail("a theme has at most 32 volume cues");
    if(np>256) return op_fail("a theme has at most 256 parts");
    for(int k=0;k<np;k++) if(parts[k]<0 || parts[k]>=nmt) return op_fail("part %d plays MultiTrack %d of %d",k+1,parts[k]+1,nmt);
    for(int k=0;k<ncue;k++){
        if(!name_ok(cues[k].prefix) || !strcmp(cues[k].prefix,"Play") || !strcmp(cues[k].prefix,"Stop")) return op_fail("'%s' is not a volume cue's name",cues[k].prefix);
        if(cues[k].track<0 || cues[k].track>2) return op_fail("a cue fades track 0, 1 or 2, not %d",cues[k].track);
        for(int j=0;j<k;j++) if(cues[j].track==cues[k].track && !strcasecmp(cues[j].prefix,cues[k].prefix)) return op_fail("%s on track %d is listed twice",cues[k].prefix,cues[k].track); }
    for(int g=0;g<nmt;g++){
        if(!mts[g][0][0]){ if(keep && keep[g]) continue; return op_fail("MultiTrack %d has no track 0",g+1); }
        if(seg_cached(mts[g])>=0) continue;
        for(int L=0;L<3;L++){
            if(!mts[g][L][0]) continue;
            long fr; int ch, rt; int16_t *pcm=op_read_wav(mts[g][L],&fr,&ch,&rt);
            if(!pcm) return op_fail("%s is not a 16-bit PCM WAV",mts[g][L]);
            free(pcm);
            if(ch!=1 && ch!=2) return op_fail("%s has %d channels; a track is mono or stereo",mts[g][L],ch); } }
    return 0;
}
/* the ids of pkgname's names nm[0..nn): the project's, and the missing minted into pkgname.uax in
 * one save (the package made when absent). fresh: refused when one already fires an event here. */
static int theme_names(DareProj *p, DmBank *B, const char *pkgname, char (*nm)[96], uint32_t *id, int nn, int fresh){
    int missing=0;
    for(int i=0;i<nn;i++){ char full[200]; snprintf(full,sizeof full,"%s.%s",pkgname,nm[i]); id[i]=0;
        for(int k=0;k<dp_nsym(p) && !id[i];k++){ uint32_t s=0; const char *x=dp_sym_at(p,k,&s); if(s && x && !strcasecmp(x,full)) id[i]=s; }
        if(fresh && id[i] && op_ev_by_id(B,id[i])>=0) return op_fail("%s is already in this sound map",full);
        if(!id[i]) missing++; }
    if(!missing) return 0;
    char dir[1400]; snprintf(dir,sizeof dir,"%s",dp_uax_dir(p)? dp_uax_dir(p) : "");   /* a copy: the reload rewrites the project's */
    if(!dir[0]) return op_fail("the project has no UAX folder");
    char path[1600]; snprintf(path,sizeof path,"%s/%s.uax",dir,pkgname);
    FILE *f=fopen(path,"rb"); if(f) fclose(f);
    if(!f){ int first=0; while(id[first]) first++;
        if(op_new_package(p,pkgname,nm[first],&id[first])) return 1;
        if(!--missing) return 0; }
    DareUaxPkg *u=dare_uaxpkg_open(path); if(!u) return op_fail("%s",dare_uaxpkg_error());
    int rc=0; char bak[1700]="";
    for(int i=0;i<nn && !rc;i++){ if(id[i]) continue;
        uint32_t v=op_next_name_id(p,u);
        if(!v){ rc=op_fail("no free event id left in %s",pkgname); break; }
        if(dare_uaxpkg_find(u,nm[i])>=0? dare_uaxpkg_set_id(u,nm[i],v) : dare_uaxpkg_add_sound(u,nm[i],v,NULL)) rc=op_fail("%s",dare_uaxpkg_error());
        else id[i]=v; }
    if(!rc && dare_uaxpkg_save(u,path,bak,sizeof bak)) rc=op_fail("%s",dare_uaxpkg_error());
    dare_uaxpkg_close(u);
    if(rc) return 1;
    if(bak[0]) dare_log(DARE_LOG_INFO,"uax: kept the previous package as %s\n",bak);
    if(dp_reload_symbols(p,dir)) return op_fail("%s",dp_error(p));
    return 0;
}
int op_import_theme(DareProj *p, int b, const char *pkgname, const char *name, const char *sfile,
                    const char (*mts)[3][1024], const int32_t (*lv16)[3], int nmt, const int *parts, int np,
                    int stop, long stopfade16, const DareThemeCue *cues, int ncue, uint32_t *out_play){
    op_clear_error();
    if(op_editable(p)) return 1;
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(!name_ok(pkgname)) return op_fail("a package is named with letters, digits and _ only");
    if(!name_ok(name) || strlen(name)>48) return op_fail("a theme is named with 1..48 letters, digits and _");
    { const uint8_t *kv; int n=th_list(B,&kv); for(int i=0;i<n;i++) if(!strcasecmp((const char*)kv+(size_t)i*TH_ENT,name)) return op_fail("this sound map already has a theme '%s'",name); }
    if(!sfile || !*sfile || strlen(sfile)>0x17 || strpbrk(sfile,"\\/")) return op_fail("the stream file is a name of 1..23 characters beside the container");
    { int beside; if(stream_check(p,sfile,&beside)) return 1; }
    if(theme_input_check(mts,NULL,nmt,parts,np,cues,ncue)) return 1;

    /* the names: Play_, Stop_, then the cues in their order */
    char nm[34][96]; uint32_t id[34]; int nn=0;
    snprintf(nm[nn++],96,"Play_%s",name);
    if(stop) snprintf(nm[nn++],96,"Stop_%s",name);
    for(int k=0;k<ncue;k++) snprintf(nm[nn++],96,"%s_%sTrack%d",cues[k].prefix,name,cues[k].track);
    if(theme_names(p,B,pkgname,nm,id,nn,1)) return 1;

    const int d0=dp_undo_depth(p);
    int rc=op_add_theme(p,b,name,sfile,id[0],stop? id[1] : 0,stopfade16,mts,nmt,np>0? parts : NULL,np);
    if(!rc && lv16) rc=theme_levels(p,b,name,lv16,nmt,parts,np);
    for(int k=0;k<ncue && !rc;k++) rc=op_add_cue(p,b,id[(stop? 2 : 1)+k],cues[k].target16,cues[k].fade16,cues[k].curve,(uint32_t)cues[k].track,NULL);
    if(rc){ char e[600]; snprintf(e,sizeof e,"%s",op_error()); while(dp_undo_depth(p)>d0 && !dp_undo(p)){} return op_fail("%s",e); }
    dp_step(p,"Compact stream"); stream_compact_in(p,sfile); dp_commit(p);
    dp_merge(p,dp_undo_depth(p)-d0,"New theme");
    if(out_play) *out_play=id[0];
    return 0;
}

/* a cue of the theme by its name: <prefix>_<name>Track<N> in the theme's package */
static int theme_cue_named(const char *full, const char *pkg, const char *name){
    size_t pl=strlen(pkg), nl=strlen(name);
    if(!full || strncasecmp(full,pkg,pl) || full[pl]!='.') return 0;
    const char *u=strchr(full+pl+1,'_');
    return u && u>full+pl+1 && !strncmp(u+1,name,nl) && !strncmp(u+1+nl,"Track",5) && u[6+nl]>='0' && u[6+nl]<='9' && !u[7+nl];
}
int op_theme_info(DareProj *p, int b, uint32_t play_id, char *pkg, char *name, char *sfile, uint32_t *host){
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    int pe=op_ev_by_id(B,play_id);
    if(pe<0 || rd32(B->ev[pe].rec,4)!=1 || B->ev[pe].a.kind!=DM_REF_RES) return op_fail("0x%08x is not a Play of this sound map",play_id);
    const uint32_t h=B->ev[pe].a.uid; const int hi=dm_res_index(B,h);
    if(hi<0 || rd32(B->rs[hi].rec,4)!=12) return op_fail("0x%08x does not play a Theme",play_id);
    const char *full=dp_event_name_hint(p,play_id,B->name), *dot= full? strchr(full,'.') : NULL;
    if(!dot || strncmp(dot+1,"Play_",5) || dot-full>=64 || strlen(dot+6)>=64) return op_fail("0x%08x has no Play_ name in the UAX",play_id);
    snprintf(pkg,64,"%.*s",(int)(dot-full),full); snprintf(name,64,"%s",dot+6);
    sfile[0]=0;
    for(int k=0;k<dm_elem_count(B,&B->rs[hi]) && !sfile[0];k++){ int t=dm_res_index(B,dm_elem_target(B,&B->rs[hi],k,NULL));
        if(t>=0 && rd32(B->rs[t].rec,4)==13){ memcpy(sfile,B->rs[t].rec+0x34,0x18); sfile[0x18]=0; } }
    if(!sfile[0]) return op_fail("this Theme plays no MultiTrack; only an ambiance theme is edited here");
    if(host) *host=h;
    return 0;
}
int op_edit_theme(DareProj *p, int b, uint32_t play_id, const char (*mts)[3][1024], const uint32_t *keep,
                  const int32_t (*lv16)[3], int nmt, const int *parts, int np, const DareThemeCue *cues, int ncue){
    op_clear_error();
    if(op_editable(p)) return 1;
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    char pkg[64], name[64], sfile[0x19]; uint32_t host=0;
    if(op_theme_info(p,b,play_id,pkg,name,sfile,&host)) return 1;
    if(theme_input_check(mts,keep,nmt,parts,np,cues,ncue)) return 1;
    for(int g=0;g<nmt;g++) if(keep[g]){ int t=dm_res_index(B,keep[g]); if(t<0 || rd32(B->rs[t].rec,4)!=13) return op_fail("MultiTrack %d is not one of this sound map's",g+1); }

    /* the cue names first: a .uax write is not undone, so it happens only once everything checks */
    char nm[32][96]; uint32_t id[32];
    for(int k=0;k<ncue;k++) snprintf(nm[k],96,"%s_%sTrack%d",cues[k].prefix,name,cues[k].track);
    int nenc=0; for(int g=0;g<nmt;g++) nenc+= mts[g][0][0]!=0;
    int beside=1; if(nenc && stream_check(p,sfile,&beside)) return 1;
    if(theme_names(p,B,pkg,nm,id,ncue,0)) return 1;

    /* the new audio, appended at align 4 to the stream file as the project has it */
    uint8_t *sf=NULL; size_t n=0; uint32_t off[64]={0}, sz[64]={0}, fr[64]={0}, rate[64]={0};
    if(nenc){ long sn=0; int own=0; uint8_t *sf0= beside? dp_file(p,sfile,&sn,&own) : NULL;
        size_t cap=(size_t)sn+(1u<<20); n=(size_t)sn; sf=(uint8_t*)malloc(cap); if(sn>0) memcpy(sf,sf0,(size_t)sn);
        if(own) free(sf0);
        for(int g=0;g<nmt;g++){ if(!mts[g][0][0]) continue;
            uint8_t *enc=NULL; size_t en=0; long f=0, r=0;
            if(encode_seg(mts[g],&enc,&en,&f,&r)){ free(sf); return 1; }
            size_t at=(n+3)&~(size_t)3;
            while(at+en>cap){ cap*=2; sf=(uint8_t*)realloc(sf,cap); }
            memset(sf+n,0,at-n); memcpy(sf+at,enc,en); n=at+en; free(enc);
            off[g]=(uint32_t)at; sz[g]=(uint32_t)en; fr[g]=(uint32_t)f; rate[g]= r? (uint32_t)r : 36000u; } }

    const int d0=dp_undo_depth(p);
    DmModel *m=dp_model(p);
    dp_step(p,"Edit theme"); dp_touch(p,-1); dp_touch(p,b); B=&m->b[b];
    if(nenc){ dp_set_file(p,sfile,sf,(long)n); free(sf); }
    /* the MultiTracks: kept, given new audio, or new */
    uint32_t mt[64], old[256]; int nold=0;
    { DmRes *T=&B->rs[dm_res_index(B,host)]; for(int k=0;k<dm_elem_count(B,T) && nold<256;k++) old[nold++]=dm_elem_target(B,T,k,NULL); }
    for(int g=0;g<nmt;g++){
        if(mts[g][0][0] && !keep[g]){
            DmNode *x=dm_new_node(m,B,-1); uint32_t nu=x->uid;
            x->et=13; x->stride=0; x->n=72; x->bytes=(uint8_t*)malloc(72); op_unhex(T_DESC,x->bytes,72);
            x->w=NULL; x->nw=0; x->wcap=0;
            DmRes *r=dm_new_res(m,B,-1); op_unhex(T_ET13,r->rec,DM_S2);
            wr32(r->rec,0,op_mint_res_id(p,b,play_id>>16));
            memset(r->rec+0x34,0,0x18); memcpy(r->rec+0x34,sfile,strlen(sfile));
            r->node=nu; r->inl=0; memset(&r->body,0,sizeof r->body); r->padn=0;
            mt[g]=r->uid;
        } else mt[g]=keep[g];
        DmRes *r=&B->rs[dm_res_index(B,mt[g])]; DmNode *x=dm_node_of(B,r);
        if(mts[g][0][0]){ wr32(r->rec,0x0C,sz[g]); wr32(r->rec,0x14,off[g]); wr32(r->rec,0x5C,off[g]); wr32(r->rec,0x64,sz[g]);
            for(int L=0;x && L<3;L++){ wr32(x->bytes,(size_t)L*24,rate[g]); wr32(x->bytes,(size_t)L*24+20,fr[g]); } }
        for(int L=0;x && lv16 && L<3;L++) wr32(x->bytes,(size_t)L*24+0x0C,(uint32_t)lv16[g][L]);
    }
    /* the parts, rebuilt; each lasts its MultiTrack's frames over its rate */
    {   DmRes *T=&B->rs[dm_res_index(B,host)]; uint32_t len=0; const int npl= np>0? np : nmt;
        while(dm_elem_count(B,T)>0) dm_elem_remove(B,T,dm_elem_count(B,T)-1);
        for(int k=0;k<npl;k++){ const int g= np>0? parts[k] : k; uint8_t el[52]; op_unhex(T_PART,el,52);
            const DmNode *x=dm_node_of(B,&B->rs[dm_res_index(B,mt[g])]); uint32_t rt= x? rd32(x->bytes,0) : 0, f= x? rd32(x->bytes,20) : 0;
            uint32_t d= rt? (uint32_t)(((uint64_t)f<<16)/rt) : 0; len+=d;
            wr32(el,0x1C,d); dm_elem_insert(B,&B->rs[dm_res_index(B,host)],k,el,mt[g]); }
        T=&B->rs[dm_res_index(B,host)]; wr32(T->rec,0x2C,(uint32_t)npl); wr32(T->rec,0x24,len); }
    /* a MultiTrack the theme no longer plays goes, unless another Theme plays it; its audio stays in the file */
    for(int i=0;i<nold;i++){ int used=0;
        for(int g=0;g<nmt && !used;g++) used= mt[g]==old[i];
        for(int r=0;r<B->nrs && !used;r++){ if(rd32(B->rs[r].rec,4)!=12 || B->rs[r].uid==host) continue;
            for(int k=0;k<dm_elem_count(B,&B->rs[r]) && !used;k++) used= dm_elem_target(B,&B->rs[r],k,NULL)==old[i]; }
        int t=dm_res_index(B,old[i]); if(!used && t>=0) dm_del_res(B,t); }
    /* the cues: the listed ones set, the theme's others removed */
    {   uint32_t rm[256]; int nrm=0;
        for(int e=0;e<B->nev && nrm<256;e++){ if(rd32(B->ev[e].rec,4)!=10) continue; const uint32_t eid=rd32(B->ev[e].rec,0);
            if(!theme_cue_named(dp_event_name_hint(p,eid,B->name),pkg,name)) continue;
            int listed=0; for(int k=0;k<ncue && !listed;k++) listed= id[k]==eid;
            if(!listed) rm[nrm++]=B->ev[e].uid; }
        for(int k=0;k<ncue;k++){ int e=op_ev_by_id(B,id[k]); if(e<0) continue; DmEvent *x=&B->ev[e];
            wr32(x->rec,0x0C,(uint32_t)cues[k].target16); wr32(x->rec,0x10,cues[k].fade16); wr32(x->rec,0x14,cues[k].curve); wr32(x->rec,0x18,(uint32_t)cues[k].track);
            x->b.raw=(uint32_t)cues[k].target16; }
        if(nrm) op_remove_events_in(p,b,rm,nrm,0,NULL,NULL); }
    {   const uint8_t *kv; int nt=th_list(B,&kv);
        for(int i=0;i<nt;i++) if(!strcasecmp((const char*)kv+(size_t)i*TH_ENT,name)){
            uint8_t *buf=(uint8_t*)malloc((size_t)nt*TH_ENT); memcpy(buf,kv,(size_t)nt*TH_ENT); wr32(buf,(size_t)i*TH_ENT+76,(uint32_t)nmt);
            dm_kv_set(&B->kv,"themes",buf,(uint32_t)nt*TH_ENT); free(buf); break; } }
    stream_compact_in(p,sfile);
    dp_commit(p);
    int rc=0;
    for(int k=0;k<ncue && !rc;k++){ B=&m->b[b]; if(op_ev_by_id(B,id[k])<0) rc=op_add_cue(p,b,id[k],cues[k].target16,cues[k].fade16,cues[k].curve,(uint32_t)cues[k].track,NULL); }
    if(rc){ char e[600]; snprintf(e,sizeof e,"%s",op_error()); while(dp_undo_depth(p)>d0 && !dp_undo(p)){} return op_fail("%s",e); }
    dp_merge(p,dp_undo_depth(p)-d0,"Edit theme");
    return 0;
}

int op_themes(DareProj *p, int b, char (*names)[64], uint32_t *ids, int *nsegs, int cap){
    op_clear_error();
    DmBank *B; if(op_bank(p,b,&B)) return -1;
    const uint8_t *kv; int n=th_list(B,&kv), o=0;
    for(int i=0;i<n && o<cap;i++,o++){ const uint8_t *q=kv+(size_t)i*TH_ENT;
        if(names) snprintf(names[o],64,"%.63s",(const char*)q);
        if(ids) ids[o]=rd32(q,64);
        if(nsegs) nsegs[o]=(int)rd32(q,76); }
    return o;
}

/* its events go, and with them everything only they reach; a map folder's stream file drops their audio */
int op_remove_theme(DareProj *p, int b, const char *name){
    op_clear_error();
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    const uint8_t *kv; int n=th_list(B,&kv), at=-1;
    for(int i=0;i<n;i++) if(name && !strcasecmp((const char*)kv+(size_t)i*TH_ENT,name)){ at=i; break; }
    if(at<0) return op_fail("this sound map has no theme '%s'",name?name:"");
    uint32_t ids[2]={rd32(kv,(size_t)at*TH_ENT+64),rd32(kv,(size_t)at*TH_ENT+68)}, evs[2+256]; int ne=0;
    for(int k=0;k<2;k++){ int i= ids[k]? op_ev_by_id(B,ids[k]) : -1; if(i>=0) evs[ne++]=B->ev[i].uid; }
    /* its cues go too: they name the theme only by <cue>_<name>Track<N> in the Play's package */
    {   const char *full=dp_event_name_hint(p,ids[0],B->name), *dot= full? strchr(full,'.') : NULL;
        if(dot && !strncmp(dot+1,"Play_",5) && dot-full<64 && strlen(dot+6)<64){
            char pkg[64], stem[64]; snprintf(pkg,sizeof pkg,"%.*s",(int)(dot-full),full); snprintf(stem,sizeof stem,"%s",dot+6);
            for(int e=0;e<B->nev && ne<2+256;e++)
                if(rd32(B->ev[e].rec,4)==10 && theme_cue_named(dp_event_name_hint(p,rd32(B->ev[e].rec,0),B->name),pkg,stem)) evs[ne++]=B->ev[e].uid; } }
    char tp[64], tn[64], sfile[0x19]=""; if(op_theme_info(p,b,ids[0],tp,tn,sfile,NULL)) sfile[0]=0;
    dp_step(p,"Remove theme"); dp_touch(p,b);
    if(ne && op_remove_events_in(p,b,evs,ne,1,NULL,NULL)){ dp_cancel(p); return 1; }
    if(sfile[0]) stream_compact_in(p,sfile);
    B=&dp_model(p)->b[b]; n=th_list(B,&kv);
    uint8_t *buf=(uint8_t*)malloc((size_t)(n?n:1)*TH_ENT); int k=0;
    for(int i=0;i<n;i++) if(i!=at){ memcpy(buf+(size_t)k*TH_ENT,kv+(size_t)i*TH_ENT,TH_ENT); k++; }
    dm_kv_set(&B->kv,"themes",k? buf : NULL,(uint32_t)k*TH_ENT); free(buf);
    dp_commit(p);
    return 0;
}

/* A theme minted against one STREAM.SS0 points past another that holds its segments elsewhere, and plays nothing.
 * Its MultiTracks are matched to segment headers [2, layers, size] by one common shift, else in order when the
 * file holds exactly as many headers of their sizes. One undo step. */
typedef struct { uint32_t uid, off, size; } RelinkMT;
static int rl_cmp(const void *a, const void *b){ const RelinkMT *x=(const RelinkMT*)a, *y=(const RelinkMT*)b; return x->off<y->off? -1 : x->off>y->off; }
static int rl_is_seg(const uint8_t *d, long n, long at, uint32_t size){
    if(at<0 || at+12>n || (at&3)) return 0;
    uint32_t w0=rd32(d,(size_t)at), w1=rd32(d,(size_t)at+4), w2=rd32(d,(size_t)at+8);
    return w0==2 && w1>=1 && w1<=4 && w2==size && (long)at+(long)size<=n;
}
int op_relink_streams(DareProj *p, int b, uint32_t res, int *out_n, char *msg, int msgcap){
    if(out_n) *out_n=0; if(msg && msgcap) msg[0]=0;
    DmBank *B; DmRes *r0; if(op_res(p,b,res,&B,&r0)) return 1;
    int ri=dm_res_index(B,res);
    uint8_t *mark=(uint8_t*)calloc((size_t)B->nrs+1,1); op_closure(B,ri,mark);
    RelinkMT mt[256]; int n=0; char sfile[0x19]="";
    for(int i=0;i<B->nrs && n<256;i++){ const DmRes *r=&B->rs[i]; if(!mark[i] || rd32(r->rec,4)!=13) continue;
        char nm[0x19]; memcpy(nm,r->rec+0x34,0x18); nm[0x18]=0;
        if(!sfile[0]) snprintf(sfile,sizeof sfile,"%s",nm);
        else if(strcasecmp(sfile,nm)){ free(mark); return op_fail("its MultiTracks name two stream files (%s, %s): re-point one Theme at a time",sfile,nm); }
        mt[n].uid=r->uid; mt[n].off=rd32(r->rec,0x14); mt[n].size=rd32(r->rec,0x0C); n++; }
    free(mark);
    if(!n) return op_fail("nothing streamed here: no MultiTrack under this resource");
    long fn=0; int own=0; uint8_t *d=dp_file(p,sfile,&fn,&own);
    if(!d) return op_fail("%s is not beside the container, the project or in the UAX folder",sfile);
    qsort(mt,(size_t)n,sizeof mt[0],rl_cmp);
    int ok_now=1; for(int k=0;k<n && ok_now;k++) ok_now=rl_is_seg(d,fn,(long)mt[k].off,mt[k].size);
    if(ok_now){ if(own) free(d); if(msg) snprintf(msg,(size_t)msgcap,"all %d segment(s) already start where their records say in %s",n,sfile); return 0; }
    long newoff[256]; int found=0;
    /* one common shift */
    for(long at=0; at+12<=fn && !found; at+=4){
        if(!rl_is_seg(d,fn,at,mt[0].size)) continue;
        long delta=at-(long)mt[0].off; int all=1;
        for(int k=0;k<n && all;k++){ newoff[k]=(long)mt[k].off+delta; all=rl_is_seg(d,fn,newoff[k],mt[k].size); }
        found=all; }
    /* as many headers of their sizes as MultiTracks, in order */
    if(!found){
        long cand[257]; int nc=0, k=0;
        for(long at=0; at+12<=fn && nc<=n; at+=4){
            if(rd32(d,(size_t)at)!=2) continue;
            int hit=0; for(int j=0;j<n && !hit;j++) hit=rl_is_seg(d,fn,at,mt[j].size);
            if(hit){ cand[nc++]=at; at+= (long)((rd32(d,(size_t)at+8)+3u)&~3u)-4; } }
        if(nc==n){ found=1; for(k=0;k<n && found;k++){ newoff[k]=cand[k]; found=rl_is_seg(d,fn,cand[k],mt[k].size); } }
        if(!found){ if(own) free(d);
            return op_fail("%s does not hold these %d segment(s): %d header(s) of their size(s) found, and no single shift of the old offsets lands on them",sfile,n,nc); }
    }
    if(own) free(d);
    dp_step(p,"Re-point streams"); dp_touch(p,b); B=&dp_model(p)->b[b];
    for(int k=0;k<n;k++){ DmRes *r=&B->rs[dm_res_index(B,mt[k].uid)]; wr32(r->rec,0x14,(uint32_t)newoff[k]); wr32(r->rec,0x5C,(uint32_t)newoff[k]); }
    if(out_n) *out_n=n;
    if(msg) snprintf(msg,(size_t)msgcap,"%d segment(s) re-pointed into %s (the first from 0x%x to 0x%lx)",n,sfile,mt[0].off,newoff[0]);
    dp_commit(p); return 0;
}
