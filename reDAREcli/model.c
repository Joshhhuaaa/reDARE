/* The container model: load, write, and a bank's state as bytes. References are held as uids, not
 * positions, so no edit renumbers anything; the writer assigns the positions. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dare.h"
#include "model.h"

#define rd32 dm_rd
#define wr32 dm_wr

static uint32_t align4(uint32_t n){ return (n+3u)&~3u; }

typedef struct { uint8_t *d; uint32_t n, cap; } Buf;
static void bput(Buf *b, const void *s, uint32_t k){
    if(!k) return;
    if(b->n+k>b->cap){ while(b->n+k>b->cap) b->cap=b->cap? b->cap*2 : 4096; b->d=(uint8_t*)realloc(b->d,b->cap); }
    if(s) memcpy(b->d+b->n,s,k); else memset(b->d+b->n,0,k);
    b->n+=k;
}
static void bput32(Buf *b, uint32_t v){ uint8_t t[4]; wr32(t,0,v); bput(b,t,4); }

#define GROW(arr,n,cap) do{ if((n)>=(cap)){ (cap)=(cap)?(cap)*2:64; (arr)=realloc((arr),(size_t)(cap)*sizeof *(arr)); } }while(0)

static int is_inline(const uint8_t *rec){
    if(rd32(rec,4)!=1) return 0;
    char nm[45]; int i=0; for(;i<0x2C;i++){ char c=(char)rec[0x50+i]; if(!c) break; nm[i]=c; } nm[i]=0;
    size_t L=strlen(nm);
    if(L>=4){ const char *e=nm+L-4; if(!strcasecmp(e,".ss0")||!strcasecmp(e,".ls0")||!strcasecmp(e,".ss2")||!strcasecmp(e,".ls2")) return 0; }
    return 1;
}
static int s4_classtag(uint32_t codec){ return codec==2u || codec==4u; }
static int s4_region_of(uint32_t codec, const uint32_t *tag, int G){
    if(G<=1) return 0;
    uint32_t want=(uint32_t)s4_classtag(codec);
    for(int g=0;g<G;g++) if(tag[g]==want) return g;
    return 0;
}
static int node_stride(uint32_t et){ return et==4?4 : et==8?8 : et==10?12 : et==12?52 : 0; }

/* CT resource types: 1 Sample, 2 Sequence, 3 Switch, 4 Random, 5 Theme, 7 MultiLayer, 8 silence; an owner's
 * +0x0C is its §3 offset. `dia` is DmBank.ct: 1 Chaos Theory, 2 Double Agent v2 Xbox (adds a type 6 MultiTrack). */
static int ct_owner(int dia, uint32_t et){ return et==2||et==3||et==4||et==5||et==7||(dia==2 && et==6); }
static int ct_stride(int dia, uint32_t et){
    if(dia==2) return et==2?4 : et==3?8 : et==4?12 : et==5?16 : 0;
    return et==2?4 : et==3?8 : et==4?16 : et==5?20 : 0; }
static int ct_cntoff(int dia, uint32_t et){ if(dia==2) return (et==2||et==5)? 0x2C : 0x1C; return (et==2||et==5)? 0x28 : 0x18; }
static int ct_valoff(int dia, uint32_t et){ if(dia==2) return et==3||et==4? 4 : et==5? 12 : -1; return et==3||et==4? 4 : et==5? 16 : -1; }
static uint32_t ct_s1(int dia){ return dia==2? DM_DA2X_S1 : DM_CT_S1; }
static uint32_t ct_s2(int dia){ return dia==2? DM_DA2X_S2 : DM_CT_S2; }
static uint32_t ct_nameoff(int dia){ return dia==2? 0x4C : 0x54; }

int dm_ev_index(const DmBank *b, uint32_t uid){ for(int i=0;i<b->nev;i++) if(b->ev[i].uid==uid) return i; return -1; }
int dm_res_index(const DmBank *b, uint32_t uid){ for(int i=0;i<b->nrs;i++) if(b->rs[i].uid==uid) return i; return -1; }
int dm_node_index(const DmBank *b, uint32_t uid){ for(int i=0;i<b->nnd;i++) if(b->nd[i].uid==uid) return i; return -1; }
const char* dm_game_name(const DmModel *m){
    return !m? "" : m->dialect==DM_SCCT? "Chaos Theory" : m->dialect==DM_SCDA2X? "Double Agent v2 (Xbox)" : "Splinter Cell / Pandora Tomorrow"; }
uint32_t dm_ev_size(const DmBank *b){ return b->ct==2? DM_DA2X_S1 : b->ct==1? DM_CT_S1 : DM_S1; }
uint32_t dm_res_size(const DmBank *b){ return b->ct==2? DM_DA2X_S2 : b->ct==1? DM_CT_S2 : DM_S2; }
int dm_fix_bank(const DmModel *m){ for(int i=0;i<m->nb;i++) if(m->b[i].type==1) return i; return -1; }

static int ct_members(const DmBank *b, const DmRes *r, uint32_t *uid, uint32_t *val, int cap){
    if(!r->node) return 0;
    int k=dm_node_index(b,r->node); if(k<0) return 0;
    const DmNode *x=&b->nd[k];
    uint32_t et=rd32(r->rec,4), st= et==7? 28 : (uint32_t)ct_stride(b->ct,et);
    if(!st || et!=x->et) return 0;
    uint32_t cnt=rd32(r->rec,(size_t)ct_cntoff(b->ct,et));
    int n=0, vo=ct_valoff(b->ct,et);
    for(uint32_t e=0;e<cnt && e*st+4<=x->n;e++){
        uint32_t off=e*st; int w=-1;
        for(int j=0;j<x->nw;j++) if(x->w[j].off==off && (x->w[j].kind==DM_W_RES||x->w[j].kind==DM_W_FIXRES)){ w=j; break; }
        if(w<0) continue;
        if(n<cap){
            if(uid) uid[n]=x->w[w].v;
            if(val) val[n]= vo>=0 && off+(uint32_t)vo+4<=x->n? rd32(x->bytes,off+(uint32_t)vo) : et==2? e : 0;
            /* DA's Theme part holds a float duration: given as 16.16, as every other value is */
            if(val && b->ct==2 && et==5 && vo>=0 && off+(uint32_t)vo+4<=x->n){ uint32_t raw=rd32(x->bytes,off+(uint32_t)vo); float f; memcpy(&f,&raw,4); val[n]=(uint32_t)(int32_t)(f*65536.0f); }
        }
        n++;
    }
    return n;
}

int dm_members(const DmBank *b, const DmRes *r, uint32_t *uid, uint32_t *val, int cap){
    if(b->ct) return ct_members(b,r,uid,val,cap);
    if(!r->node) return 0;
    int k=dm_node_index(b,r->node); if(k<0) return 0;
    const DmNode *x=&b->nd[k];
    uint32_t et=rd32(r->rec,4), st= et==14? 28 : x->stride;
    if(!st || (et!=x->et && et!=14)) return 0;
    uint32_t cnt= et==14? rd32(r->rec,0x1C) : x->n/st;
    int n=0;
    for(uint32_t e=0;e<cnt && e*st+4<=x->n;e++){
        uint32_t off=e*st; int w=-1;
        for(int j=0;j<x->nw;j++) if(x->w[j].off==off && x->w[j].kind==DM_W_RES){ w=j; break; }
        if(w<0) continue;
        if(n<cap){
            if(uid) uid[n]=x->w[w].v;
            if(val) val[n]= et==10||et==8? rd32(x->bytes,off+4) : et==12? rd32(x->bytes,off+28) : et==4? e : 0;
        }
        n++;
    }
    return n;
}

/* uid -> position, for the writer: one sorted table per bank */
typedef struct { uint32_t uid; int pos; } UidPos;
static int cmp_up(const void *a, const void *b){ uint32_t x=((const UidPos*)a)->uid, y=((const UidPos*)b)->uid; return x<y?-1:x>y; }
typedef struct { UidPos *ev, *rs, *nd; int nev, nrs, nnd; } Index;
static void index_build(const DmBank *b, Index *x){
    x->nev=b->nev; x->nrs=b->nrs; x->nnd=b->nnd;
    x->ev=(UidPos*)malloc(sizeof(UidPos)*(size_t)(b->nev+1));
    x->rs=(UidPos*)malloc(sizeof(UidPos)*(size_t)(b->nrs+1));
    x->nd=(UidPos*)malloc(sizeof(UidPos)*(size_t)(b->nnd+1));
    for(int i=0;i<b->nev;i++){ x->ev[i].uid=b->ev[i].uid; x->ev[i].pos=i; }
    for(int i=0;i<b->nrs;i++){ x->rs[i].uid=b->rs[i].uid; x->rs[i].pos=i; }
    for(int i=0;i<b->nnd;i++){ x->nd[i].uid=b->nd[i].uid; x->nd[i].pos=i; }
    qsort(x->ev,(size_t)b->nev,sizeof(UidPos),cmp_up);
    qsort(x->rs,(size_t)b->nrs,sizeof(UidPos),cmp_up);
    qsort(x->nd,(size_t)b->nnd,sizeof(UidPos),cmp_up);
}
static int index_find(const UidPos *t, int n, uint32_t uid){
    int lo=0, hi=n-1;
    while(lo<=hi){ int mid=(lo+hi)/2; if(t[mid].uid==uid) return t[mid].pos; if(t[mid].uid<uid) lo=mid+1; else hi=mid-1; }
    return -1;
}
static void index_free(Index *x){ free(x->ev); free(x->rs); free(x->nd); }

uint32_t dm_blob_add(DmModel *m, const uint8_t *d, uint32_t n){
    GROW(m->blob,m->nblob,m->blobcap);
    DmBlob *b=&m->blob[m->nblob]; b->d=(uint8_t*)malloc(n?n:1); if(n) memcpy(b->d,d,n); b->n=n; b->saved=0;
    return (uint32_t)m->nblob++;
}
const uint8_t* dm_body(const DmModel *m, const DmBody *b){
    if(!b || b->blob>=(uint32_t)m->nblob) return NULL;
    const DmBlob *x=&m->blob[b->blob];
    if((uint64_t)b->off+b->n > x->n) return NULL;
    return x->d+b->off;
}

/* An SC1 Xbox beta inline Sample is codec 1 with an Xbox IMA body (36 bytes per 64 frames per channel, intro
 * and loop in their own slots); the rest of the record is PC's PCM shape, and the two sizes never coincide. */
static uint32_t xima_bytes(uint32_t frames, uint32_t ch){ return (frames+63u)/64u*36u*ch; }
int dm_sc1_is_xbox_ima(const DmRes *r){
    if(!r || !r->inl || rd32(r->rec,4)!=1 || rd32(r->rec,0x4C)!=1) return 0;
    uint32_t ch=rd32(r->rec,0x48)>>16; if(ch<1||ch>2) ch=1;
    uint32_t a=rd32(r->rec,0x30), b=rd32(r->rec,0x38), sz=rd32(r->rec,0x0C);
    if(!a && !b) return 0;
    return sz==xima_bytes(a,ch)+xima_bytes(b,ch) && sz!=(a+b)*2u*ch && r->body.n>=sz;
}
int dm_sc1_xbox_to_pcm(DmModel *m, int bank, int *failed){
    int n=0, bad=0;
    if(!m || m->dialect!=DM_SC1){ if(failed) *failed=0; return 0; }
    for(int bi=0;bi<m->nb;bi++){ if(bank>=0 && bi!=bank) continue; DmBank *B=&m->b[bi];
        for(int i=0;i<B->nrs;i++){ DmRes *r=&B->rs[i]; if(!dm_sc1_is_xbox_ima(r)) continue;
            uint32_t ch=rd32(r->rec,0x48)>>16; if(ch<1||ch>2) ch=1;
            uint32_t a=rd32(r->rec,0x30), b=rd32(r->rec,0x38), ia=xima_bytes(a,ch), ib=xima_bytes(b,ch);
            const uint8_t *src=dm_body(m,&r->body); if(!src){ bad++; continue; }
            uint32_t bytes=(a+b)*2u*ch;
            int16_t *pcm=(int16_t*)calloc((size_t)(a+b)*ch+1,sizeof(int16_t)); if(!pcm){ bad++; continue; }
            int ok=1, ns;
            if(a){ int16_t *x=dare_decode_xbox_ima(src,ia,(int)ch,a,&ns); if(x){ memcpy(pcm,x,(size_t)(ns<(int)(a*ch)? ns : (int)(a*ch))*2); free(x); if(ns<(int)(a*ch)) ok=0; } else ok=0; }
            if(b){ int16_t *x=dare_decode_xbox_ima(src+ia,ib,(int)ch,b,&ns); if(x){ memcpy(pcm+(size_t)a*ch,x,(size_t)(ns<(int)(b*ch)? ns : (int)(b*ch))*2); free(x); if(ns<(int)(b*ch)) ok=0; } else ok=0; }
            if(!ok){ free(pcm); bad++; continue; }
            uint32_t blob=dm_blob_add(m,(const uint8_t*)pcm,bytes); free(pcm);
            B=&m->b[bi]; r=&B->rs[i];
            r->body.blob=blob; r->body.off=0; r->body.n=bytes;
            r->padn=(uint8_t)(((bytes+3u)&~3u)-bytes); memset(r->pad,0,sizeof r->pad);
            wr32(r->rec,0x0C,bytes); wr32(r->rec,0x34,a? a*2u*ch : 0); wr32(r->rec,0x3C,b? b*2u*ch : 0);
            B->dirty=1; n++;
        }
    }
    if(failed) *failed=bad;
    return n;
}

static void node_word(DmNode *n, uint32_t off, uint8_t kind, uint32_t v, uint32_t d, uint32_t raw);
static int cmp_word(const void *a, const void *b);

#define INSERT_AT(arr,n,cap,at,T) do{ GROW(arr,n,cap); if((at)<0||(at)>(n)) (at)=(n); \
    memmove((arr)+(at)+1,(arr)+(at),sizeof(T)*(size_t)((n)-(at))); memset((arr)+(at),0,sizeof(T)); (n)++; }while(0)
DmEvent* dm_new_event(DmModel *m, DmBank *b, int at){ INSERT_AT(b->ev,b->nev,b->evcap,at,DmEvent); b->ev[at].uid=m->next_uid++; return &b->ev[at]; }
DmRes*   dm_new_res(DmModel *m, DmBank *b, int at){ INSERT_AT(b->rs,b->nrs,b->rscap,at,DmRes); b->rs[at].uid=m->next_uid++; return &b->rs[at]; }
DmNode*  dm_new_node(DmModel *m, DmBank *b, int at){ INSERT_AT(b->nd,b->nnd,b->ndcap,at,DmNode); b->nd[at].uid=m->next_uid++; return &b->nd[at]; }
void dm_del_event(DmBank *b, int i){ if(i<0||i>=b->nev) return; memmove(b->ev+i,b->ev+i+1,sizeof(DmEvent)*(size_t)(b->nev-i-1)); b->nev--; }
void dm_del_node(DmBank *b, int i){ if(i<0||i>=b->nnd) return; free(b->nd[i].bytes); free(b->nd[i].w); memmove(b->nd+i,b->nd+i+1,sizeof(DmNode)*(size_t)(b->nnd-i-1)); b->nnd--; }
void dm_del_res(DmBank *b, int i){
    if(i<0||i>=b->nrs) return;
    uint32_t nu=b->rs[i].node;
    memmove(b->rs+i,b->rs+i+1,sizeof(DmRes)*(size_t)(b->nrs-i-1)); b->nrs--;
    if(nu){ int shared=0; for(int k=0;k<b->nrs;k++) if(b->rs[k].node==nu){ shared=1; break; }
        if(!shared) dm_del_node(b,dm_node_index(b,nu)); }
}
DmNode* dm_node_of(DmBank *b, const DmRes *r){ if(!r->node) return NULL; int k=dm_node_index(b,r->node); return k<0? NULL : &b->nd[k]; }
int dm_elem_count(const DmBank *b, const DmRes *owner){
    if(b->ct) return ct_members(b,owner,NULL,NULL,0);
    if(!owner->node) return 0; int k=dm_node_index(b,owner->node); if(k<0||!b->nd[k].stride) return 0;
    return (int)(b->nd[k].n/b->nd[k].stride);
}
/* CT / DA: the count lives in the owner's record, and a node may run past count strides (stale tail bytes),
 * which an edit leaves alone. No owner shares its node, so an edit is that owner's alone. */
static DmNode* ct_list(DmBank *b, DmRes *owner, uint32_t *st, uint32_t *cnt){
    uint32_t et=rd32(owner->rec,4);
    if(!ct_stride(b->ct,et)) return NULL;
    DmNode *x=dm_node_of(b,owner); if(!x || x->et!=et) return NULL;
    *st=(uint32_t)ct_stride(b->ct,et); *cnt=rd32(owner->rec,(size_t)ct_cntoff(b->ct,et));
    if((uint64_t)(*cnt)*(*st)>x->n) return NULL;
    return x;
}
static int ct_elem_insert(DmBank *b, DmRes *owner, int k, const uint8_t *bytes, uint32_t uid, int fix){
    uint32_t st,cnt; DmNode *x=ct_list(b,owner,&st,&cnt); if(!x) return 1;
    if(k<0||(uint32_t)k>cnt) k=(int)cnt;
    uint32_t at=(uint32_t)k*st;
    uint8_t *nb=(uint8_t*)realloc(x->bytes,x->n+st); if(!nb) return 1; x->bytes=nb;
    memmove(x->bytes+at+st,x->bytes+at,x->n-at); memcpy(x->bytes+at,bytes,st); x->n+=st;
    for(int w=0;w<x->nw;w++) if(x->w[w].off>=at) x->w[w].off+=st;
    node_word(x,at,fix? DM_W_FIXRES : DM_W_RES,uid,0,rd32(bytes,0)&0xC0000000u);
    qsort(x->w,(size_t)x->nw,sizeof(DmWord),cmp_word);
    wr32(owner->rec,(size_t)ct_cntoff(b->ct,x->et),cnt+1);
    return 0;
}
static int ct_elem_remove(DmBank *b, DmRes *owner, int k){
    uint32_t st,cnt; DmNode *x=ct_list(b,owner,&st,&cnt); if(!x) return 1;
    if(k<0||(uint32_t)k>=cnt) return 1;
    uint32_t at=(uint32_t)k*st;
    memmove(x->bytes+at,x->bytes+at+st,x->n-at-st); x->n-=st;
    int o=0; for(int w=0;w<x->nw;w++){ if(x->w[w].off>=at && x->w[w].off<at+st) continue; DmWord t=x->w[w]; if(t.off>=at+st) t.off-=st; x->w[o++]=t; } x->nw=o;
    wr32(owner->rec,(size_t)ct_cntoff(b->ct,x->et),cnt-1);
    return 0;
}
/* a value as every reader gives it: 16.16 (a weight, a Theme part's seconds) or a case number; DA's
 * Theme part stores its seconds as a float */
static int ct_elem_set_value(DmBank *b, DmRes *owner, int k, uint32_t value){
    uint32_t st,cnt; DmNode *x=ct_list(b,owner,&st,&cnt); if(!x) return 1;
    int vo=ct_valoff(b->ct,x->et); if(vo<0 || k<0 || (uint32_t)k>=cnt) return 1;
    if(b->ct==2 && x->et==5){ float f=(float)((double)(int32_t)value/65536.0); memcpy(&value,&f,4); }
    wr32(x->bytes,(size_t)k*st+(size_t)vo,value); return 0;
}
int dm_ct_elem_insert(DmBank *b, DmRes *owner, int k, const uint8_t *bytes, uint32_t uid, int fix){ return b->ct? ct_elem_insert(b,owner,k,bytes,uid,fix) : 1; }
int dm_elem_stride(const DmBank *b, const DmRes *owner){
    uint32_t et=rd32(owner->rec,4);
    if(b->ct) return ct_stride(b->ct,et);
    return node_stride(et);
}
/* the element at position k: its target and whether that sits in the fix bank (0 when unresolved) */
uint32_t dm_elem_target(const DmBank *b, const DmRes *owner, int k, int *fix){
    if(fix) *fix=0;
    if(!owner->node) return 0; int i=dm_node_index(b,owner->node); if(i<0) return 0;
    const DmNode *x=&b->nd[i]; uint32_t st=(uint32_t)dm_elem_stride(b,owner); if(!st) st=x->stride; if(!st) return 0;
    uint32_t at=(uint32_t)k*st;
    for(int w=0;w<x->nw;w++) if(x->w[w].off==at && (x->w[w].kind==DM_W_RES||x->w[w].kind==DM_W_FIXRES)){ if(fix) *fix= x->w[w].kind==DM_W_FIXRES; return x->w[w].v; }
    return 0;
}
static int value_off(uint32_t et){ return et==10||et==8? 4 : et==12? 28 : -1; }
/* a Theme's length (+0x24, what the engine reports as its duration) is the sum of its parts' */
static void theme_len(DmRes *owner, const DmNode *x){ uint32_t s=0; for(uint32_t o=0;o+x->stride<=x->n;o+=x->stride) s+=rd32(x->bytes,o+28); wr32(owner->rec,0x24,s); }
int dm_elem_insert(DmBank *b, DmRes *owner, int k, const uint8_t *bytes, uint32_t uid){
    if(b->ct) return ct_elem_insert(b,owner,k,bytes,uid,0);
    DmNode *x=dm_node_of(b,owner); if(!x || !x->stride) return 1;
    uint32_t st=x->stride, n=x->n/st;
    if(k<0||(uint32_t)k>n) k=(int)n;
    uint32_t at=(uint32_t)k*st;
    x->bytes=(uint8_t*)realloc(x->bytes,x->n+st);
    memmove(x->bytes+at+st,x->bytes+at,x->n-at); memcpy(x->bytes+at,bytes,st); x->n+=st;
    for(int w=0;w<x->nw;w++) if(x->w[w].off>=at) x->w[w].off+=st;
    node_word(x,at,DM_W_RES,uid,0,rd32(bytes,0)&0xC0000000u);
    qsort(x->w,(size_t)x->nw,sizeof(DmWord),cmp_word);
    /* a Theme's outro is an offset into its own parts */
    if(x->et==12){ uint32_t ro=rd32(owner->rec,0x30); if(ro!=0xFFFFFFFFu && ro>=at) wr32(owner->rec,0x30,ro+st); theme_len(owner,x); }
    return 0;
}
int dm_elem_remove(DmBank *b, DmRes *owner, int k){
    if(b->ct) return ct_elem_remove(b,owner,k);
    DmNode *x=dm_node_of(b,owner); if(!x || !x->stride) return 1;
    uint32_t st=x->stride, n=x->n/st;
    if(k<0||(uint32_t)k>=n) return 1;
    uint32_t at=(uint32_t)k*st;
    memmove(x->bytes+at,x->bytes+at+st,x->n-at-st); x->n-=st;
    int o=0; for(int w=0;w<x->nw;w++){ if(x->w[w].off>=at && x->w[w].off<at+st) continue; DmWord t=x->w[w]; if(t.off>=at+st) t.off-=st; x->w[o++]=t; } x->nw=o;
    if(x->et==12){ uint32_t ro=rd32(owner->rec,0x30); if(ro!=0xFFFFFFFFu && ro>at) wr32(owner->rec,0x30,ro-st); theme_len(owner,x); }
    return 0;
}
int dm_elem_set_value(DmBank *b, DmRes *owner, int k, uint32_t value){
    if(b->ct) return ct_elem_set_value(b,owner,k,value);
    DmNode *x=dm_node_of(b,owner); if(!x || !x->stride) return 1;
    int vo=value_off(x->et); if(vo<0) return 1;
    if(k<0||(uint32_t)k>=x->n/x->stride) return 1;
    wr32(x->bytes,(size_t)k*x->stride+(size_t)vo,value);
    if(x->et==12) theme_len(owner,x);
    return 0;
}

const uint8_t* dm_kv_get(const DmKVs *k, const char *key, uint32_t *n){
    for(int i=0;i<k->n;i++) if(!strcmp(k->e[i].key,key)){ if(n) *n=k->e[i].n; return k->e[i].v; }
    if(n) *n=0; return NULL;
}
void dm_kv_set(DmKVs *k, const char *key, const void *v, uint32_t n){
    int at=-1; for(int i=0;i<k->n;i++) if(!strcmp(k->e[i].key,key)) at=i;
    if(!v){ if(at>=0){ free(k->e[at].key); free(k->e[at].v); k->e[at]=k->e[--k->n]; } return; }
    if(at<0){ GROW(k->e,k->n,k->cap); at=k->n++; k->e[at].key=strdup(key); k->e[at].v=NULL; }
    free(k->e[at].v); k->e[at].v=(uint8_t*)malloc(n?n:1); if(n) memcpy(k->e[at].v,v,n); k->e[at].n=n;
}
void dm_kv_clear(DmKVs *k){ for(int i=0;i<k->n;i++){ free(k->e[i].key); free(k->e[i].v); } free(k->e); k->e=NULL; k->n=k->cap=0; }

static void node_word(DmNode *n, uint32_t off, uint8_t kind, uint32_t v, uint32_t d, uint32_t raw){
    GROW(n->w,n->nw,n->wcap);
    DmWord *w=&n->w[n->nw++]; w->off=off; w->kind=kind; w->v=v; w->d=d; w->raw=raw;
}
static int cmp_word(const void *a, const void *b){ uint32_t x=((const DmWord*)a)->off, y=((const DmWord*)b)->off; return x<y?-1:x>y; }

/* the node holding §3 offset `o` (starts ascending), or -1 */
static int node_at(const uint32_t *st, int ns, uint32_t s3n, uint32_t o){
    if(o>=s3n) return -1;
    int lo=0, hi=ns-1, best=-1;
    while(lo<=hi){ int mid=(lo+hi)/2; if(st[mid]<=o){ best=mid; lo=mid+1; } else hi=mid-1; }
    return best;
}

/* a MultiLayer: 0x1C-byte layers [resource, effect count, effect list], 0x18-byte effects [.., .., coordinate
 * count, coordinate list], 8-byte coordinates; lists are absolute §3 offsets. Returns 0 when the walk stays in §3. */
static int decode_multilayer(DmNode *x, uint32_t beg, uint32_t count, const uint8_t *s3, uint32_t s3n,
                             const uint32_t *st, const uint32_t *nuid, int ns, const DmBank *B){
    if(count==0 || count>64 || (uint64_t)count*28>x->n) return 1;
    for(uint32_t k=0;k<count;k++){
        uint32_t o=k*28, v=rd32(x->bytes,o), mi=v&0x3FFFFFFFu;
        if(v<0xFFFFFFFEu && mi<(uint32_t)B->nrs) node_word(x,o,DM_W_RES,B->rs[mi].uid,0,v);
        uint32_t ne=rd32(x->bytes,o+4), el=rd32(x->bytes,o+8);
        if(!ne) continue;
        if(ne>16 || (uint64_t)el+(uint64_t)ne*24>s3n) return 1;
        int t=node_at(st,ns,s3n,el); if(t<0) return 1;
        node_word(x,o+8,DM_W_PTR,nuid[t],el-st[t],el);
        for(uint32_t e=0;e<ne;e++){
            uint32_t eo=el+e*24;
            uint32_t nc=rd32(s3,eo+8), cl=rd32(s3,eo+12);
            if(eo<beg || eo+24>beg+x->n) continue;          /* another node's effect: its own walk covers it */
            if(!nc) continue;
            if(nc>256 || (uint64_t)cl+(uint64_t)nc*8>s3n) return 1;
            int c=node_at(st,ns,s3n,cl); if(c<0) return 1;
            node_word(x,eo-beg+12,DM_W_PTR,nuid[c],cl-st[c],cl);
        }
    }
    qsort(x->w,(size_t)x->nw,sizeof(DmWord),cmp_word);
    return 0;
}

static int load_bank(DmModel *m, DmBank *B, const uint8_t *d, uint32_t n, uint32_t doo, uint32_t next_base){
    B->type=rd32(d,doo); B->field4=rd32(d,doo+4);
    uint32_t base=rd32(d,doo+8), manif=rd32(d,doo+12);
    memcpy(B->name32,d+doo+0x10,32);
    int k=0; for(;k<32 && k<(int)sizeof B->name-1;k++){ if(!B->name32[k]) break; B->name[k]=(char)B->name32[k]; } B->name[k]=0;
    if((uint64_t)base+0x24>n || (uint64_t)base+manif>n || next_base<base+manif || next_base>n){ snprintf(m->err,sizeof m->err,"bank %s: descriptor out of range",B->name); return 1; }
    const uint8_t *blk=d+base;
    B->hflag=rd32(blk,0); B->h18=rd32(blk,0x18);
    uint32_t grpOff=rd32(blk,4), grpCnt=rd32(blk,8), resOff=rd32(blk,0x0C), resCnt=rd32(blk,0x10);
    uint32_t s4Off=rd32(blk,0x14), s3Off=rd32(blk,0x1C), s3n=rd32(blk,0x20);
    long s1st= grpCnt? ((long)resOff-(long)grpOff)/(long)grpCnt : DM_S1;
    long s2st= resCnt? ((long)s3Off-(long)resOff)/(long)resCnt : DM_S2;
    if(s2st==0x78) m->xbox=1;
    if(s1st!=DM_S1 || (s2st!=DM_S2 && s2st!=0x78)){
        snprintf(m->err,sizeof m->err,"bank %s: a %ld-byte event and %ld-byte resource record -- not an SC1 PC or Xbox bank",B->name,s1st,s2st);
        return 1; }
    if((uint64_t)s3Off+s3n>manif || s4Off>manif || (uint64_t)grpOff+(uint64_t)grpCnt*DM_S1>manif || (uint64_t)resOff+(uint64_t)resCnt*(uint64_t)s2st>manif){
        snprintf(m->err,sizeof m->err,"bank %s: sections out of range",B->name); return 1; }

    for(uint32_t i=0;i<grpCnt;i++){
        GROW(B->ev,B->nev,B->evcap); DmEvent *e=&B->ev[B->nev++]; memset(e,0,sizeof *e);
        e->uid=m->next_uid++; memcpy(e->rec,blk+grpOff+(size_t)i*DM_S1,DM_S1);
        e->a.raw=rd32(e->rec,8); e->b.raw=rd32(e->rec,12);
    }
    for(uint32_t i=0;i<resCnt;i++){
        GROW(B->rs,B->nrs,B->rscap); DmRes *r=&B->rs[B->nrs++]; memset(r,0,sizeof *r);
        r->uid=m->next_uid++;
        const uint8_t *src=blk+resOff+(size_t)i*(size_t)s2st;
        if(s2st==0x78){ memcpy(r->rec,src,0x78); wr32(r->rec,0x78,1); wr32(r->rec,0x7C,0xFFFFFFFFu); }
        else memcpy(r->rec,src,DM_S2);
    }

    /* §4: the shape the writer keeps, and where each inline body sits */
    const uint8_t *s4=blk+s4Off; long s4n=(long)manif-(long)s4Off;
    B->s4len=(int)s4n;
    B->s4h0= s4n>=4? rd32(s4,0) : 0xFFFFFFFFu; B->s4h1= s4n>=8? rd32(s4,4) : 0x14u; B->s4h4= s4n>=20? rd32(s4,16) : 1u;
    uint32_t s4cnt= s4n>=12? rd32(s4,8) : 0;
    long pe=20+(long)s4cnt*8;
    {   long gap= s4n>=16? (s4n-16)-pe : -1;
        int haveT= s4n>=36 && pe+16<=s4n && gap>=0 && gap%16==0;
        B->G= haveT? (int)(gap/16)+1 : 0; if(B->G>8) B->G=8;
        for(int g=0;g<B->G;g++) B->tag[g]=rd32(s4,(size_t)pe+(size_t)g*16); }
    {   long gap=(s4n-16)-pe;
        int rG=(s4n>=36 && pe+16<=s4n && gap>=0 && gap%16==0)? (int)(gap/16)+1 : 1; if(rG>8) rG=8;
        long rstart[8]={0}; uint32_t rtag[8]={0};
        for(int g=1; g<rG; g++) rstart[g]=rstart[g-1]+(long)((pe+(long)(g-1)*16+8<=s4n)? rd32(s4,(size_t)(pe+(g-1)*16+4)) : 0u);
        for(int g=0; g<rG; g++) rtag[g]=(pe+(long)g*16+4<=s4n)? rd32(s4,(size_t)(pe+g*16)) : 0u;
        int *reg=(int*)malloc(sizeof(int)*(resCnt+1)); long *off=(long*)malloc(sizeof(long)*(resCnt+1));
        for(uint32_t i=0;i<resCnt;i++){ reg[i]=-1; off[i]=0; }
        for(uint32_t q=0;q<s4cnt && 20+(long)q*8+8<=s4n;q++){
            uint32_t idx=rd32(s4,20+(size_t)q*8)&0x3FFFFFFFu, o=rd32(s4,20+(size_t)q*8+4);
            if(idx>=resCnt) continue;
            reg[idx]=s4_region_of(rd32(B->rs[idx].rec,0x4C),rtag,rG); off[idx]=(long)o; }
        long encBase=(long)base+(long)manif, encLen=(long)next_base-encBase, cur=0;
        for(uint32_t i=0;i<resCnt;i++){
            DmRes *r=&B->rs[i]; if(!is_inline(r->rec)) continue;
            uint32_t dsz=rd32(r->rec,0x0C);
            long pos= reg[i]>=0? rstart[reg[i]]+off[i] : cur;
            if(pos<0) pos=0; if(pos>encLen) pos=encLen;
            long take=(long)dsz; if(pos+take>encLen) take=encLen-pos;
            r->inl=1; r->body.blob=0; r->body.off=(uint32_t)(encBase+pos); r->body.n=(uint32_t)take;
            r->padn=(uint8_t)(align4((uint32_t)take)-(uint32_t)take);
            for(int p=0;p<r->padn;p++){ long at=pos+take+p; r->pad[p]= at<encLen? d[encBase+at] : 0; }
            cur+=(long)align4(dsz);
        }
        free(reg); free(off);
    }

    /* §3: one node per distinct start, spanning to the next strictly greater start */
    const uint8_t *s3=blk+s3Off;
    {   uint32_t *st=(uint32_t*)malloc(sizeof(uint32_t)*(resCnt+2)); int ns=0;
        for(uint32_t i=0;i<resCnt;i++){ uint32_t et=rd32(B->rs[i].rec,4), o=rd32(B->rs[i].rec,0x10);
            if((et==4||et==8||et==10||et==12||et==13||et==14) && o<s3n) st[ns++]=o; }
        for(int a=1;a<ns;a++){ uint32_t t=st[a]; int c=a-1; while(c>=0 && st[c]>t){ st[c+1]=st[c]; c--; } st[c+1]=t; }
        int u=0; for(int a=0;a<ns;a++) if(!u || st[a]!=st[u-1]) st[u++]=st[a]; ns=u;
        if(s3n && (!ns || st[0]>0)){ for(int a=ns;a>0;a--) st[a]=st[a-1]; st[0]=0; ns++; }   /* bytes no resource owns */
        uint32_t *nuid=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(ns+1));
        for(int a=0;a<ns;a++){
            GROW(B->nd,B->nnd,B->ndcap); DmNode *x=&B->nd[B->nnd++]; memset(x,0,sizeof *x);
            x->uid=m->next_uid++; nuid[a]=x->uid;
            uint32_t beg=st[a], end= a+1<ns? st[a+1] : s3n;
            x->n=end-beg; x->bytes=(uint8_t*)malloc(x->n?x->n:1); memcpy(x->bytes,s3+beg,x->n);
            for(uint32_t i=0;i<resCnt;i++){ uint32_t et=rd32(B->rs[i].rec,4), o=rd32(B->rs[i].rec,0x10);
                if(o==beg && (et==4||et==8||et==10||et==12||et==13||et==14)){
                    if(!x->et){ x->et=et; x->stride=(uint32_t)node_stride(et); }
                    B->rs[i].node=x->uid; } }
        }
        for(int a=0;a<ns;a++){
            DmNode *x=&B->nd[a]; uint32_t beg=st[a];
            if(x->stride){
                for(uint32_t o=0;o+x->stride<=x->n;o+=x->stride){
                    uint32_t v=rd32(x->bytes,o), mi=v&0x3FFFFFFFu;
                    if(mi<resCnt) node_word(x,o,DM_W_RES,B->rs[mi].uid,0,v); }
                /* a Theme's outro word, when it is not an element's own word 0 */
                if(x->et==12) for(uint32_t i=0;i<resCnt;i++){ if(B->rs[i].node!=x->uid) continue;
                    uint32_t ro=rd32(B->rs[i].rec,0x30);
                    if(ro!=0xFFFFFFFFu && ro+4<=x->n && ro%52){ uint32_t v=rd32(x->bytes,ro), mi=v&0x3FFFFFFFu;
                        if(mi<resCnt) node_word(x,ro,DM_W_RES,B->rs[mi].uid,0,v); }
                    break; }
            } else if(x->et==14){
                uint32_t cnt=0;
                for(uint32_t i=0;i<resCnt;i++) if(B->rs[i].node==x->uid){ cnt=rd32(B->rs[i].rec,0x1C); break; }
                if(decode_multilayer(x,beg,cnt,s3,s3n,st,nuid,ns,B)){
                    /* not a shape the walk knows: the positional rules */
                    x->nw=0;
                    for(uint32_t o=0;o+4<=x->n;o+=4){
                        uint32_t v=rd32(x->bytes,o), fl=v&0xC0000000u, mi=v&0x3FFFFFFFu;
                        if(fl){ if(mi<resCnt) node_word(x,o,DM_W_RES,B->rs[mi].uid,0,v); continue; }
                        if(mi>=beg && mi<beg+x->n){ node_word(x,o,DM_W_PTR,x->uid,mi-beg,v); continue; }
                        int hit=-1; for(int j=0;j<ns;j++) if(j!=a && st[j]==mi){ hit=j; break; }
                        if(hit>=0){ node_word(x,o,DM_W_PTR,nuid[hit],0,v); continue; }
                        if(mi<resCnt) node_word(x,o,DM_W_RES,B->rs[mi].uid,0,v);
                    }
                    dare_log(DARE_LOG_INFO,"model: %s: a MultiLayer at §3 0x%x does not decode; its words are classified by position\n",B->name,beg);
                }
            }
        }
        free(st); free(nuid);
    }
    return 0;
}

/* CT §4: G sub-blocks, each a 20-byte head [tag, pair off, pair count, region off, region count], its pairs
 * [index, offset] and at most one region [0, size, size, data base]; pair offsets run align4 over the bodies. */
static int sort_u32(const void *a, const void *b){ uint32_t x=*(const uint32_t*)a, y=*(const uint32_t*)b; return x<y?-1:x>y; }

static uint32_t align800(uint32_t n){ return (n+0x7FFu)&~0x7FFu; }

/* DA v2 Xbox §4: SC1's single table, regions [tag, size rounded to 0x800, size, data base]; bodies lie back to
 * back in a region, tag 1 holds codec 1 / 3, and regions and the manifest end zero-padded on 0x800. */
static int da_class(const uint8_t *rec){ return rd32(rec,0x48)!=0; }

static int load_bank_ct(DmModel *m, DmBank *B, const uint8_t *d, uint32_t n, uint32_t doo, uint32_t next_base, int dia){
    B->ct=(uint8_t)dia;
    const uint32_t S1=ct_s1(dia), S2=ct_s2(dia), NO=ct_nameoff(dia);
    B->type=rd32(d,doo); B->field4=rd32(d,doo+4);
    uint32_t base=rd32(d,doo+8), manif=rd32(d,doo+12);
    memcpy(B->name32,d+doo+0x10,36);
    int k=0; for(;k<36 && k<(int)sizeof B->name-1;k++){ if(!B->name32[k]) break; B->name[k]=(char)B->name32[k]; } B->name[k]=0;
    if((uint64_t)base+0x2C>n || (uint64_t)base+manif>n || next_base<base+manif || next_base>n){ snprintf(m->err,sizeof m->err,"bank %s: descriptor out of range",B->name); return 1; }
    const uint8_t *blk=d+base;
    uint32_t g1=rd32(blk,4), ne=rd32(blk,8), r1=rd32(blk,0x0C), nr=rd32(blk,0x10), s4o, s3o, s3n, H;
    B->hflag=rd32(blk,0);
    if(dia==2){ H=0x2C; s3o=rd32(blk,0x14); s4o=rd32(blk,0x1C); s3n=rd32(blk,0x28); B->h18=rd32(blk,0x20);
        uint8_t hx[8]; wr32(hx,0,rd32(blk,0x18)); wr32(hx,4,rd32(blk,0x24)); dm_kv_set(&B->kv,"da.hdr",hx,8); }
    else { H=0x24; s4o=rd32(blk,0x14); s3o=rd32(blk,0x1C); s3n=rd32(blk,0x20); B->h18=rd32(blk,0x18); }
    if(g1!=H || (uint64_t)r1!=(uint64_t)g1+(uint64_t)ne*S1 || (uint64_t)s3o!=(uint64_t)r1+(uint64_t)nr*S2
       || (uint64_t)s4o!=(uint64_t)s3o+s3n || s4o>manif){
        snprintf(m->err,sizeof m->err,"bank %s: the sections are not laid out as a %s bank's",B->name,dia==2? "Double Agent v2 Xbox" : "Chaos Theory"); return 1; }

    B->ev=(DmEvent*)calloc((size_t)ne+1,sizeof(DmEvent)); B->evcap=(int)ne+1;
    for(uint32_t i=0;i<ne;i++){ DmEvent *e=&B->ev[B->nev++];
        e->uid=m->next_uid++; memcpy(e->rec,blk+g1+(size_t)i*S1,S1);
        e->a.raw=rd32(e->rec,8); e->b.raw=rd32(e->rec,12); }
    B->rs=(DmRes*)calloc((size_t)nr+1,sizeof(DmRes)); B->rscap=(int)nr+1;
    for(uint32_t i=0;i<nr;i++){ DmRes *r=&B->rs[B->nrs++];
        r->uid=m->next_uid++; memcpy(r->rec,blk+r1+(size_t)i*S2,S2);
        r->sub=0xFFFFFFFFu; r->ord=0xFFFFFFFFu; }

    /* §4 and the inline bodies */
    const uint8_t *s4=blk+s4o; uint32_t s4n=manif-s4o;
    const uint8_t *data=d+base+manif; uint32_t datan=next_base-(base+manif);
    if(dia==2){
        if(s4n<20){ snprintf(m->err,sizeof m->err,"bank %s: §4 is too short",B->name); return 1; }
        uint32_t pc=rd32(s4,8), pe=rd32(s4,12), G=rd32(s4,16);
        if(rd32(s4,4)!=0x14 || pe!=20+pc*8 || G>8 || (uint64_t)pe+(uint64_t)G*16>s4n){ snprintf(m->err,sizeof m->err,"bank %s: §4 is not a shape this build reads",B->name); return 1; }
        for(uint32_t q=pe+G*16;q<s4n;q++) if(s4[q]){ snprintf(m->err,sizeof m->err,"bank %s: §4's padding is not zero",B->name); return 1; }
        B->s4h0=rd32(s4,0); B->G=(int)G; B->s4len=(int)s4n;
        uint32_t rstart[8], rsize[8], dat=0;
        for(uint32_t g=0;g<G;g++){ B->tag[g]=rd32(s4,pe+g*16); rstart[g]=dat; rsize[g]=rd32(s4,pe+g*16+8);
            if(rd32(s4,pe+g*16+4)!=align800(rsize[g])){ snprintf(m->err,sizeof m->err,"bank %s: a §4 region's rounded size is not its size rounded to 0x800",B->name); return 1; }
            for(uint32_t q=rsize[g];q<align800(rsize[g]) && dat+q<datan;q++) if(data[dat+q]){ snprintf(m->err,sizeof m->err,"bank %s: a region's padding is not zero",B->name); return 1; }
            dat+=align800(rsize[g]); }
        if(dat!=datan){ snprintf(m->err,sizeof m->err,"bank %s: §4's regions describe %u bytes of data, the bank has %u",B->name,dat,datan); return 1; }
        for(uint32_t q=0;q<pc;q++){
            uint32_t idx=rd32(s4,20+q*8)&0x3FFFFFFFu, off=rd32(s4,20+q*8+4);
            if(idx>=nr){ snprintf(m->err,sizeof m->err,"bank %s: a §4 pair names resource %u of %u",B->name,idx,nr); return 1; }
            DmRes *r=&B->rs[idx];
            uint32_t g=0, want=(uint32_t)da_class(r->rec);
            if(G>1) for(uint32_t t=0;t<G;t++) if(B->tag[t]==want){ g=t; break; }
            uint32_t sz=rd32(r->rec,8);
            if(G==0 || (uint64_t)off+sz>rsize[g]){ snprintf(m->err,sizeof m->err,"bank %s: an inline body runs past its region",B->name); return 1; }
            r->inl=1; r->sub=g; r->ord=q; r->padn=0;
            r->body.blob=0; r->body.off=base+manif+rstart[g]+off; r->body.n=sz;
        }
    } else {
    uint32_t G= s4n>=20? rd32(s4,4)/20 : 0;
    if(G>8 || (uint64_t)G*20>s4n){ snprintf(m->err,sizeof m->err,"bank %s: §4 has %u sub-blocks -- not a shape this build reads",B->name,G); return 1; }
    B->G=(int)G; B->s4len=(int)s4n;
    uint32_t dat=0;
    for(uint32_t g=0;g<G;g++){
        const uint8_t *h=s4+g*20;
        B->tag[g]=rd32(h,0);
        uint32_t po=rd32(h,4), pc=rd32(h,8), ro=rd32(h,12), rc=rd32(h,16);
        if((uint64_t)po+(uint64_t)pc*8>s4n || (uint64_t)ro+(uint64_t)rc*16>s4n || rc>1){ snprintf(m->err,sizeof m->err,"bank %s: §4 sub-block %u is out of range",B->name,g); return 1; }
        uint32_t rsize= rc? rd32(s4,ro+4) : 0;
        for(uint32_t q=0;q<pc;q++){
            uint32_t idx=rd32(s4,po+q*8)&0x3FFFFFFFu, off=rd32(s4,po+q*8+4);
            if(idx>=nr){ snprintf(m->err,sizeof m->err,"bank %s: a §4 pair names resource %u of %u",B->name,idx,nr); return 1; }
            DmRes *r=&B->rs[idx];
            uint32_t sz=rd32(r->rec,8);
            if((uint64_t)dat+off+sz>datan){ snprintf(m->err,sizeof m->err,"bank %s: an inline body runs past the data",B->name); return 1; }
            r->inl=1; r->sub=g; r->ord=q;
            r->body.blob=0; r->body.off=base+manif+dat+off; r->body.n=sz;
            r->padn=(uint8_t)(align4(sz)-sz);
            for(int p=0;p<r->padn;p++){ uint64_t at=(uint64_t)dat+off+sz+(uint64_t)p; r->pad[p]= at<datan? data[at] : 0; }
        }
        dat+=rsize;
    }
    if(dat!=datan){ snprintf(m->err,sizeof m->err,"bank %s: §4's regions describe %u bytes of data, the bank has %u",B->name,dat,datan); return 1; }
    }

    /* §3: a node at offset 0, at every owner's +0x0C and at every +0x54 (a name) */
    const uint8_t *s3=blk+s3o;
    uint32_t *st=(uint32_t*)malloc(sizeof(uint32_t)*(2*(size_t)nr+2)); int ns=0;
    st[ns++]=0;
    /* the file name: every record's on CT; a Sample's and a MultiTrack's only on DA, whose other
     * records keep values there that are not §3 offsets (a Theme's 2) */
    for(uint32_t i=0;i<nr;i++){ const uint8_t *rc=B->rs[i].rec; uint32_t et=rd32(rc,4), o=rd32(rc,0x0C), so=rd32(rc,NO);
        if(ct_owner(dia,et) && o<s3n) st[ns++]=o;
        if(so<s3n && (dia!=2 || et==1 || et==6)) st[ns++]=so; }
    qsort(st,(size_t)ns,sizeof *st,sort_u32);
    { int u=0; for(int a=0;a<ns;a++) if(!u || st[a]!=st[u-1]) st[u++]=st[a]; ns=u; }
    if(!s3n) ns=0;
    uint32_t *nuid=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(ns+1));
    B->nd=(DmNode*)calloc((size_t)ns+1,sizeof(DmNode)); B->ndcap=ns+1;
    for(int a=0;a<ns;a++){
        DmNode *x=&B->nd[B->nnd++];
        x->uid=m->next_uid++; nuid[a]=x->uid;
        uint32_t beg=st[a], end= a+1<ns? st[a+1] : s3n;
        x->n=end-beg; x->bytes=(uint8_t*)malloc(x->n?x->n:1); memcpy(x->bytes,s3+beg,x->n);
    }
    for(uint32_t i=0;i<nr;i++){ DmRes *r=&B->rs[i]; uint32_t et=rd32(r->rec,4), o=rd32(r->rec,0x0C), so=rd32(r->rec,NO);
        if(ct_owner(dia,et) && o<s3n){ int a=node_at(st,ns,s3n,o); DmNode *x=&B->nd[a]; r->node=x->uid;
            if(!x->et){ x->et=et; x->stride=(uint32_t)ct_stride(dia,et); } }
        if(so<s3n && (dia!=2 || et==1 || et==6)) r->snode=nuid[node_at(st,ns,s3n,so)]; }
    /* a MultiLayer's layers and effect pointers (SC1's layout; the count at +0x18 / +0x1C) */
    for(int a=0;a<ns;a++){ DmNode *x=&B->nd[a]; if(x->et!=7) continue;
        uint32_t cnt=0;
        for(uint32_t i=0;i<nr;i++) if(B->rs[i].node==x->uid){ cnt=rd32(B->rs[i].rec,(size_t)ct_cntoff(dia,7)); break; }
        if(decode_multilayer(x,st[a],cnt,s3,s3n,st,nuid,ns,B)){
            x->nw=0;
            dare_log(DARE_LOG_INFO,"model: %s: a MultiLayer at §3 0x%x does not decode; its words stay as they are\n",B->name,st[a]);
        }
    }
    free(st); free(nuid);
    return 0;
}

/* the words that need every bank (a map bank's element or Play may name fix): events' refs and
 * the elements of Sequences, Switches, Randoms and Themes. Bit 31 in a map bank is fix. */
static void ct_resolve(DmModel *m){
    int fx=dm_fix_bank(m);
    for(int bi=0;bi<m->nb;bi++){
        DmBank *B=&m->b[bi]; int isfix= bi==fx;
        const DmBank *F= fx>=0? &m->b[fx] : NULL;
        for(int i=0;i<B->nev;i++){
            DmEvent *e=&B->ev[i]; uint32_t t=rd32(e->rec,4);
            DmRef *w[2]={&e->a,&e->b}; int nw=0, evref=0;
            /* DA's type 10 (a stream's volume) names the MultiTrack it acts on */
            if(t==1||t==5||(B->ct==2 && t==10)) nw=1; else if(t==2){ nw=1; evref=1; } else if(t==4){ nw=2; evref=1; }
            for(int k=0;k<nw;k++){
                DmRef *r=w[k]; uint32_t v=r->raw, idx=v&0x3FFFFFFFu;
                r->kind=DM_REF_RAW; r->uid=0;
                if(v>=0xFFFFFFFEu) continue;
                int cross= !isfix && (v&0x80000000u) && F;
                if(evref){ const DmBank *T= cross? F : B;
                    if(idx<(uint32_t)T->nev){ r->kind= cross? DM_REF_FIXEV : DM_REF_EV; r->uid=T->ev[idx].uid; } }
                else { const DmBank *T= cross? F : B;
                    if(idx<(uint32_t)T->nrs){ r->kind= cross? DM_REF_FIXRES : DM_REF_RES; r->uid=T->rs[idx].uid; } }
            }
        }
        for(int i=0;i<B->nrs;i++){
            DmRes *r=&B->rs[i]; uint32_t et=rd32(r->rec,4);
            if(!r->node || !ct_stride(B->ct,et)) continue;
            int k=dm_node_index(B,r->node); if(k<0) continue;
            DmNode *x=&B->nd[k]; if(x->et!=et) continue;
            uint32_t st=x->stride, cnt=rd32(r->rec,(size_t)ct_cntoff(B->ct,et));
            int added=0;
            for(uint32_t e=0;e<cnt && (uint64_t)e*st+4<=x->n;e++){
                uint32_t off=e*st, v=rd32(x->bytes,off), idx=v&0x3FFFFFFFu;
                if(v>=0xFFFFFFFEu) continue;
                int have=0; for(int j=0;j<x->nw;j++) if(x->w[j].off==off){ have=1; break; }
                if(have) continue;
                int cross= !isfix && (v&0x80000000u) && F;
                if(cross){ if(idx<(uint32_t)F->nrs){ node_word(x,off,DM_W_FIXRES,F->rs[idx].uid,0,v); added=1; } }
                else if(idx<(uint32_t)B->nrs){ node_word(x,off,DM_W_RES,B->rs[idx].uid,0,v); added=1; }
            }
            if(added) qsort(x->w,(size_t)x->nw,sizeof(DmWord),cmp_word);
        }
    }
}

/* an event's ref words, once every bank's events exist (a map bank's Stop may name the fix bank) */
static void resolve_event_refs(DmModel *m){
    int fx=dm_fix_bank(m);
    for(int bi=0;bi<m->nb;bi++){
        DmBank *B=&m->b[bi];
        for(int i=0;i<B->nev;i++){
            DmEvent *e=&B->ev[i]; uint32_t t=rd32(e->rec,4);
            DmRef *w[2]={&e->a,&e->b}; int nw=0, evref=0;
            if(t==1||t==5||t==6||t==7||t==9) nw=1;
            else if(t==2){ nw=1; evref=1; }
            else if(t==4){ nw=2; evref=1; }
            for(int k=0;k<nw;k++){
                DmRef *r=w[k]; uint32_t v=r->raw, idx=v&0x3FFFFFFFu;
                r->kind=DM_REF_RAW; r->uid=0;
                if(v>=0xFFFFFFFEu) continue;
                if(!evref){ if(idx<(uint32_t)B->nrs){ r->kind=DM_REF_RES; r->uid=B->rs[idx].uid; } continue; }
                int cross= B->type!=1 && (v&0x80000000u) && fx>=0 && fx!=bi;
                const DmBank *T= cross? &m->b[fx] : B;
                if(idx<(uint32_t)T->nev){ r->kind= cross? DM_REF_FIXEV : DM_REF_EV; r->uid=T->ev[idx].uid; }
            }
        }
    }
}

DmModel* dm_load_mem(uint8_t *d, uint32_t n, int lm, int take){
    DmModel *m=(DmModel*)calloc(1,sizeof *m);
    m->next_uid=1; m->lm= lm>0;
    GROW(m->blob,m->nblob,m->blobcap);
    if(take) m->blob[0].d=d; else { m->blob[0].d=(uint8_t*)malloc(n?n:1); memcpy(m->blob[0].d,d,n); }
    m->blob[0].n=n; m->blob[0].saved=0; m->nblob=1;
    d=m->blob[0].d;
    if(n>=12 && (rd32(d,0)==DM_CT_MAGIC || rd32(d,0)==DM_DA2X_MAGIC)){
        int dia= rd32(d,0)==DM_CT_MAGIC? 1 : 2;
        m->dialect= dia==1? DM_SCCT : DM_SCDA2X; m->magic=rd32(d,0); m->descOff=rd32(d,4); uint32_t count=rd32(d,8);
        if(m->descOff<12 || (uint64_t)m->descOff+(uint64_t)count*DM_CT_DESC>n){ snprintf(m->err,sizeof m->err,"descriptor table out of range"); return m; }
        m->npre=m->descOff-12; m->pre=(uint8_t*)malloc(m->npre?m->npre:1); memcpy(m->pre,d+12,m->npre);
        m->b=(DmBank*)calloc((size_t)count+1,sizeof(DmBank)); m->bcap=(int)count+1;
        for(uint32_t i=0;i<count;i++){
            DmBank *B=&m->b[m->nb++];
            uint32_t doo=m->descOff+i*DM_CT_DESC;
            uint32_t nb= i+1<count? rd32(d,doo+DM_CT_DESC+8) : n;
            if(load_bank_ct(m,B,d,n,doo,nb,dia)) return m;
        }
        /* DA: the banks start on 0x800 boundaries; what lies between the table and the first is zeros */
        if(dia==2 && count){ uint32_t e0=m->descOff+count*DM_CT_DESC, b0=rd32(d,m->descOff+8);
            for(uint32_t q=e0;q<b0 && q<n;q++) if(d[q]){ snprintf(m->err,sizeof m->err,"the bytes before the first bank are not zero"); return m; } }
        ct_resolve(m);
        return m;
    }
    if(n<12 || rd32(d,0)!=7){ snprintf(m->err,sizeof m->err,"not a MAPS container this build reads (magic 0x%08x: SC1/PT is 7, Chaos Theory 0x00120012, Double Agent v2 Xbox 0x00160002)",n>=4? rd32(d,0) : 0u); return m; }
    m->magic=rd32(d,0); m->descOff=rd32(d,4); uint32_t count=rd32(d,8);
    if(m->descOff<12 || (uint64_t)m->descOff+(uint64_t)count*DM_DESC>n){ snprintf(m->err,sizeof m->err,"descriptor table out of range"); return m; }
    m->npre=m->descOff-12; m->pre=(uint8_t*)malloc(m->npre?m->npre:1); memcpy(m->pre,d+12,m->npre);
    for(uint32_t i=0;i<count;i++){
        GROW(m->b,m->nb,m->bcap); DmBank *B=&m->b[m->nb++]; memset(B,0,sizeof *B);
        uint32_t doo=m->descOff+i*DM_DESC;
        uint32_t nb= i+1<count? rd32(d,doo+DM_DESC+8) : n;
        if(load_bank(m,B,d,n,doo,nb)) return m;
    }
    resolve_event_refs(m);
    return m;
}

DmModel* dm_load(const char *path){
    FILE *f=fopen(path,"rb");
    if(!f){ DmModel *m=(DmModel*)calloc(1,sizeof *m); snprintf(m->err,sizeof m->err,"cannot open %s",path); return m; }
    fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
    uint8_t *d=(uint8_t*)malloc(n>0?(size_t)n:1);
    if(n<=0 || fread(d,1,(size_t)n,f)!=(size_t)n){ fclose(f); free(d); DmModel *m=(DmModel*)calloc(1,sizeof *m); snprintf(m->err,sizeof m->err,"cannot read %s",path); return m; }
    fclose(f);
    const char *dot=strrchr(path,'.');
    int lm= dot && (dot[1]=='l'||dot[1]=='L') && (dot[2]=='m'||dot[2]=='M');
    return dm_load_mem(d,(uint32_t)n,lm,1);
}

void dm_bank_clear(DmBank *b){
    dm_kv_clear(&b->kv);
    for(int i=0;i<b->nnd;i++){ free(b->nd[i].bytes); free(b->nd[i].w); }
    free(b->ev); free(b->rs); free(b->nd);
    b->ev=NULL; b->rs=NULL; b->nd=NULL; b->nev=b->nrs=b->nnd=0; b->evcap=b->rscap=b->ndcap=0;
}
void dm_free(DmModel *m){
    if(!m) return;
    for(int i=0;i<m->nb;i++) dm_bank_clear(&m->b[i]);
    for(int i=0;i<m->nblob;i++) free(m->blob[i].d);
    dm_kv_clear(&m->kv);
    free(m->b); free(m->blob); free(m->pre); free(m);
}

/* words the engine resolves through its tables get the container's flags: bit 30 on LM, bit 31 throughout
 * the fix bank and on a map bank's event refs only (those may cross into fix) */
static void apply_flags(const DmBank *B, int lm, uint8_t *s1, uint32_t ne, uint8_t *s2, uint32_t nr,
                        uint8_t *s3, uint32_t s3n, uint8_t *s4, uint32_t s4n){
    #define FLAG(p,isev) do{ uint32_t v=rd32((p),0); if(v<0xFFFFFFFEu){ v=(v&~0x40000000u)|(lm?0x40000000u:0u); \
        if(B->type==1) v|=0x80000000u; else if(!(isev)) v&=~0x80000000u; wr32((p),0,v); } }while(0)
    for(uint32_t e=0;e<ne;e++){ uint8_t *r=s1+(size_t)e*DM_S1; uint32_t t=rd32(r,4);
        if(t==1||t==5||t==6||t==7||t==9) FLAG(r+8,0);
        else if(t==2) FLAG(r+8,1);
        else if(t==4){ FLAG(r+8,1); FLAG(r+12,1); } }
    for(uint32_t i=0;i<nr;i++){ uint8_t *r=s2+(size_t)i*DM_S2; uint32_t cf, st;
        switch(rd32(r,4)){ case 4: cf=0x2C; st=4; break;  case 8: cf=0x1C; st=8; break;
                           case 10: cf=0x1C; st=12; break; case 12: cf=0x2C; st=52; break;
                           case 14: cf=0x1C; st=28; break; default: continue; }
        uint64_t so=rd32(r,0x10); uint32_t mc=rd32(r,cf);
        for(uint32_t k=0;k<mc;k++){ uint64_t o=so+(uint64_t)k*st; if(o+4>s3n) break; FLAG(s3+o,0); }
        if(st==52 && rd32(r,0x30)!=0xFFFFFFFFu){ uint64_t o=so+rd32(r,0x30); if(o+4<=s3n) FLAG(s3+o,0); } }
    if(s4n>=20){ uint32_t np=rd32(s4,8);
        for(uint32_t k=0;k<np && 20+(uint64_t)k*8+4<=s4n;k++) FLAG(s4+20+(size_t)k*8,0); }
    #undef FLAG
}

/* §4 and the data area from the inline bodies: G, the tags and the header words are the bank's,
 * a region per codec class present, offsets the per-region running align4 */
static void write_s4_enc(const DmModel *m, const DmBank *B, const uint8_t *s2, Buf *s4o, Buf *enc){
    int nrec=B->nrs, npairs=0;
    for(int i=0;i<nrec;i++) if(B->rs[i].inl) npairs++;
    if(!npairs){
        uint8_t h[20]; wr32(h,0,B->s4h0); wr32(h,4,B->s4h1); wr32(h,8,0); wr32(h,12,0x14); wr32(h,16,B->s4len>=20? B->s4h4 : 0u);
        bput(s4o,h,20); return; }
    int G=B->G; uint32_t tag[9]; memcpy(tag,B->tag,sizeof B->tag);
    if(G<1){ int w0=0,w1=0;
        for(int i=0;i<nrec;i++) if(B->rs[i].inl){ if(s4_classtag(rd32(s2,(size_t)i*DM_S2+0x4C))) w1=1; else w0=1; }
        G=0; if(w0) tag[G++]=0; if(w1) tag[G++]=1; if(G<1) tag[G++]=0; }
    {   int need0=0,need1=0,have0=0,have1=0;
        for(int i=0;i<nrec;i++) if(B->rs[i].inl){ if(s4_classtag(rd32(s2,(size_t)i*DM_S2+0x4C))) need1=1; else need0=1; }
        int w=0; for(int g=0;g<G;g++){ if((tag[g]==0 && !need0) || (tag[g]==1 && !need1)) continue; tag[w++]=tag[g]; } G=w;
        for(int g=0;g<G;g++){ if(tag[g]==0) have0=1; else if(tag[g]==1) have1=1; }
        if(need1 && !have1 && G<8) tag[G++]=1;
        if(need0 && !have0 && G<8){ for(int g=G;g>0;g--) tag[g]=tag[g-1]; tag[0]=0; G++; } }
    uint32_t pe=20u+(uint32_t)npairs*8u, len=pe+(uint32_t)G*16u;
    uint32_t at=s4o->n; bput(s4o,NULL,len); uint8_t *s4=s4o->d+at;
    wr32(s4,0,B->s4h0); wr32(s4,4,B->s4h1); wr32(s4,8,(uint32_t)npairs); wr32(s4,12,pe); wr32(s4,16,(uint32_t)G);
    uint64_t c[8]={0}; int k=0;
    for(int i=0;i<nrec;i++){ if(!B->rs[i].inl) continue;
        int g=s4_region_of(rd32(s2,(size_t)i*DM_S2+0x4C),tag,G);
        wr32(s4,20+(size_t)k*8,(uint32_t)i); wr32(s4,20+(size_t)k*8+4,(uint32_t)c[g]);
        c[g]+=align4(B->rs[i].body.n); k++; }
    for(int g=0;g<G;g++){ wr32(s4,pe+(size_t)g*16,tag[g]); wr32(s4,pe+(size_t)g*16+4,(uint32_t)c[g]); wr32(s4,pe+(size_t)g*16+8,(uint32_t)c[g]); }
    for(int g=0;g<G;g++)
        for(int i=0;i<nrec;i++){ const DmRes *r=&B->rs[i]; if(!r->inl) continue;
            if(s4_region_of(rd32(s2,(size_t)i*DM_S2+0x4C),tag,G)!=g) continue;
            bput(enc,dm_body(m,&r->body),r->body.n);
            uint32_t pn=align4(r->body.n)-r->body.n;
            if(pn) bput(enc, pn==r->padn? r->pad : (const uint8_t*)"\0\0\0", pn); }
}

static int ref_word(DmModel *m, const DmBank *B, const Index *X, const Index *FX, const DmRef *r, uint32_t *out){
    switch(r->kind){
    case DM_REF_RAW: *out=r->raw; return 0;
    case DM_REF_RES: { int p=index_find(X->rs,X->nrs,r->uid); if(p<0) break; *out=(r->raw&0xC0000000u)|(uint32_t)p; return 0; }
    case DM_REF_EV:  { int p=index_find(X->ev,X->nev,r->uid); if(p<0) break; *out=(r->raw&0x40000000u)|(uint32_t)p; return 0; }
    case DM_REF_FIXEV: { if(!FX) break; int p=index_find(FX->ev,FX->nev,r->uid); if(p<0) break; *out=(r->raw&0x40000000u)|0x80000000u|(uint32_t)p; return 0; }
    }
    snprintf(m->err,sizeof m->err,"bank %s: a reference names something that is no longer there",B->name);
    return 1;
}

typedef struct { Buf s1, s2, s3, s4, enc; } BankOut;

/* an inline body the model cannot resolve would otherwise be written as silence */
static int bodies_ok(DmModel *m, const DmBank *B){
    for(int i=0;i<B->nrs;i++){ const DmRes *r=&B->rs[i];
        if(r->inl && r->body.n && !dm_body(m,&r->body)){ snprintf(m->err,sizeof m->err,"bank %s: the audio of resource 0x%08x is missing",B->name,rd32(r->rec,0)); return 1; } }
    return 0;
}
static int write_bank(DmModel *m, int bi, const Index *FX, BankOut *o){
    const DmBank *B=&m->b[bi];
    if(bodies_ok(m,B)) return 1;
    Index X; index_build(B,&X);
    int rc=0;
    uint32_t *noff=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(B->nnd+1));
    { uint32_t a=0; for(int k=0;k<B->nnd;k++){ noff[k]=a; a+=B->nd[k].n; } }

    for(int i=0;i<B->nev && !rc;i++){
        uint8_t r[DM_S1]; memcpy(r,B->ev[i].rec,DM_S1);
        uint32_t t=rd32(r,4), v;
        int nw= (t==1||t==5||t==6||t==7||t==9||t==2)? 1 : t==4? 2 : 0;
        if(nw>=1){ rc|=ref_word(m,B,&X,FX,&B->ev[i].a,&v); wr32(r,8,v); }
        if(nw>=2){ rc|=ref_word(m,B,&X,FX,&B->ev[i].b,&v); wr32(r,12,v); }
        bput(&o->s1,r,DM_S1);
    }
    for(int i=0;i<B->nrs && !rc;i++){
        uint8_t r[DM_S2]; memcpy(r,B->rs[i].rec,DM_S2);
        if(B->rs[i].node){
            int k=index_find(X.nd,X.nnd,B->rs[i].node);
            if(k<0){ snprintf(m->err,sizeof m->err,"bank %s: a resource's element data is gone",B->name); rc=1; break; }
            wr32(r,0x10,noff[k]);
            const DmNode *x=&B->nd[k];
            if(x->stride && rd32(r,4)==x->et) wr32(r, (x->stride==52||x->stride==4)? 0x2C : 0x1C, x->n/x->stride);
        }
        bput(&o->s2,r,DM_S2);
    }
    for(int k=0;k<B->nnd && !rc;k++){
        const DmNode *x=&B->nd[k]; uint32_t at=o->s3.n;
        bput(&o->s3,x->bytes,x->n);
        uint8_t *p=o->s3.d+at;
        for(int w=0;w<x->nw;w++){ const DmWord *q=&x->w[w]; if(q->off+4>x->n) continue;
            if(q->kind==DM_W_RES){ int pos=index_find(X.rs,X.nrs,q->v);
                if(pos<0){ snprintf(m->err,sizeof m->err,"bank %s: an element names a resource that is gone",B->name); rc=1; break; }
                wr32(p,q->off,(q->raw&0xC0000000u)|(uint32_t)pos); }
            else if(q->kind==DM_W_PTR){ int j=index_find(X.nd,X.nnd,q->v);
                if(j<0){ snprintf(m->err,sizeof m->err,"bank %s: element data points into a node that is gone",B->name); rc=1; break; }
                wr32(p,q->off,noff[j]+q->d); }
        }
    }
    if(!rc){
        write_s4_enc(m,B,o->s2.d,&o->s4,&o->enc);
        apply_flags(B,m->lm,o->s1.d,(uint32_t)B->nev,o->s2.d,(uint32_t)B->nrs,o->s3.d,o->s3.n,o->s4.d,o->s4.n);
    }
    free(noff); index_free(&X);
    return rc;
}

/* CT: every ref word is rebuilt from its uid with the container's flags: bit 30 on a language container,
 * bit 31 throughout the fix bank and on a map bank's word that names fix */
static int ct_word(DmModel *m, const DmBank *B, int isfix, const Index *X, const Index *FX, int kind, uint32_t uid, uint32_t raw, uint32_t *out){
    uint32_t fl=(m->lm? 0x40000000u : 0u)|(isfix? 0x80000000u : 0u);
    int p=-1;
    switch(kind){
    case DM_REF_RAW: *out=raw; return 0;
    case DM_REF_RES:    p=index_find(X->rs,X->nrs,uid); break;
    case DM_REF_EV:     p=index_find(X->ev,X->nev,uid); break;
    case DM_REF_FIXRES: if(FX) p=index_find(FX->rs,FX->nrs,uid); fl|=0x80000000u; break;
    case DM_REF_FIXEV:  if(FX) p=index_find(FX->ev,FX->nev,uid); fl|=0x80000000u; break;
    }
    if(p<0){ snprintf(m->err,sizeof m->err,"bank %s: a reference names something that is no longer there",B->name); return 1; }
    *out=fl|(uint32_t)p; return 0;
}

static int cmp_ord(const void *a, const void *b){
    const DmRes *x=*(const DmRes* const*)a, *y=*(const DmRes* const*)b;
    return x->ord<y->ord? -1 : x->ord>y->ord;
}

static int write_bank_ct(DmModel *m, int bi, const Index *FX, BankOut *o){
    const DmBank *B=&m->b[bi]; int isfix= bi==dm_fix_bank(m);
    if(bodies_ok(m,B)) return 1;
    const int dia= m->dialect==DM_SCDA2X? 2 : 1;
    const uint32_t S1=ct_s1(dia), S2=ct_s2(dia), NO=ct_nameoff(dia);
    Index X; index_build(B,&X);
    int rc=0;
    uint32_t *noff=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(B->nnd+1));
    { uint32_t a=0; for(int k=0;k<B->nnd;k++){ noff[k]=a; a+=B->nd[k].n; } }

    for(int i=0;i<B->nev && !rc;i++){
        uint8_t r[DM_EVMAX]; memcpy(r,B->ev[i].rec,S1);
        uint32_t t=rd32(r,4), v;
        int nw= (t==1||t==5||t==2||(dia==2 && t==10))? 1 : t==4? 2 : 0;
        if(nw>=1){ rc|=ct_word(m,B,isfix,&X,FX,B->ev[i].a.kind,B->ev[i].a.uid,B->ev[i].a.raw,&v); wr32(r,8,v); }
        if(nw>=2){ rc|=ct_word(m,B,isfix,&X,FX,B->ev[i].b.kind,B->ev[i].b.uid,B->ev[i].b.raw,&v); wr32(r,12,v); }
        bput(&o->s1,r,S1);
    }
    for(int i=0;i<B->nrs && !rc;i++){
        uint8_t r[DM_S2]; memcpy(r,B->rs[i].rec,S2);
        if(B->rs[i].node){ int k=index_find(X.nd,X.nnd,B->rs[i].node);
            if(k<0){ snprintf(m->err,sizeof m->err,"bank %s: a resource's element data is gone",B->name); rc=1; break; }
            wr32(r,0x0C,noff[k]); }
        if(B->rs[i].snode){ int k=index_find(X.nd,X.nnd,B->rs[i].snode);
            if(k<0){ snprintf(m->err,sizeof m->err,"bank %s: a resource's file name is gone",B->name); rc=1; break; }
            wr32(r,NO,noff[k]); }
        bput(&o->s2,r,S2);
    }
    for(int k=0;k<B->nnd && !rc;k++){
        const DmNode *x=&B->nd[k]; uint32_t at=o->s3.n;
        bput(&o->s3,x->bytes,x->n);
        uint8_t *p=o->s3.d+at;
        for(int w=0;w<x->nw && !rc;w++){ const DmWord *q=&x->w[w]; if(q->off+4>x->n) continue;
            uint32_t v;
            if(q->kind==DM_W_RES || q->kind==DM_W_FIXRES){
                /* a MultiLayer's layer keeps its own flags (SC1's walk; none cross) */
                if(x->et==7){ int pos=index_find(X.rs,X.nrs,q->v);
                    if(pos<0){ snprintf(m->err,sizeof m->err,"bank %s: a layer names a resource that is gone",B->name); rc=1; break; }
                    wr32(p,q->off,(q->raw&0xC0000000u)|(uint32_t)pos); continue; }
                rc=ct_word(m,B,isfix,&X,FX,q->kind==DM_W_RES? DM_REF_RES : DM_REF_FIXRES,q->v,q->raw,&v);
                if(!rc) wr32(p,q->off,v); }
            else if(q->kind==DM_W_PTR){ int j=index_find(X.nd,X.nnd,q->v);
                if(j<0){ snprintf(m->err,sizeof m->err,"bank %s: element data points into a node that is gone",B->name); rc=1; break; }
                wr32(p,q->off,noff[j]+q->d); }
        }
    }
    if(!rc && dia==2){
        /* DA: one table, the pairs in resource order, each region's bodies back to back; a body not
         * yet placed goes to the region of its class (tag 1 for codec 1 / 3), made if missing */
        int G=B->G; uint32_t tag[9]; memcpy(tag,B->tag,sizeof B->tag);
        int np=0;
        int *rg=(int*)malloc(sizeof(int)*(size_t)(B->nrs+1));
        for(int i=0;i<B->nrs;i++){ const DmRes *r=&B->rs[i]; rg[i]=-1; if(!r->inl) continue; np++;
            int g= r->sub<(uint32_t)G? (int)r->sub : -1;
            if(g<0){ uint32_t want=(uint32_t)da_class(r->rec); for(int t=0;t<G;t++) if(tag[t]==want) g=t;
                if(g<0 && G<8){ tag[G]=want; g=G++; } }
            rg[i]=g; }
        uint32_t pe=20u+(uint32_t)np*8u, at=o->s4.n;
        bput(&o->s4,NULL,pe+(uint32_t)G*16u); uint8_t *s4=o->s4.d+at;
        wr32(s4,0,B->s4len>=20? B->s4h0 : 0xFFFFFFFFu); wr32(s4,4,0x14); wr32(s4,8,(uint32_t)np); wr32(s4,12,pe); wr32(s4,16,(uint32_t)G);
        uint32_t run[8]={0}; int k=0;
        uint32_t fl=(m->lm? 0x40000000u : 0u)|(isfix? 0x80000000u : 0u);
        for(int i=0;i<B->nrs;i++){ if(rg[i]<0) continue;
            wr32(s4,20+(size_t)k*8,fl|(uint32_t)i); wr32(s4,20+(size_t)k*8+4,run[rg[i]]); run[rg[i]]+=B->rs[i].body.n; k++; }
        for(int g=0;g<G;g++){
            wr32(s4,pe+(size_t)g*16,tag[g]); wr32(s4,pe+(size_t)g*16+4,align800(run[g])); wr32(s4,pe+(size_t)g*16+8,run[g]); wr32(s4,pe+(size_t)g*16+12,0);  /* data base: at assembly */
            for(int i=0;i<B->nrs;i++) if(rg[i]==g) bput(&o->enc,dm_body(m,&B->rs[i].body),B->rs[i].body.n);
            bput(&o->enc,NULL,align800(run[g])-run[g]); }
        free(rg);
    }
    else if(!rc){
        /* §4: the sub-blocks the bank had (at least one, tag -1); an inline body not yet placed
         * joins the first, after the ones there */
        int G= B->G>0? B->G : 1; uint32_t tag[8]; for(int g=0;g<8;g++) tag[g]= B->G>0? B->tag[g] : 0xFFFFFFFFu;
        const DmRes **lst=(const DmRes**)malloc(sizeof(DmRes*)*(size_t)(B->nrs+1));
        uint32_t at=o->s4.n; bput(&o->s4,NULL,(uint32_t)G*20);
        for(int g=0;g<G;g++){
            int c=0;
            for(int i=0;i<B->nrs;i++){ const DmRes *r=&B->rs[i]; if(!r->inl) continue;
                int sg= r->sub<(uint32_t)G? (int)r->sub : 0; if(sg==g) lst[c++]=r; }
            /* stable by ord: the array is in resource order, so ties keep it */
            for(int a=1;a<c;a++){ const DmRes *t=lst[a]; int b=a-1; while(b>=0 && cmp_ord(&lst[b],&t)>0){ lst[b+1]=lst[b]; b--; } lst[b+1]=t; }
            uint32_t po=o->s4.n, run=0;
            for(int q=0;q<c;q++){ const DmRes *r=lst[q];
                int pos=index_find(X.rs,X.nrs,r->uid);
                uint32_t fl=(m->lm? 0x40000000u : 0u)|(isfix? 0x80000000u : 0u);
                bput32(&o->s4,fl|(uint32_t)pos); bput32(&o->s4,run);
                bput(&o->enc,dm_body(m,&r->body),r->body.n);
                uint32_t pn=align4(r->body.n)-r->body.n;
                if(pn) bput(&o->enc, pn==r->padn? r->pad : (const uint8_t*)"\0\0\0", pn);
                run+=align4(r->body.n); }
            uint32_t ro=o->s4.n;
            if(c){ bput32(&o->s4,0); bput32(&o->s4,run); bput32(&o->s4,run); bput32(&o->s4,0); }  /* data base: at assembly */
            uint8_t *h=o->s4.d+at+(size_t)g*20;
            wr32(h,0,tag[g]); wr32(h,4,po-at); wr32(h,8,(uint32_t)c); wr32(h,12,ro-at); wr32(h,16,c? 1u : 0u);
        }
        free(lst);
    }
    free(noff); index_free(&X);
    return rc;
}

static int dm_write_ct(DmModel *m, uint8_t **out, uint32_t *outn){
    int fx=dm_fix_bank(m);
    Index FX; int haveFX=0; if(fx>=0){ index_build(&m->b[fx],&FX); haveFX=1; }
    BankOut *bo=(BankOut*)calloc((size_t)(m->nb+1),sizeof(BankOut));
    int rc=0;
    for(int bi=0;bi<m->nb && !rc;bi++) rc=write_bank_ct(m,bi,haveFX?&FX:NULL,&bo[bi]);
    if(haveFX) index_free(&FX);
    Buf c={0};
    const int da= m->dialect==DM_SCDA2X;
    if(!rc){
        uint32_t mlen=m->descOff+(uint32_t)m->nb*DM_CT_DESC;
        bput(&c,NULL,mlen);
        wr32(c.d,0,m->magic); wr32(c.d,4,m->descOff); wr32(c.d,8,(uint32_t)m->nb);
        memcpy(c.d+12,m->pre,m->npre);
        if(da) bput(&c,NULL,align800(c.n)-c.n);        /* DA: banks start on 0x800 */
        for(int bi=0;bi<m->nb;bi++){
            const DmBank *B=&m->b[bi]; BankOut *o=&bo[bi];
            if(da){
                uint32_t base=c.n, H=0x2C;
                uint32_t g1=H, r1=g1+o->s1.n, s3o=r1+o->s2.n, s4o=s3o+o->s3.n;
                uint32_t pad=align800(s4o+o->s4.n)-(s4o+o->s4.n); bput(&o->s4,NULL,pad);
                uint32_t manif=s4o+o->s4.n;
                uint32_t hx[2]={0,0}; { uint32_t L; const uint8_t *v=dm_kv_get(&B->kv,"da.hdr",&L); if(v && L>=8){ hx[0]=rd32(v,0); hx[1]=rd32(v,4); } }
                uint8_t h[0x2C];
                wr32(h,0,B->hflag); wr32(h,4,g1); wr32(h,8,(uint32_t)B->nev); wr32(h,0x0C,r1); wr32(h,0x10,(uint32_t)B->nrs);
                wr32(h,0x14,s3o); wr32(h,0x18,hx[0]); wr32(h,0x1C,s4o); wr32(h,0x20,B->h18); wr32(h,0x24,hx[1]); wr32(h,0x28,o->s3.n);
                uint32_t G=rd32(o->s4.d,16), pe=rd32(o->s4.d,12); uint64_t db=(uint64_t)base+manif;
                for(uint32_t g=0;g<G;g++){ wr32(o->s4.d,pe+g*16+12,(uint32_t)db); db+=rd32(o->s4.d,pe+g*16+4); }
                if(db>0xFFFFFFFFull){ snprintf(m->err,sizeof m->err,"the container would pass 4 GB"); rc=1; break; }
                bput(&c,h,H); bput(&c,o->s1.d,o->s1.n); bput(&c,o->s2.d,o->s2.n); bput(&c,o->s3.d,o->s3.n); bput(&c,o->s4.d,o->s4.n); bput(&c,o->enc.d,o->enc.n);
                uint8_t *dsc=c.d+m->descOff+(size_t)bi*DM_CT_DESC;
                wr32(dsc,0,B->type); wr32(dsc,4,B->field4); wr32(dsc,8,base); wr32(dsc,12,manif);
                memcpy(dsc+0x10,B->name32,36);
                continue;
            }
            uint32_t base=c.n, H=0x24;
            uint32_t g1=H, r1=g1+o->s1.n, s3o=r1+o->s2.n, s4o=s3o+o->s3.n, manif=s4o+o->s4.n;
            uint32_t G=o->s4.n>=20? rd32(o->s4.d,4)/20 : 0;
            uint8_t h[0x24];
            wr32(h,0,B->hflag); wr32(h,4,g1); wr32(h,8,(uint32_t)B->nev); wr32(h,0x0C,r1); wr32(h,0x10,(uint32_t)B->nrs);
            wr32(h,0x14,s4o); wr32(h,0x18,G); wr32(h,0x1C,s3o); wr32(h,0x20,o->s3.n);
            uint64_t db=(uint64_t)base+manif;
            for(uint32_t g=0;g<G;g++){ uint8_t *sh=o->s4.d+g*20;
                if(rd32(sh,16)){ uint32_t ro=rd32(sh,12); wr32(o->s4.d,ro+12,(uint32_t)db); db+=rd32(o->s4.d,ro+4); } }
            if(db>0xFFFFFFFFull){ snprintf(m->err,sizeof m->err,"the container would pass 4 GB"); rc=1; break; }
            bput(&c,h,H); bput(&c,o->s1.d,o->s1.n); bput(&c,o->s2.d,o->s2.n); bput(&c,o->s3.d,o->s3.n); bput(&c,o->s4.d,o->s4.n); bput(&c,o->enc.d,o->enc.n);
            uint8_t *dsc=c.d+m->descOff+(size_t)bi*DM_CT_DESC;
            wr32(dsc,0,B->type); wr32(dsc,4,B->field4); wr32(dsc,8,base); wr32(dsc,12,manif);
            memcpy(dsc+0x10,B->name32,36);
        }
    }
    for(int bi=0;bi<m->nb;bi++){ free(bo[bi].s1.d); free(bo[bi].s2.d); free(bo[bi].s3.d); free(bo[bi].s4.d); free(bo[bi].enc.d); }
    free(bo);
    if(rc){ free(c.d); return 1; }
    *out=c.d; *outn=c.n; return 0;
}

int dm_write(DmModel *m, uint8_t **out, uint32_t *outn){
    *out=NULL; *outn=0; m->err[0]=0;
    if(m->dialect==DM_SCCT || m->dialect==DM_SCDA2X) return dm_write_ct(m,out,outn);
    int fx=dm_fix_bank(m);
    Index FX; int haveFX=0; if(fx>=0){ index_build(&m->b[fx],&FX); haveFX=1; }
    BankOut *bo=(BankOut*)calloc((size_t)(m->nb+1),sizeof(BankOut));
    int rc=0;
    for(int bi=0;bi<m->nb && !rc;bi++) rc=write_bank(m,bi,haveFX?&FX:NULL,&bo[bi]);
    if(haveFX) index_free(&FX);
    Buf c={0};
    if(!rc){
        uint32_t mlen=m->descOff+(uint32_t)m->nb*DM_DESC;
        bput(&c,NULL,mlen);
        wr32(c.d,0,m->magic); wr32(c.d,4,m->descOff); wr32(c.d,8,(uint32_t)m->nb);
        memcpy(c.d+12,m->pre,m->npre);
        for(int bi=0;bi<m->nb;bi++){
            const DmBank *B=&m->b[bi]; BankOut *o=&bo[bi];
            uint32_t base=c.n, H=0x24;
            uint32_t g1=H, r1=g1+o->s1.n, s3o=r1+o->s2.n, s4o=s3o+o->s3.n, manif=s4o+o->s4.n;
            uint8_t h[0x24]; memset(h,0,sizeof h);
            wr32(h,0,B->hflag); wr32(h,4,g1); wr32(h,8,(uint32_t)B->nev); wr32(h,0x0C,r1); wr32(h,0x10,(uint32_t)B->nrs);
            wr32(h,0x14,s4o); wr32(h,0x18,B->h18); wr32(h,0x1C,s3o); wr32(h,0x20,o->s3.n);
            /* the regions' dataBase words chain from base + manifest size */
            if(o->s4.n>=36){ uint32_t pe=rd32(o->s4.d,12); uint32_t G=rd32(o->s4.d,16); uint64_t db=(uint64_t)base+manif;
                for(uint32_t g=0;g<G && pe+g*16+16<=o->s4.n;g++){ wr32(o->s4.d,pe+g*16+12,(uint32_t)db); db+=rd32(o->s4.d,pe+g*16+4); } }
            bput(&c,h,H); bput(&c,o->s1.d,o->s1.n); bput(&c,o->s2.d,o->s2.n); bput(&c,o->s3.d,o->s3.n); bput(&c,o->s4.d,o->s4.n); bput(&c,o->enc.d,o->enc.n);
            uint8_t *dsc=c.d+m->descOff+(size_t)bi*DM_DESC;
            wr32(dsc,0,B->type); wr32(dsc,4,B->field4); wr32(dsc,8,base); wr32(dsc,12,manif);
            memcpy(dsc+0x10,B->name32,32);
        }
    }
    for(int bi=0;bi<m->nb;bi++){ free(bo[bi].s1.d); free(bo[bi].s2.d); free(bo[bi].s3.d); free(bo[bi].s4.d); free(bo[bi].enc.d); }
    free(bo);
    if(rc){ free(c.d); return 1; }
    *out=c.d; *outn=c.n; return 0;
}

int dm_write_file(DmModel *m, const char *path){
    uint8_t *d; uint32_t n;
    if(dm_write(m,&d,&n)) return 1;
    /* the target is usually the game's own container, so it is replaced only by a complete file */
    char tp[1800]; snprintf(tp,sizeof tp,"%s.part",path);
    FILE *f=fopen(tp,"wb");
    if(!f){ snprintf(m->err,sizeof m->err,"cannot write %s",tp); free(d); return 1; }
    int ok= fwrite(d,1,n,f)==n; if(fclose(f)) ok=0; free(d);
    if(!ok){ remove(tp); snprintf(m->err,sizeof m->err,"cannot write %s",path); return 1; }
    remove(path);
    if(rename(tp,path)){ snprintf(m->err,sizeof m->err,"cannot replace %s; the new container is %s",path,tp); return 1; }
    return 0;
}

#define BANK_MAGIC1 0x31424D44u  /* "DMB1": SC1 only -- read, never written */
#define BANK_MAGIC  0x32424D44u  /* "DMB2": a 0x68-byte event, a 36-byte name, the CT fields */

static void kv_put(Buf *b, const DmKVs *k){
    bput32(b,(uint32_t)k->n);
    for(int i=0;i<k->n;i++){ uint32_t L=(uint32_t)strlen(k->e[i].key); bput32(b,L); bput(b,k->e[i].key,L); bput32(b,k->e[i].n); bput(b,k->e[i].v,k->e[i].n); }
}
int dm_kv_save(const DmKVs *k, uint8_t **out, uint32_t *outn){ Buf b={0}; kv_put(&b,k); *out=b.d; *outn=b.n; return 0; }

int dm_bank_save(const DmBank *B, uint8_t **out, uint32_t *outn){
    Buf b={0};
    bput32(&b,BANK_MAGIC);
    bput(&b,B->name,sizeof B->name); bput32(&b,B->type); bput32(&b,B->field4); bput(&b,B->name32,36); bput32(&b,B->ct);
    bput32(&b,B->hflag); bput32(&b,B->h18);
    bput32(&b,(uint32_t)B->s4len); bput32(&b,B->s4h0); bput32(&b,B->s4h1); bput32(&b,B->s4h4);
    bput32(&b,(uint32_t)B->G); for(int g=0;g<8;g++) bput32(&b,B->tag[g]);
    bput32(&b,(uint32_t)B->nev); bput32(&b,(uint32_t)B->nrs); bput32(&b,(uint32_t)B->nnd);
    for(int i=0;i<B->nev;i++){ const DmEvent *e=&B->ev[i];
        bput32(&b,e->uid); bput(&b,e->rec,DM_EVMAX);
        const DmRef *r[2]={&e->a,&e->b};
        for(int k=0;k<2;k++){ bput32(&b,r[k]->kind); bput32(&b,r[k]->uid); bput32(&b,r[k]->raw); } }
    for(int i=0;i<B->nrs;i++){ const DmRes *r=&B->rs[i];
        bput32(&b,r->uid); bput(&b,r->rec,DM_S2);
        bput32(&b,r->inl); bput32(&b,r->padn); bput(&b,r->pad,3);
        bput32(&b,r->body.blob); bput32(&b,r->body.off); bput32(&b,r->body.n); bput32(&b,r->node);
        bput32(&b,r->snode); bput32(&b,r->sub); bput32(&b,r->ord); }
    for(int i=0;i<B->nnd;i++){ const DmNode *x=&B->nd[i];
        bput32(&b,x->uid); bput32(&b,x->et); bput32(&b,x->stride); bput32(&b,x->n); bput(&b,x->bytes,x->n);
        bput32(&b,(uint32_t)x->nw);
        for(int w=0;w<x->nw;w++){ bput32(&b,x->w[w].off); bput32(&b,x->w[w].kind); bput32(&b,x->w[w].v); bput32(&b,x->w[w].d); bput32(&b,x->w[w].raw); } }
    kv_put(&b,&B->kv);
    *out=b.d; *outn=b.n; return 0;
}

/* the bodies a saved bank state names, in place: fn gets each resource's three words (blob, off, n)
 * where they sit in the bytes, so a caller can move the blobs under a state without restoring it */
int dm_state_bodies(uint8_t *st, uint32_t n, void (*fn)(uint8_t *words, void *u), void *u){
    if(n<4) return 1;
    int v2= rd32(st,0)==BANK_MAGIC; if(!v2 && rd32(st,0)!=BANK_MAGIC1) return 1;
    const uint32_t head=4+(uint32_t)sizeof(((DmBank*)0)->name)+4+4+(v2? 36+4 : 32)+4+4+16+4+32;
    if(n<head+12) return 1;
    uint32_t ne=rd32(st,head), nr=rd32(st,head+4), at=head+12;
    uint64_t evb=(uint64_t)ne*(4+(v2? DM_EVMAX : DM_S1)+24); if(at+evb>n) return 1; at+=(uint32_t)evb;
    const uint32_t rsz=4+DM_S2+4+4+3+12+4+(v2? 12 : 0);
    for(uint32_t i=0;i<nr;i++){ if(at+rsz>n) return 1; fn(st+at+4+DM_S2+11,u); at+=rsz; }
    return 0;
}

typedef struct { const uint8_t *p; uint32_t n, at; int bad; } Rd;
static uint32_t g32(Rd *r){ if(r->at+4>r->n){ r->bad=1; return 0; } uint32_t v=rd32(r->p,r->at); r->at+=4; return v; }
static void gbytes(Rd *r, void *dst, uint32_t k){ if(r->at+k>r->n){ r->bad=1; memset(dst,0,k); return; } memcpy(dst,r->p+r->at,k); r->at+=k; }
static void kv_get(Rd *r, DmKVs *k){
    uint32_t n=g32(r); if(n>100000){ r->bad=1; return; }
    for(uint32_t i=0;i<n && !r->bad;i++){
        uint32_t L=g32(r); if(L>4096 || r->at+L>r->n){ r->bad=1; return; }
        char key[4097]; gbytes(r,key,L); key[L]=0;
        uint32_t vn=g32(r); if(r->at+vn>r->n){ r->bad=1; return; }
        dm_kv_set(k,key,r->p+r->at,vn); r->at+=vn; }
}
int dm_kv_restore(DmKVs *k, const uint8_t *in, uint32_t n){
    Rd r={in,n,0,0}; DmKVs t={0}; kv_get(&r,&t);
    if(r.bad){ dm_kv_clear(&t); return 1; }
    dm_kv_clear(k); *k=t; return 0;
}

int dm_bank_restore(DmModel *m, DmBank *B, const uint8_t *in, uint32_t n){
    Rd r={in,n,0,0};
    uint32_t mg=g32(&r); int v2= mg==BANK_MAGIC;
    if(!v2 && mg!=BANK_MAGIC1){ snprintf(m->err,sizeof m->err,"a bank's saved state is not one this build reads"); return 1; }
    DmBank t; memset(&t,0,sizeof t);
    gbytes(&r,t.name,sizeof t.name); t.name[sizeof t.name-1]=0;
    t.type=g32(&r); t.field4=g32(&r);
    if(v2){ gbytes(&r,t.name32,36); t.ct=(uint8_t)g32(&r); } else gbytes(&r,t.name32,32);
    t.hflag=g32(&r); t.h18=g32(&r);
    t.s4len=(int)g32(&r); t.s4h0=g32(&r); t.s4h1=g32(&r); t.s4h4=g32(&r);
    t.G=(int)g32(&r); for(int g=0;g<8;g++) t.tag[g]=g32(&r);
    int ne=(int)g32(&r), nr=(int)g32(&r), nn=(int)g32(&r);
    if(r.bad || ne<0 || nr<0 || nn<0 || ne>1000000 || nr>1000000 || nn>1000000){ snprintf(m->err,sizeof m->err,"a bank's saved state is damaged"); return 1; }
    t.ev=(DmEvent*)calloc((size_t)ne+1,sizeof(DmEvent)); t.evcap=ne+1;
    t.rs=(DmRes*)calloc((size_t)nr+1,sizeof(DmRes)); t.rscap=nr+1;
    t.nd=(DmNode*)calloc((size_t)nn+1,sizeof(DmNode)); t.ndcap=nn+1;
    for(int i=0;i<ne && !r.bad;i++){ DmEvent *e=&t.ev[t.nev++];
        e->uid=g32(&r); gbytes(&r,e->rec,v2? DM_EVMAX : DM_S1);
        DmRef *rf[2]={&e->a,&e->b};
        for(int k=0;k<2;k++){ rf[k]->kind=(uint8_t)g32(&r); rf[k]->uid=g32(&r); rf[k]->raw=g32(&r); } }
    for(int i=0;i<nr && !r.bad;i++){ DmRes *x=&t.rs[t.nrs++];
        x->uid=g32(&r); gbytes(&r,x->rec,DM_S2);
        x->inl=(uint8_t)g32(&r); x->padn=(uint8_t)g32(&r); gbytes(&r,x->pad,3);
        x->body.blob=g32(&r); x->body.off=g32(&r); x->body.n=g32(&r); x->node=g32(&r);
        if(v2){ x->snode=g32(&r); x->sub=g32(&r); x->ord=g32(&r); } else { x->sub=x->ord=0xFFFFFFFFu; } }
    for(int i=0;i<nn && !r.bad;i++){ DmNode *x=&t.nd[t.nnd++];
        x->uid=g32(&r); x->et=g32(&r); x->stride=g32(&r); x->n=g32(&r);
        if(x->n>r.n){ r.bad=1; break; }
        x->bytes=(uint8_t*)malloc(x->n?x->n:1); gbytes(&r,x->bytes,x->n);
        int nw=(int)g32(&r); if(nw<0 || nw>1000000){ r.bad=1; break; }
        x->w=(DmWord*)calloc((size_t)nw+1,sizeof(DmWord)); x->wcap=nw+1;
        for(int w=0;w<nw;w++){ x->w[w].off=g32(&r); x->w[w].kind=(uint8_t)g32(&r); x->w[w].v=g32(&r); x->w[w].d=g32(&r); x->w[w].raw=g32(&r); }
        x->nw=nw; }
    if(!r.bad) kv_get(&r,&t.kv);
    if(r.bad){ dm_bank_clear(&t); snprintf(m->err,sizeof m->err,"a bank's saved state is damaged"); return 1; }
    uint32_t mx=0;
    for(int i=0;i<t.nev;i++) if(t.ev[i].uid>mx) mx=t.ev[i].uid;
    for(int i=0;i<t.nrs;i++) if(t.rs[i].uid>mx) mx=t.rs[i].uid;
    for(int i=0;i<t.nnd;i++) if(t.nd[i].uid>mx) mx=t.nd[i].uid;
    if(mx>=m->next_uid) m->next_uid=mx+1;
    dm_bank_clear(B); *B=t;
    return 0;
}
