/* A bank's external entities (common / region music, the level stream, the level's voice), each pointed at a
 * new file the project carries: Samples take its segments, mirrors follow, a resized body grows or is cut. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dare.h"
#include "ops_int.h"

enum { L_NONE=0, L_COMMON, L_REGION, L_STREAM, L_LEVELV, L_SOUND };
static const char *ENT[]={ "", "common_music", "region_music", "stream", "level_voice", "soundbank" };
/* russie was cut from retail but its EMusicRussie wiring is intact, so it is a valid target */
static const char *REGION[]={ "georgie","usa","russie","birmanie" };
/* per-region §1 music family: CombatA..D, StressA..D (CommonMusic.uax) */
static const uint32_t FAMILY[4][8]={
    { 0x50039,0x50037,0x50035,0x50036, 0x5001d,0x5001f,0x50021,0x50023 },
    { 0x5003a,0x5003b,0x5003e,0x5003d, 0x50025,0x50027,0x5002b,0x50029 },
    { 0x50009,0x5000a,0x5000c,0x5000d, 0x50003,0x50004,0x50006,0x50007 },
    { 0x50034,0x50032,0x50031,0x50030, 0x50015,0x50017,0x50019,0x5001b },
};
#define MAXSEG 512

static void lower(const char *s, char *out, int cap){ int i=0; for(;s[i] && i<cap-1;i++){ char c=s[i]; out[i]= c>='A'&&c<='Z'? (char)(c-'A'+'a') : c; } out[i]=0; }
static int ends(const char *s, const char *suf){ size_t a=strlen(s), b=strlen(suf); return a>=b && !strcmp(s+a-b,suf); }
static int is_stream_name(const char *lc){ return ends(lc,".ss0")||ends(lc,".ls0")||ends(lc,".ss2")||ends(lc,".ls2"); }
static void name50(const DmRes *r, char *lc, int cap){ char f[48]; op_res_name(r,f,sizeof f); lower(f,lc,cap); }
static void name34(const DmRes *r, char *out, int cap){
    int i=0; for(;i<0x18 && i<cap-1;i++){ char c=(char)r->rec[0x34+i]; if(!c) break; out[i]=c; } out[i]=0;
}
static void set_name34(DmRes *r, const char *name){ memset(r->rec+0x34,0,0x14); size_t L=strlen(name); if(L>0x13) L=0x13; memcpy(r->rec+0x34,name,L); }
static int fname_label(const char *lc){
    if(!lc[0]) return L_NONE;
    if(!strncmp(lc,"music_common",12)) return L_COMMON;
    if(!strncmp(lc,"music_",6)) return L_REGION;
    if(is_stream_name(lc)) return L_LEVELV;
    if(ends(lc,".wav")||ends(lc,".ima")) return L_SOUND;
    return L_NONE;
}
static int region_of(const char *name){ char lc[80]; lower(name,lc,sizeof lc); for(int r=0;r<4;r++) if(strstr(lc,REGION[r])) return r; return -1; }

/* terminals by name, then a node's owner from its members to a fixpoint, then the name */
static int* classify(const DmBank *B){
    int N=B->nrs; int *lab=(int*)calloc((size_t)N+1,sizeof(int));
    for(int i=0;i<N;i++){ const DmRes *r=&B->rs[i]; uint32_t et=rd32(r->rec,4);
        char s34[32]; name34(r,s34,sizeof s34);
        if(et==13 || !strncasecmp(s34,"stream",6)){ lab[i]=L_STREAM; continue; }
        if(et==12) continue;                          /* its name may be a loader label */
        char lc[64]; name50(r,lc,sizeof lc); int fl=fname_label(lc);
        if(fl){ lab[i]=fl; continue; }
        if((et==1 && !op_is_external(r)) || et==15) lab[i]=L_SOUND; }
    uint32_t u[256], v[256];
    for(int pass=0;pass<=N+1;pass++){ int changed=0;
        for(int i=0;i<N;i++){ if(lab[i] || !B->rs[i].node) continue;
            int n=dm_members(B,&B->rs[i],u,v,256), seen=L_NONE, uniq=1;
            for(int k=0;k<n && k<256;k++){ int j=dm_res_index(B,u[k]); if(j<0 || !lab[j]) continue; if(!seen) seen=lab[j]; else if(seen!=lab[j]){ uniq=0; break; } }
            if(seen && uniq){ lab[i]=seen; changed=1; } }
        if(!changed) break; }
    for(int i=0;i<N;i++) if(!lab[i]){ char lc[64]; name50(&B->rs[i],lc,sizeof lc); lab[i]=fname_label(lc); }
    return lab;
}
static int region_family(const DmBank *B){
    int best=-1, hit_best=0;
    for(int r=0;r<4;r++){ int hit=0; for(int e=0;e<B->nev;e++) for(int k=0;k<8;k++) if(rd32(B->ev[e].rec,0)==FAMILY[r][k]) hit++;
        if(hit>hit_best){ hit_best=hit; best=r; } }
    return hit_best>=4? best : -1;
}
static void dur_set(DmBank *B, int ri, int k, uint32_t frames){ dm_elem_set_value(B,&B->rs[ri],k,(uint32_t)(((uint64_t)frames*65536u)/36000u)); }

/* codec-8, else type-3 IMA tiled back to back (28-byte headers: byte 0 == 3, stereo flag @12 0/1, NES @14 == 10);
 * the >= 4 KB spacing rules out nibble data that happens to spell the signature */
static int music_segments(const uint8_t *d, long n, long *off, long *sz, long *fr, int *type3){
    int ns=0; *type3=0;
    if(!codec8_segment_table(d,(size_t)n,MAXSEG,off,sz,fr,&ns) && ns>0) return ns;
    ns=0;
    if(n>28 && d[0]==3){
        for(long i=0;i+28<=n && ns<MAXSEG;i++){ const uint8_t *h=d+i;
            if(h[0]!=3 || h[12]>1 || h[14]!=0 || h[15]!=10) continue;
            if(ns && i-off[ns-1]<4096) continue;
            off[ns++]=i; }
        for(int k=0;k<ns;k++){ long end= k+1<ns? off[k+1] : n;
            while(end>off[k]+28 && end-off[k]>1 && d[end-1]==0 && (end-off[k])%4!=1 && end-1>off[k]+28) end--;
            sz[k]=end-off[k];
            unsigned nes=(d[off[k]+14]<<8)|d[off[k]+15]; int st=d[off[k]+12]? 2 : 1;
            fr[k]=(long)nes+((sz[k]-28-(long)nes*2*st)*2)/st; }
        *type3= ns>0;
    }
    return ns;
}
/* STREAM.SS0: dword[0] == 2, dword[1] == 3, dword[2] == the segment's length, 4-byte aligned */
static int stream_segments(const uint8_t *d, size_t n, long *off, long *sz){
    int ns=0; size_t o=0;
    while(o+12<=n){ if(rd32(d,o)!=2u || rd32(d,o+4)!=3u) break; if(ns>=MAXSEG) return -1;
        off[ns]=(long)o; sz[ns]=(long)rd32(d,o+8); ns++; o=(o+(size_t)rd32(d,o+8)+3)&~(size_t)3; }
    return ns;
}
/* a segment's layer-0 sample count per channel (what the et-13 descriptor carries); -1 when the
 * layer is not type-3 IMA */
static long seg_frames(const uint8_t *seg, long n){
    if(n<24 || rd32(seg,0)!=2u) return -1;
    int nl=(int)rd32(seg,4); long ts=(long)rd32(seg,8);
    if(nl<1||nl>8||ts<24||ts>n) return -1;
    long pos=24, lw=0, end= ts<n? ts : n; uint8_t hdr[28]={0}; int got=0;
    while(pos+8+4*(long)nl<=end){ pos+=8; long o=pos+4*nl;
        for(int i=0;i<nl;i++){ uint32_t s=rd32(seg,(size_t)(pos+i*4));
            if(i==0){ if(!got && o+28<=n){ memcpy(hdr,seg+o,28); got=1; } if(o+(long)s<=n) lw+=s; }
            o+=s; }
        pos=o; }
    if(!got || lw<28 || rd32(hdr,0)==8u) return -1;
    int stereo=hdr[12]!=0; int nes=(hdr[14]<<8)|hdr[15];
    long w= stereo? ((long)nes*2+2*(lw-28-(long)nes*4))/2 : ((long)nes+2*(lw-28-(long)nes*2));
    return w>0? w : -1;
}

typedef struct { uint32_t uid, size, off; } Mirror;

static int replace_music(DareProj *p, int b, int label, const char *basenm, const uint8_t *fd, long fsz){
    DmModel *m=dp_model(p); DmBank *B=&m->b[b];
    long *off=(long*)malloc(MAXSEG*sizeof(long)), *sz=(long*)malloc(MAXSEG*sizeof(long)), *fr=(long*)malloc(MAXSEG*sizeof(long));
    int type3=0, nseg=music_segments(fd,fsz,off,sz,fr,&type3);
    int *lab=classify(B), N=B->nrs, rc=1;
    uint32_t *ext=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(N+1)); int next=0;
    int *asg=(int*)malloc(sizeof(int)*(size_t)(N+1));
    uint32_t sb_owner=0; int cur_pre=0, cur_sb=0, new_sb=0, n_append=0;
    #define BAIL(...) do{ op_fail(__VA_ARGS__); goto out; }while(0)
    if(!nseg) BAIL("%s is not a codec-8 or type-3 music file (no segments)",basenm);
    char newlc[80]; lower(basenm,newlc,sizeof newlc);

    /* an entity can span several files: the one of the new name, else the most used */
    char src[16][64]; int cnt[16], nsrc=0, pick=-1;
    for(int i=0;i<N;i++){ if(lab[i]!=label || !op_is_external(&B->rs[i])) continue;
        char lc[64]; name50(&B->rs[i],lc,sizeof lc); if(!lc[0]) continue; int s=-1;
        for(int j=0;j<nsrc;j++) if(!strcmp(src[j],lc)){ s=j; break; }
        if(s<0 && nsrc<16){ s=nsrc; snprintf(src[nsrc],64,"%s",lc); cnt[nsrc++]=0; }
        if(s>=0) cnt[s]++; }
    for(int j=0;j<nsrc;j++) if(!strcmp(src[j],newlc)) pick=j;
    if(pick<0) for(int j=0,best=-1;j<nsrc;j++) if(cnt[j]>best){ best=cnt[j]; pick=j; }
    char oldf[64]=""; if(pick>=0) snprintf(oldf,sizeof oldf,"%s",src[pick]);
    for(int i=0;i<N;i++){ if(lab[i]!=label || !op_is_external(&B->rs[i])) continue;
        char lc[64]; name50(&B->rs[i],lc,sizeof lc); if(!oldf[0] || !strcmp(lc,oldf)) ext[next++]=B->rs[i].uid; }
    if(!next) BAIL("sound map %s has no %s to replace",B->name,ENT[label]);
    int common_cueonly=0;
    if(label==L_COMMON && nseg!=next){
        int body=0; uint32_t u[256], v[256];
        for(int i=0;i<N && !body;i++){ if(!B->rs[i].node) continue; int n=dm_members(B,&B->rs[i],u,v,256); if(n<2) continue;
            int all=1; for(int k=0;k<n && all;k++){ int in=0; for(int j=0;j<next;j++) if(ext[j]==u[k]) in=1; if(!in) all=0; } if(all) body=1; }
        common_cueonly=!body; }

    if(nseg==next){ for(int k=0;k<next;k++) asg[k]=k; }
    else if(common_cueonly){
        /* a cue-only common (the cut maps) into a full retail common: each cue by its frame count */
        for(int k=0;k<next;k++){ long f=(long)rd32(B->rs[dm_res_index(B,ext[k])].rec,0x30); int hit=-1, nh=0;
            for(int j=0;j<nseg;j++) if(fr[j]==f){ hit=j; nh++; }
            if(nh!=1) BAIL("a common_music cue of %ld frames matches %d segment(s) of %s -- a cue-only sound map maps into a file only one segment per cue by frame count",f,nh,basenm);
            asg[k]=hit; }
    }
    else if(label==L_REGION || label==L_COMMON){
        /* the one variable-length container: StressB (family slot 5) or the Fisher loop */
        int sbi=-1; uint32_t u[256], v[256];
        if(label==L_REGION){
            int r=region_family(B); if(r<0) BAIL("a different segment count needs a recognizable region sound map (no §1 music family found)");
            int e=op_ev_by_id(B,FAMILY[r][5]); if(e>=0 && B->ev[e].a.kind==DM_REF_RES) sbi=dm_res_index(B,B->ev[e].a.uid);
        } else {
            int bestn=0;
            for(int i=0;i<N;i++){ if(!B->rs[i].node) continue; int n=dm_members(B,&B->rs[i],u,v,256); if(n<1) continue;
                int all=1; for(int k=0;k<n && all;k++){ int in=0; for(int j=0;j<next;j++) if(ext[j]==u[k]) in=1; if(!in) all=0; }
                if(all && n>bestn){ bestn=n; sbi=i; } }
            if(bestn<=1) BAIL("common_music on %s wires only single-segment cues (no Fisher body), but %s has %d segment(s); use a file of %d",B->name,basenm,nseg,next);
        }
        if(sbi<0 || !B->rs[sbi].node) BAIL("the variable %s body could not be found -- cannot resize",label==L_REGION?"stress":"Fisher");
        sb_owner=B->rs[sbi].uid;
        cur_sb=dm_members(B,&B->rs[sbi],u,v,256);
        int lo=-1, hi=-1;
        for(int k=0;k<next;k++){ int in=0; for(int q=0;q<cur_sb;q++) if(u[q]==ext[k]) in=1; if(in){ if(lo<0) lo=k; hi=k; } }
        if(lo<0 || hi-lo+1!=cur_sb) BAIL("the %s body is not one run of the file's segments -- cannot resize safely",label==L_REGION?"stress":"Fisher");
        cur_pre=lo; int cur_suf=next-(lo+cur_sb);
        new_sb=nseg-cur_pre-cur_suf;
        if(new_sb<1) BAIL("%s has %d segments: too few for a body (prefix %d, suffix %d)",basenm,nseg,cur_pre,cur_suf);
        for(int k=0;k<next;k++){
            if(k<cur_pre) asg[k]=k;
            else if(k<cur_pre+cur_sb){ int j=k-cur_pre; asg[k]= j<new_sb? cur_pre+j : -1; }
            else asg[k]=cur_pre+new_sb+(k-cur_pre-cur_sb); }
        n_append= new_sb>cur_sb? new_sb-cur_sb : 0;
    }
    else BAIL("%s has %d segments but the sound map's %s has %d; only region and common music change length",basenm,nseg,ENT[label],next);

    /* nothing is changed until here */
    {   int nx=next;
        uint32_t *oldfr=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(nx+1));
        Mirror *mm=(Mirror*)malloc(sizeof(Mirror)*(size_t)(nx+1)); int nmm=0;
        for(int k=0;k<nx;k++){ const DmRes *r=&B->rs[dm_res_index(B,ext[k])]; oldfr[k]=rd32(r->rec,0x30);
            if(asg[k]>=0){ mm[nmm].uid=(uint32_t)asg[k]; mm[nmm].size=rd32(r->rec,0x0C); mm[nmm].off=rd32(r->rec,0x14); nmm++; } }
        /* grown body records take a free sub-id no higher than the package's highest: the engine
         * sizes its parameter table to that at load ("Parameter ID is too big") */
        uint32_t tmpl_uid= n_append? ext[cur_pre] : 0, picks[256]; int npk=0;
        if(n_append){ uint32_t tid=rd32(B->rs[dm_res_index(B,tmpl_uid)].rec,0), pkg=tid&0xFFFF0000u, tsub=tid&0xFFFF, maxsub=0;
            for(int i=0;i<N;i++){ uint32_t id=rd32(B->rs[i].rec,0); if((id&0xFFFF0000u)==pkg && (id&0xFFFF)>maxsub) maxsub=id&0xFFFF; }
            uint8_t *used=(uint8_t*)calloc((size_t)maxsub+2,1);
            for(int i=0;i<N;i++){ uint32_t id=rd32(B->rs[i].rec,0); if((id&0xFFFF0000u)==pkg) used[id&0xFFFF]=1; }
            for(int i=0;i<B->nev;i++){ uint32_t id=rd32(B->ev[i].rec,0); if((id&0xFFFF0000u)==pkg && (id&0xFFFF)<=maxsub) used[id&0xFFFF]=1; }
            for(uint32_t s=tsub+1;s<=maxsub && npk<n_append;s++) if(!used[s]) picks[npk++]=pkg|s;
            for(uint32_t s=1;s<=tsub && npk<n_append;s++) if(!used[s]) picks[npk++]=pkg|s;
            free(used);
            if(npk<n_append){ free(oldfr); free(mm); BAIL("package 0x%04x has no free id at or below 0x%x for %d new body segment(s)",pkg>>16,maxsub,n_append); } }

        dp_touch(p,b); B=&m->b[b];
        int nset=0, nrel=0, ndrop=0;
        uint32_t codec= type3? 4 : 2, brate= type3? 36000 : 39600;
        for(int k=0;k<nx;k++){ int ri=dm_res_index(B,ext[k]); if(ri<0) continue; DmRes *r=&B->rs[ri];
            if(asg[k]<0) continue;
            int g=asg[k];
            wr32(r->rec,0x0C,(uint32_t)sz[g]); wr32(r->rec,0x14,(uint32_t)off[g]); wr32(r->rec,0x30,(uint32_t)fr[g]); wr32(r->rec,0x34,(uint32_t)sz[g]);
            /* external music is codec-8 at 36 kHz stereo, or type-3 IMA */
            if(label!=L_LEVELV){ wr32(r->rec,0x40,brate); wr32(r->rec,0x4C,codec); }
            op_set_res_name(r,basenm); nset++; }
        /* containers that name the old file mirror one of its segments */
        for(int i=0;i<B->nrs;i++){ DmRes *r=&B->rs[i]; if(op_is_external(r)) continue;
            char lc[64]; name50(r,lc,sizeof lc); if(!lc[0] || !oldf[0] || strcmp(lc,oldf)) continue;
            if(is_stream_name(lc)){ op_set_res_name(r,basenm); nrel++; }
            for(int q=0;q<nmm;q++) if(mm[q].off==rd32(r->rec,0x14) && mm[q].size==rd32(r->rec,0x0C)){
                wr32(r->rec,0x0C,(uint32_t)sz[mm[q].uid]); wr32(r->rec,0x14,(uint32_t)off[mm[q].uid]); nset++; break; } }
        /* the body: grown records inserted right after it, so it stays one run */
        uint32_t newu[256]; int nnew=0;
        if(n_append){ int at=dm_res_index(B,ext[cur_pre+cur_sb-1])+1; DmRes tm=B->rs[dm_res_index(B,tmpl_uid)];
            for(int g=0;g<n_append;g++){ int seg=cur_pre+cur_sb+g;
                DmRes *r=dm_new_res(m,B,at+g); uint32_t nu=r->uid; *r=tm; r->uid=nu; r->node=0;
                wr32(r->rec,0,picks[g]);
                wr32(r->rec,0x0C,(uint32_t)sz[seg]); wr32(r->rec,0x14,(uint32_t)off[seg]); wr32(r->rec,0x30,(uint32_t)fr[seg]); wr32(r->rec,0x34,(uint32_t)sz[seg]);
                wr32(r->rec,0x40,brate); wr32(r->rec,0x4C,codec); op_set_res_name(r,basenm);
                newu[nnew++]=nu; nset++; } }
        if(sb_owner && new_sb!=cur_sb){
            int oi=dm_res_index(B,sb_owner); DmNode *x=dm_node_of(B,&B->rs[oi]);
            uint8_t el[64]; memcpy(el,x->bytes,x->stride<64? x->stride : 64);
            while(dm_elem_count(B,&B->rs[oi])>new_sb) dm_elem_remove(B,&B->rs[oi],dm_elem_count(B,&B->rs[oi])-1);
            for(int g=0;g<nnew;g++) dm_elem_insert(B,&B->rs[oi],cur_sb+g,el,newu[g]);
            if(x->et==12) for(int q=0;q<new_sb;q++) dur_set(B,oi,q,(uint32_t)fr[cur_pre+q]); }
        /* surplus body records go once nothing plays them */
        for(int k=0;k<nx;k++) if(asg[k]<0){ int ri=dm_res_index(B,ext[k]); if(ri>=0 && !op_referrers(B,ext[k],NULL,0)){ dm_del_res(B,ri); ndrop++; } }
        /* a Theme part's duration is its segment's length in 36 kHz ticks */
        for(int i=0;i<B->nrs;i++){ if(rd32(B->rs[i].rec,4)!=12 || !B->rs[i].node) continue;
            uint32_t u[256], v[256]; int n=dm_members(B,&B->rs[i],u,v,256);
            for(int q=0;q<n && q<256;q++){ for(int k=0;k<nx;k++) if(ext[k]==u[q] && asg[k]>=0 && (uint32_t)fr[asg[k]]!=oldfr[k]){ dur_set(B,i,q,(uint32_t)fr[asg[k]]); break; } } }
        free(oldfr); free(mm);
        dare_log(DARE_LOG_INFO,"entity: %s on %s <- %s: %d segment record(s), %d container(s) renamed%s\n",ENT[label],B->name,basenm,nset,nrel,
                 n_append? ", body grown" : ndrop? ", body cut" : "");
    }
    /* a region's music plays only when its §1 family is that region's */
    if(label==L_REGION){ int to=region_of(basenm), from=region_family(B);
        if(to>=0 && from>=0 && to!=from){ int sw=0;
            for(int e=0;e<B->nev;e++) for(int k=0;k<8;k++) if(rd32(B->ev[e].rec,0)==FAMILY[from][k]){ wr32(B->ev[e].rec,0,FAMILY[to][k]); sw++; break; }
            dare_log(DARE_LOG_INFO,"entity: region %s -> %s: %d music event id(s); the level's .scl actor must name EMusic%c%s too\n",
                     REGION[from],REGION[to],sw,(char)(REGION[to][0]-'a'+'A'),REGION[to]+1); } }
    rc=0;
out:
    free(off); free(sz); free(fr); free(lab); free(ext); free(asg);
    return rc;
    #undef BAIL
}

/* what the PC engine checks an et-13 against: descriptor rows codec 4 (codec 2 is the "ADPCM file ... is too old"
 * refusal), +0x20 the retail 0x1a5e9, rate and frames following the file */
static void stream_normalize(DmBank *B, const char *basenm, const uint8_t *fd, long fsz, const long *off, int nseg){
    for(int i=0;i<B->nrs;i++){ DmRes *r=&B->rs[i]; if(rd32(r->rec,4)!=13) continue;
        char s[32]; name34(r,s,sizeof s); if(strcasecmp(s,basenm)) continue;
        wr32(r->rec,0x20,0x1a5e9u);
        long so=(long)rd32(r->rec,0x14), frames=-1;
        for(int g=0;g<nseg;g++) if(off[g]==so){ frames=seg_frames(fd+off[g],fsz-off[g]); break; }
        DmNode *x=dm_node_of(B,r); if(!x || x->n<72) continue;
        for(int k=0;k<3;k++){ uint8_t *row=x->bytes+k*24;
            uint32_t rate=rd32(row,0);
            if(rate<8000 || rate>48000) wr32(row,0,36000);
            wr32(row,8,4);
            if(frames>0) wr32(row,20,(uint32_t)frames); } }
}

/* native Theme parts for a track cut to 1 / 2 / 4 segments (ChineseEmbassy / KolaCell / retail) */
static const char *TAIL[3]={ "000000000000000000000000000000000000000000ffff0000000000004b000000ffff000000000000ffff00000000ffffffff",
                             "00000000000000000000000000000000000000000001000000000069c313000000ffff000000000000ffff00000000ffffffff",
                             "000000000000000000000000000000000000000000000000000000b16413000000ffff000000000000ffff00000000ffffffff" };
static const uint32_t TVAL[3]={ 4915200, 1295209, 1270961 };

static int replace_stream(DareProj *p, int b, const char *basenm, const uint8_t *fd, long fsz){
    DmModel *m=dp_model(p); DmBank *B=&m->b[b];
    if(strlen(basenm)>0x13) return op_fail("'%s' is longer than the 19 characters a MultiTrack's file name holds",basenm);
    long off[MAXSEG], sz[MAXSEG];
    int nseg=stream_segments(fd,(size_t)fsz,off,sz);
    if(nseg<=0) return op_fail("%s is not a STREAM.SS0 (each segment starts 2, 3, its length)",basenm);
    long exact=seg_frames(fd+off[0],fsz-off[0]);
    int *lab=classify(B);
    /* a track: an et-12 host and the et-13 segments after it; SC1 ships 1/2/4 segments, 1 or 2 tracks */
    enum { MAXTRK=8 };
    uint32_t host[MAXTRK], seg[MAXTRK][16]; int ns[MAXTRK], ntrk=0;
    for(int i=0;i<B->nrs;i++){ if(lab[i]!=L_STREAM) continue; uint32_t et=rd32(B->rs[i].rec,4);
        if(et==12){ if(ntrk<MAXTRK){ host[ntrk]=B->rs[i].uid; ns[ntrk]=0; ntrk++; } }
        else if(et==13 && ntrk>0 && ns[ntrk-1]<16) seg[ntrk-1][ns[ntrk-1]++]=B->rs[i].uid; }
    free(lab);
    int cur=0; for(int k=0;k<ntrk;k++) cur+=ns[k];
    if(!ntrk || !cur) return op_fail("sound map %s has no streamed Theme",B->name);

    if(nseg>cur){
        /* a second track would need a level (.scl) trigger to fire it */
        if(ntrk!=1 || nseg>4) return op_fail("%s has %d segments against the sound map's %d: one Theme grows up to 4; going further adds a Theme the level would have to fire",basenm,nseg,cur);
        int c=ns[0], nadd=nseg-c; int hi=dm_res_index(B,host[0]);
        if(!B->rs[hi].node || dm_elem_count(B,&B->rs[hi])<1) return op_fail("the streamed Theme has no parts to copy");
        uint32_t pkg=rd32(B->rs[dm_res_index(B,seg[0][0])].rec,0)&0xFFFF0000u, maxsub=0;
        for(int i=0;i<B->nrs;i++){ uint32_t id=rd32(B->rs[i].rec,0); if((id&0xFFFF0000u)==pkg && (id&0xFFFF)>maxsub) maxsub=id&0xFFFF; }
        long osz=(long)rd32(B->rs[dm_res_index(B,seg[0][0])].rec,0x0C);
        dp_touch(p,b); B=&m->b[b];
        for(int g=0;g<c;g++){ DmRes *r=&B->rs[dm_res_index(B,seg[0][g])];
            wr32(r->rec,0x0C,(uint32_t)sz[g]); wr32(r->rec,0x14,(uint32_t)off[g]); wr32(r->rec,0x5C,(uint32_t)off[g]); wr32(r->rec,0x64,(uint32_t)sz[g]); set_name34(r,basenm); }
        uint32_t all[16]; for(int g=0;g<c;g++) all[g]=seg[0][g];
        for(int j=0;j<nadd;j++){ int g=c+j; DmRes tm=B->rs[dm_res_index(B,seg[0][0])];
            DmNode *tx=dm_node_of(B,&tm); DmNode tn={0}; if(tx){ tn=*tx; }
            uint32_t nd=0;
            if(tx){ DmNode *x=dm_new_node(m,B,-1); nd=x->uid; *x=tn; x->uid=nd; x->bytes=(uint8_t*)malloc(tn.n?tn.n:1); memcpy(x->bytes,dm_node_of(B,&B->rs[dm_res_index(B,seg[0][0])])->bytes,tn.n);
                x->w=NULL; x->nw=0; x->wcap=0; }
            DmRes *r=dm_new_res(m,B,-1); uint32_t nu=r->uid; *r=tm; r->uid=nu; r->node=nd;
            wr32(r->rec,0,pkg|((maxsub+2*(uint32_t)(j+1))&0xFFFF));
            wr32(r->rec,0x0C,(uint32_t)sz[g]); wr32(r->rec,0x14,(uint32_t)off[g]); wr32(r->rec,0x5C,(uint32_t)off[g]); wr32(r->rec,0x64,(uint32_t)sz[g]); set_name34(r,basenm);
            all[g]=nu; }
        /* the descriptors' sample count must match the new audio or the engine overruns */
        {   static const uint8_t SIG[12]={0xa0,0x8c,0,0,0x10,0,0x02,0,0x04,0,0,0};
            for(int k=0;k<B->nnd;k++){ DmNode *x=&B->nd[k]; if(x->stride || x->n<24) continue;
                for(uint32_t q=0;q+24<=x->n;q++) if(!memcmp(x->bytes+q,SIG,12)){
                    uint32_t oc=rd32(x->bytes,q+20), nc= exact>0? (uint32_t)exact : (uint32_t)((double)oc*(double)sz[0]/(double)(osz?osz:1));
                    wr32(x->bytes,q+20,nc); } } }
        /* one Theme part per segment, each a copy of the first */
        hi=dm_res_index(B,host[0]); DmNode *x=dm_node_of(B,&B->rs[hi]);
        uint8_t el[52]; memcpy(el,x->bytes,52);
        while(dm_elem_count(B,&B->rs[hi])>0) dm_elem_remove(B,&B->rs[hi],0);
        for(int g=0;g<nseg;g++) dm_elem_insert(B,&B->rs[hi],g,el,all[g]);
        wr32(B->rs[hi].rec,0x2C,(uint32_t)nseg);
        stream_normalize(B,basenm,fd,fsz,off,nseg);
        dare_log(DARE_LOG_INFO,"entity: stream on %s: one Theme %d -> %d segment(s) from %s\n",B->name,c,nseg,basenm);
        return 0;
    }
    /* 1/2/4 segments are one track, 8 two; the last kept track may shrink to 1 or 2 */
    int want= nseg<=4? 1 : 2;
    if(want>ntrk) return op_fail("%s implies %d Theme(s) but the sound map has %d; a new Theme needs a level trigger",basenm,want,ntrk);
    int alloc[MAXTRK], acc=0, fits=1;
    for(int k=0;k<want;k++){ alloc[k]= k<want-1? ns[k] : nseg-acc; acc+=alloc[k];
        if(alloc[k]<1 || alloc[k]>ns[k]) fits=0;
        if(alloc[k]<ns[k] && alloc[k]!=1 && alloc[k]!=2) fits=0; }
    if(!fits || acc!=nseg) return op_fail("%d segment(s) do not fit the sound map's streamed Themes",nseg);
    dp_touch(p,b); B=&m->b[b];
    uint32_t drop[MAXTRK*17]; int nd=0, sidx=0;
    for(int k=0;k<ntrk;k++){
        if(k>=want){ drop[nd++]=host[k]; for(int s=0;s<ns[k];s++) drop[nd++]=seg[k][s]; continue; }
        for(int s=0;s<ns[k];s++){ if(s>=alloc[k]){ drop[nd++]=seg[k][s]; continue; }
            DmRes *r=&B->rs[dm_res_index(B,seg[k][s])]; int g=sidx++;
            wr32(r->rec,0x0C,(uint32_t)sz[g]); wr32(r->rec,0x14,(uint32_t)off[g]); wr32(r->rec,0x5C,(uint32_t)off[g]); wr32(r->rec,0x64,(uint32_t)sz[g]); set_name34(r,basenm); }
        if(alloc[k]<ns[k]){
            int t= alloc[k]==1? 0 : 1; static const int P2[5]={0,1,0,1,0};
            int np= alloc[k]==1? 1 : 5;
            int hi=dm_res_index(B,host[k]);
            while(dm_elem_count(B,&B->rs[hi])>0) dm_elem_remove(B,&B->rs[hi],0);
            for(int q=0;q<np;q++){ int s= alloc[k]==1? 0 : P2[q]; uint8_t el[52]; el[0]=(uint8_t)s; op_unhex(TAIL[t],el+1,51);
                dm_elem_insert(B,&B->rs[hi],q,el,seg[k][s]); dm_elem_set_value(B,&B->rs[hi],q,TVAL[t]); }
            wr32(B->rs[hi].rec,0x2C,(uint32_t)np); }
    }
    /* the dropped tracks' events go with them (and the Stops aimed at those) */
    if(nd){ uint32_t *evs=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(B->nev+1)); int ne=0;
        for(int i=0;i<B->nev;i++){ const DmEvent *e=&B->ev[i]; if(e->a.kind!=DM_REF_RES) continue; for(int q=0;q<nd;q++) if(e->a.uid==drop[q]){ evs[ne++]=e->uid; break; } }
        if(ne && op_remove_events_in(p,b,evs,ne,0,NULL,NULL)){ free(evs); return 1; }
        free(evs); B=&m->b[b];
        for(int q=0;q<nd;q++){ int ri=dm_res_index(B,drop[q]); if(ri>=0) dm_del_res(B,ri); } }
    stream_normalize(B,basenm,fd,fsz,off,nseg);
    dare_log(DARE_LOG_INFO,"entity: stream on %s: %d -> %d Theme(s), %d segment(s) from %s%s\n",B->name,ntrk,want,nseg,basenm,
             ntrk>want? "; the dropped Theme's level triggers now name nothing" : "");
    return 0;
}

int op_set_entity(DareProj *p, int b, const char *entity, const char *file){
    op_clear_error();
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    int label=0; for(int i=1;i<=5;i++) if(entity && !strcmp(entity,ENT[i])) label=i;
    if(!label) return op_fail("unknown entity '%s'",entity?entity:"");
    if(label==L_SOUND) return op_fail("a sound bank is replaced a sample at a time");
    if(!file || !*file) return op_fail("a replace needs the new file");
    const char *basenm=file; for(const char *c=file;*c;c++) if(*c=='/'||*c=='\\') basenm=c+1;
    if(strlen(basenm)>0x27) return op_fail("'%s' is longer than a record's file name",basenm);
    FILE *f=fopen(file,"rb"); if(!f) return op_fail("cannot open %s",file);
    fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
    uint8_t *d=(uint8_t*)malloc((size_t)(n>0?n:1)); if(!d || n<=0 || fread(d,1,(size_t)n,f)!=(size_t)n){ fclose(f); free(d); return op_fail("cannot read %s",file); }
    fclose(f);
    char label_s[48]; snprintf(label_s,sizeof label_s,"Replace %s",entity);
    dp_step(p,label_s); dp_touch(p,-1);
    int rc= label==L_STREAM? replace_stream(p,b,basenm,d,n) : replace_music(p,b,label,basenm,d,n);
    if(rc){ free(d); dp_cancel(p); return 1; }
    dp_set_file(p,basenm,d,n); free(d);
    char key[40]; snprintf(key,sizeof key,"entity.%s",entity);
    dm_kv_set(&dp_model(p)->b[b].kv,key,basenm,(uint32_t)strlen(basenm)+1);
    dp_commit(p);
    return 0;
}
int op_get_entity(DareProj *p, int b, const char *entity, char *file, int cap){
    if(file && cap) file[0]=0;
    DmBank *B; if(op_bank(p,b,&B) || !entity) return 0;
    char key[40]; snprintf(key,sizeof key,"entity.%s",entity);
    uint32_t L; const uint8_t *v=dm_kv_get(&B->kv,key,&L); if(!v || !L) return 0;
    snprintf(file,(size_t)cap,"%.*s",(int)L,(const char*)v);
    return 1;
}
