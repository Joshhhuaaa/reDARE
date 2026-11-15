/* Chaos Theory / Double Agent v2 Xbox: new records and new event names. Every record copies a shipped one of the
 * same type, this bank's first, so the words nobody has named are the template's (op_ct_template_note) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dare.h"
#include "ops_int.h"
#include <sys/types.h>
#include <sys/stat.h>
#ifdef _WIN32
  #include <windows.h>
#else
  #define MAX_PATH 260
#endif

static char g_tpl[160];   /* the last template's description, for the GUI and the CLI */
const char* op_ct_template_note(void){ return g_tpl; }

static uint32_t ct_res_id(const DmBank *B, uint32_t pkg){
    for(uint32_t n=0x8000;n<0xFFFF;n++){ uint32_t id=(pkg<<16)|n; if(op_res_by_id(B,id)<0) return id; }
    return (pkg<<16)|0xFFFF;
}
static int cnt_off(const DmBank *B, uint32_t et){ return B->ct==2? ((et==2||et==5)? 0x2C : 0x1C) : ((et==2||et==5)? 0x28 : 0x18); }

/* a resource of type et to copy: this bank first, then the others; ok() may narrow it */
typedef int (*ResOk)(const DmBank *B, const DmRes *r, const void *ctx);
static int res_template(DmModel *m, int b, uint32_t et, ResOk ok, const void *ctx, uint8_t *rec, int *tb){
    for(int pass=0;pass<2;pass++) for(int k=0;k<m->nb;k++){
        int bi= pass? k : b; if(pass && k==b) continue; if(!pass && k>0) break;
        const DmBank *B=&m->b[bi];
        for(int i=0;i<B->nrs;i++){ const DmRes *r=&B->rs[i]; if(rd32(r->rec,4)!=et) continue; if(ok && !ok(B,r,ctx)) continue;
            memcpy(rec,r->rec,dm_res_size(B)); if(tb) *tb=bi;
            snprintf(g_tpl,sizeof g_tpl,"record words from resource 0x%08x of %s",rd32(r->rec,0),B->name); return 0; } }
    return 1;
}

int ct_add_silence_in(DareProj *p, int b, uint32_t pkg, uint32_t s16, uint32_t *out){
    DmBank *B; if(op_bank_any(p,b,&B)) return 1;
    if(s16==0 || s16>(600u<<16)) return op_fail("a Silence is 0..600 s");
    DmModel *m=dp_model(p); uint8_t rec[DM_S2]; memset(rec,0,sizeof rec);
    if(res_template(m,b,8,NULL,NULL,rec,NULL)) return op_fail("no Silence in this project to take the record from");
    dp_touch(p,b); B=&m->b[b];
    DmRes *r=dm_new_res(m,B,-1); memcpy(r->rec,rec,DM_S2);
    wr32(r->rec,0,ct_res_id(B,pkg));
    if(B->ct==2){ float f=(float)((double)s16/65536.0); uint32_t v; memcpy(&v,&f,4); wr32(r->rec,0x1C,v); } else wr32(r->rec,0x18,s16);
    r->node=0; r->snode=0; r->inl=0; r->sub=r->ord=0xFFFFFFFFu;
    if(out) *out=r->uid;
    return 0;
}

int ct_add_pool_in(DareProj *p, int b, uint32_t sc1_et, uint32_t pkg, const uint32_t *mem, int n, uint32_t *out){
    DmBank *B; if(op_bank_any(p,b,&B)) return 1;
    uint32_t et= sc1_et==10? 4 : sc1_et==8? 3 : sc1_et==4? 2 : 0;
    if(!et) return op_fail("a Random, Switch or Sequence can be made");
    if(n<1) return op_fail("a resource needs at least one element");
    if(n>64) return op_fail("a resource holds at most 64 elements");
    for(int k=0;k<n;k++) if(dm_res_index(B,mem[k])<0) return op_fail("an element is not in this sound map");
    DmModel *m=dp_model(p); uint8_t rec[DM_S2];
    if(res_template(m,b,et,NULL,NULL,rec,NULL)) return op_fail("no %s in this project to take the record from",et==4? "Random" : et==3? "Switch" : "Sequence");
    dp_touch(p,b); B=&m->b[b];
    DmNode *x=dm_new_node(m,B,-1); uint32_t nu=x->uid;
    x->et=et; x->stride=(uint32_t)(B->ct==2? (et==2?4 : et==3?8 : 12) : (et==2?4 : et==3?8 : 16));
    DmRes *r=dm_new_res(m,B,-1); memcpy(r->rec,rec,DM_S2);
    wr32(r->rec,0,ct_res_id(B,pkg)); wr32(r->rec,(size_t)cnt_off(B,et),0);
    r->node=nu; r->snode=0; r->inl=0; r->body.n=0; r->sub=r->ord=0xFFFFFFFFu;
    uint32_t w=65536u/(uint32_t)n;
    for(int k=0;k<n;k++){
        uint8_t el[64]={0};
        dm_elem_insert(B,r,k,el,mem[k]);
        if(et==4) dm_elem_set_value(B,r,k, k+1<n? w : 65536u-w*(uint32_t)(n-1));
        else if(et==3) dm_elem_set_value(B,r,k,(uint32_t)k);
    }
    if(out) *out=r->uid;
    return 0;
}

static int inline_sample(const DmBank *B, const DmRes *r, const void *ctx){
    int ch=*(const int*)ctx;
    if(!r->inl) return 0;
    uint32_t codec=rd32(r->rec,B->ct==2? 0x48 : 0x50), c=rd32(r->rec,B->ct==2? 0x44 : 0x4C);
    if(codec!=0) return 0;                 /* CT: PCM; DA: Xbox IMA */
    return ch<0 || (int)c==ch;
}
int ct_add_sample_in(DareProj *p, int b, uint32_t pkg, const char *wav, uint32_t *out){
    DmBank *B; if(op_bank_any(p,b,&B)) return 1;
    long fr; int ch, rate; int16_t *pcm=op_read_wav(wav,&fr,&ch,&rate);
    if(!pcm) return op_fail("%s is not a 16-bit PCM WAV",wav);
    free(pcm);
    DmModel *m=dp_model(p); uint8_t rec[DM_S2];
    /* a template of the WAV's channel count keeps the words that differ between mono and stereo
     * Samples right; without one the WAV is mixed to the template's */
    int any=-1;
    if(res_template(m,b,1,inline_sample,&ch,rec,NULL) && res_template(m,b,1,inline_sample,&any,rec,NULL))
        return op_fail("no inline Sample in this project to take the record from");
    dp_touch(p,b); B=&m->b[b];
    DmRes *r=dm_new_res(m,B,-1); memcpy(r->rec,rec,DM_S2);
    wr32(r->rec,0,ct_res_id(B,pkg));
    /* one-shot: the replacement below keeps a loop only where the record had one */
    if(B->ct==2){ wr32(r->rec,0x30,0); wr32(r->rec,0x34,0); } else { wr32(r->rec,0x38,0); wr32(r->rec,0x3C,0); }
    wr32(r->rec,0x10,0);
    r->inl=1; r->node=0; r->snode=0; r->sub=r->ord=0xFFFFFFFFu; r->body.n=0; r->padn=0;
    uint32_t uid=r->uid;
    char note[160]; snprintf(note,sizeof note,"%s",g_tpl);
    if(ct_replace_core(p,b,uid,wav,NULL,0,1)) return 1;
    snprintf(g_tpl,sizeof g_tpl,"%s",note);
    if(out) *out=uid;
    return 0;
}

typedef struct { uint32_t et; int inl; uint32_t pkg; int strict; } PlayCtx;
static int ev_template(DmModel *m, int b, uint32_t type, const PlayCtx *c, uint8_t *rec){
    for(int level=(c? 3 : 0); level>=0; level--)
        for(int pass=0;pass<2;pass++) for(int k=0;k<m->nb;k++){
            int bi= pass? k : b; if(pass && k==b) continue; if(!pass && k>0) break;
            const DmBank *B=&m->b[bi];
            for(int i=0;i<B->nev;i++){ const DmEvent *e=&B->ev[i]; if(rd32(e->rec,4)!=type) continue;
                if(c && level>0){
                    if(e->a.kind!=DM_REF_RES) continue;
                    int t=dm_res_index(B,e->a.uid); if(t<0) continue;
                    const DmRes *r=&B->rs[t];
                    if(rd32(r->rec,4)!=c->et) continue;
                    if(level>=2 && c->et==1 && (int)r->inl!=c->inl) continue;
                    if(level>=3 && (rd32(e->rec,0)>>16)!=c->pkg) continue;
                }
                memcpy(rec,e->rec,dm_ev_size(B));
                snprintf(g_tpl,sizeof g_tpl,"event words from 0x%08x of %s",rd32(e->rec,0),B->name);
                return 0; } }
    return 1;
}
int ct_add_play_in(DareProj *p, int b, uint32_t id, uint32_t res, uint32_t *out){
    DmBank *B; if(op_bank_any(p,b,&B)) return 1;
    int ri=dm_res_index(B,res); if(ri<0) return op_fail("that resource is not in this sound map");
    if(op_ev_by_id(B,id)>=0) return op_fail("event 0x%08x is already in this sound map",id);
    DmModel *m=dp_model(p); const DmRes *r=&B->rs[ri];
    PlayCtx c={ rd32(r->rec,4), r->inl, id>>16, 0 };
    uint8_t rec[DM_EVMAX]; memset(rec,0,sizeof rec);
    if(ev_template(m,b,1,&c,rec)) return op_fail("no Play event in this project to take the record from");
    dp_touch(p,b); B=&m->b[b];
    DmEvent *e=dm_new_event(m,B,-1); memcpy(e->rec,rec,DM_EVMAX);
    wr32(e->rec,0,id); wr32(e->rec,4,1);
    e->a.kind=DM_REF_RES; e->a.uid=res; e->a.raw=0; e->b.kind=DM_REF_RAW; e->b.raw=rd32(e->rec,12);
    if(out) *out=e->uid;
    return 0;
}
/* a Stop (type 2) of one of this bank's Play events */
int ct_add_stop_in(DareProj *p, int b, uint32_t id, uint32_t target, uint32_t *out){
    DmBank *B; if(op_bank_any(p,b,&B)) return 1;
    int ti=dm_ev_index(B,target); if(ti<0) return op_fail("that event is not in this sound map");
    if(rd32(B->ev[ti].rec,4)!=1) return op_fail("a Stop ends a Play");
    if(op_ev_by_id(B,id)>=0) return op_fail("event 0x%08x is already in this sound map",id);
    DmModel *m=dp_model(p); uint8_t rec[DM_EVMAX]; memset(rec,0,sizeof rec);
    if(ev_template(m,b,2,NULL,rec)) return op_fail("no Stop event in this project to take the record from");
    dp_touch(p,b); B=&m->b[b];
    DmEvent *e=dm_new_event(m,B,-1); memcpy(e->rec,rec,DM_EVMAX);
    wr32(e->rec,0,id); wr32(e->rec,4,2);
    e->a.kind=DM_REF_EV; e->a.uid=target; e->a.raw=0; e->b.kind=DM_REF_RAW; e->b.raw=rd32(e->rec,12);
    if(out) *out=e->uid;
    return 0;
}

/* new names go into loose packages, written in place (.bak kept); Chaos Theory's in Data\Sounds, which the game
 * reads before dynamic-pc.umd */
static int is_dir(const char *p){ struct stat st; return p && !stat(p,&st) && (st.st_mode & 0x4000); }
static int umd_of(const char *uax, char *out, size_t cap){
    size_t L=strlen(uax);
    if(L>4 && !strcasecmp(uax+L-4,".umd")){ snprintf(out,cap,"%s",uax); return 1; }
    if(!is_dir(uax)) return 0;
    char t[1400]; snprintf(t,sizeof t,"%s/dynamic-pc.umd",uax); FILE *f=fopen(t,"rb"); if(f){ fclose(f); snprintf(out,cap,"%s",t); return 1; }
    return 0;
}
int op_ct_mint_event(DareProj *p, uint32_t pkg, const char *bank_hint, const char *name, uint32_t *out_id, char *written, int cap){
    op_clear_error();
    if(written && cap) written[0]=0;
    if(op_editable(p)) return 1;
    DmModel *m=dp_model(p);
    if(!name || !*name) return op_fail("a new event needs a name");
    const char *stem=dp_package_name(p,pkg,bank_hint);
    if(!stem) return op_fail("no UAX package is known for package 0x%04x",pkg);
    char st[96]; snprintf(st,sizeof st,"%s",stem);
    char uax[1400]; snprintf(uax,sizeof uax,"%s",dp_uax_dir(p)? dp_uax_dir(p) : "");   /* a copy: the reload below rewrites the project's */
    if(!uax[0]) return op_fail("the project has no UAX folder or .umd");
    char umd[1400], src[1500], dst[1500]; DareUaxPkg *u=NULL;
    if(umd_of(uax,umd,sizeof umd)) return op_fail("new names go into the loose packages in Data\\Sounds: run the game once with -extractumd");
    else {
        snprintf(src,sizeof src,"%s/%s.uax",uax,st); snprintf(dst,sizeof dst,"%s",src);
        u=dare_uaxpkg_open(src);
    }
    if(!u) return op_fail("%s",dare_uaxpkg_error());
    if(dare_uaxpkg_find(u,name)>=0){ dare_uaxpkg_close(u); return op_fail("%s already exports %s",st,name); }
    uint32_t id=op_next_name_id(p,u);
    if(!id){ dare_uaxpkg_close(u); return op_fail("%s",dare_uaxpkg_error()[0]? dare_uaxpkg_error() : "no free event id in the package"); }
    char bak[1500];
    if(dare_uaxpkg_add_sound(u,name,id,NULL) || dare_uaxpkg_save(u,dst,bak,sizeof bak)){ op_fail("%s",dare_uaxpkg_error()); dare_uaxpkg_close(u); return 1; }
    dare_uaxpkg_close(u);
    dp_reload_symbols(p,uax);
    if(out_id) *out_id=id;
    if(written && cap) snprintf(written,(size_t)cap,"%s",dst);
    return 0;
}

/* what op_graft_in carries for an event, for one resource; a fix-bank member is matched by Id in this project's
 * fix bank, and the donor's Id is kept when the bank does not use it */
int ct_import_resource(DareProj *p, int b, DmModel *D, int db, uint32_t dres, uint32_t *out){
    DmBank *T; if(op_bank_any(p,b,&T)) return 1;
    if(!D || db<0 || db>=D->nb) return op_fail("no source map");
    const DmBank *S=&D->b[db];
    int si=dm_res_index(S,dres); if(si<0) return op_fail("the source map has no such resource");
    DmModel *m=dp_model(p);
    uint8_t *rres=(uint8_t*)calloc((size_t)S->nrs+1,1), *rnd=(uint8_t*)calloc((size_t)S->nnd+1,1);
    op_closure(S,si,rres);
    for(int i=0;i<S->nrs;i++) if(rres[i]){
        if(S->rs[i].node){ int k=dm_node_index(S,S->rs[i].node); if(k>=0) rnd[k]=1; }
        if(S->rs[i].snode){ int k=dm_node_index(S,S->rs[i].snode); if(k>=0) rnd[k]=1; } }
    for(int more=1;more;){ more=0;
        for(int k=0;k<S->nnd;k++) if(rnd[k]) for(int w=0;w<S->nd[k].nw;w++) if(S->nd[k].w[w].kind==DM_W_PTR){ int j=dm_node_index(S,S->nd[k].w[w].v); if(j>=0 && !rnd[j]){ rnd[j]=1; more=1; } } }
    int miss=0;
    for(int k=0;k<S->nnd;k++) if(rnd[k]) for(int w=0;w<S->nd[k].nw;w++) if(S->nd[k].w[w].kind==DM_W_FIXRES && !op_fix_res_map(D,m,S->nd[k].w[w].v)) miss++;
    if(miss){ free(rres); free(rnd); return op_fail("%d of what it plays is in the source container's Map Fix and not in this project's",miss); }
    dp_touch(p,b); T=&m->b[b];
    OpMap *map=(OpMap*)malloc(sizeof(OpMap)*(size_t)(S->nrs+S->nnd+1)); int nm=0;
    for(int k=0;k<S->nnd;k++){ if(!rnd[k]) continue;
        DmNode *x=dm_new_node(m,T,-1); uint32_t nu=x->uid; *x=S->nd[k]; x->uid=nu;
        x->bytes=(uint8_t*)malloc(x->n?x->n:1); memcpy(x->bytes,S->nd[k].bytes,x->n);
        x->w=(DmWord*)malloc(sizeof(DmWord)*(size_t)(x->nw+1)); memcpy(x->w,S->nd[k].w,sizeof(DmWord)*(size_t)x->nw); x->wcap=x->nw+1;
        map[nm].from=S->nd[k].uid; map[nm].to=nu; nm++; }
    int nrs0=T->nrs; uint32_t taken[4096]; int ntaken=0;
    for(int i=0;i<S->nrs;i++){ if(!rres[i]) continue;
        DmRes *r=dm_new_res(m,T,-1); uint32_t nu=r->uid; *r=S->rs[i]; r->uid=nu;
        uint32_t id=rd32(S->rs[i].rec,0); int used=0;
        for(int k=0;k<nrs0;k++) if(rd32(T->rs[k].rec,0)==id) used=1;
        for(int k=0;k<ntaken;k++) if(taken[k]==id) used=1;
        if(used){ uint32_t pk=id&0xFFFF0000u; for(uint32_t n=0x8000;n<0xFFFF;n++){ uint32_t c=pk|n; int u2=0;
                for(int k=0;k<T->nrs && !u2;k++) if(rd32(T->rs[k].rec,0)==c) u2=1;
                for(int k=0;k<ntaken && !u2;k++) if(taken[k]==c) u2=1;
                if(!u2){ id=c; break; } } }
        if(ntaken<4096) taken[ntaken++]=id;
        wr32(r->rec,0,id);
        if(r->inl){ const uint8_t *bd=dm_body(D,&S->rs[i].body); r->body.blob=dm_blob_add(m,bd? bd : (const uint8_t*)"",bd? S->rs[i].body.n : 0); r->body.off=0; T=&m->b[b]; }
        else r->body.n=0;
        if(r->node) r->node=op_map_get(map,nm,r->node);
        if(r->snode) r->snode=op_map_get(map,nm,r->snode);
        r->sub=r->ord=0xFFFFFFFFu;
        map[nm].from=S->rs[i].uid; map[nm].to=nu; nm++; }
    for(int i=0;i<T->nnd;i++){ DmNode *x=&T->nd[i]; int mine=0; for(int j=0;j<nm;j++) if(map[j].to==x->uid){ mine=1; break; }
        if(!mine) continue;
        for(int w=0;w<x->nw;w++){
            if(x->w[w].kind==DM_W_FIXRES){ x->w[w].v=op_fix_res_map(D,m,x->w[w].v); continue; }
            uint32_t t2=op_map_get(map,nm,x->w[w].v); if(t2) x->w[w].v=t2; } }
    uint32_t nu=op_map_get(map,nm,dres);
    free(map); free(rres); free(rnd);
    if(out) *out=nu;
    snprintf(g_tpl,sizeof g_tpl,"%d record(s) and list(s) from %s",nm,S->name);
    return 0;
}

/* a level opens only the files its .ini lists, so a Sample from another level's bank may name one it never opens:
 * its audio becomes its body and the export appends it to a copy of the file now named. *out_n: Samples moved. */
static int name_node(DmModel *m, DmBank *B, const char *file, uint32_t *uid){
    for(int k=0;k<B->nnd;k++){ const DmNode *x=&B->nd[k]; size_t L=strlen(file);
        if(x->n>=L+1 && !memcmp(x->bytes,file,L) && (x->bytes[L]==0 || x->bytes[L]==' ')){
            /* a name node holds the name alone (space-padded, NUL-ended) */
            int only=1; for(uint32_t i=(uint32_t)L;i<x->n;i++) if(x->bytes[i]!=0 && x->bytes[i]!=' ') only=0;
            if(only){ *uid=x->uid; return 0; } } }
    size_t L=strlen(file), n=(L+1+3)&~(size_t)3;
    DmNode *x=dm_new_node(m,B,-1); x->bytes=(uint8_t*)calloc(n,1); memcpy(x->bytes,file,L); x->n=(uint32_t)n; x->et=0; x->stride=0;
    *uid=x->uid; return 0;
}
int op_ct_move_audio(DareProj *p, int b, uint32_t res, const char *file, int *out_n){
    if(out_n) *out_n=0;
    DmModel *m=dp_model(p);
    if(!m || m->dialect==DM_SC1) return op_fail("this moves a Chaos Theory or Double Agent Sample's audio");
    DmBank *B; DmRes *r0; if(op_res_edit(p,b,res,&B,&r0)) return 1;
    if(!file || !*file) return op_fail("which file?");
    /* DARE's file table key refuses 36+ characters or any byte >= 0x80 before it looks for the file */
    for(const char *c=file;*c;c++) if((unsigned char)*c>=0x80 || *c=='\\' || *c=='/' || *c==':') return op_fail("a file name is plain ASCII, without a folder");
    if(strlen(file)>35) return op_fail("a file name holds at most 35 characters");
    { const char *dot=strrchr(file,'.'); if(!dot || dot==file || strlen(dot)!=4) return op_fail("a file name ends in its extension, as Amb_<Map>_<Area>.SS0 does"); }
    uint8_t *mark=(uint8_t*)calloc((size_t)B->nrs+1,1); op_closure(B,dm_res_index(B,res),mark);
    int want=0; for(int i=0;i<B->nrs;i++) if(mark[i] && rd32(B->rs[i].rec,4)==1 && !B->rs[i].inl) want++;
    if(!want){ free(mark); return op_fail("nothing external to move: its Samples are inline"); }
    /* a file found nowhere is the project's own: the export writes it from the project's audio alone */
    char key[160]; snprintf(key,sizeof key,"newfile:%s",file);
    uint32_t kn=0; int fresh=0;
    if(!dm_kv_get(&m->kv,key,&kn)){ long en=0; int own=0; uint8_t *e=dp_file(p,file,&en,&own); fresh= !e; if(e && own) free(e); }
    dp_step(p,"Move audio into file"); dp_touch(p,b); B=&m->b[b];
    if(fresh){ dp_touch(p,-1); dm_kv_set(&m->kv,key,"",0); }
    uint32_t nu=0; name_node(m,B,file,&nu);
    int moved=0, fail=0, nold=0; uint32_t old[64];
    for(int i=0;i<B->nrs && !fail;i++){ DmRes *r=&B->rs[i]; if(!mark[i] || rd32(r->rec,4)!=1 || r->inl) continue;
        if(r->snode==nu) continue;
        if(!r->body.n){
            /* the audio as it stands: read from the file the record names now */
            char fn[128]=""; int k=dm_node_index(B,r->snode);
            if(k>=0){ int j=0; for(;j<127 && (uint32_t)j<B->nd[k].n && B->nd[k].bytes[j];j++) fn[j]=(char)B->nd[k].bytes[j]; fn[j]=0; while(j>0 && fn[j-1]==' ') fn[--j]=0; }
            long en=0; int own=0; uint8_t *e= fn[0]? dp_file(p,fn,&en,&own) : NULL;
            uint32_t off=rd32(r->rec,0x10), sz=rd32(r->rec,0x08);
            if(!e || (long)off+(long)sz>en){ if(e && own) free(e); fail=1; op_fail("%s is not beside the source container (or in the UAX folder) to read the audio from",fn[0]? fn : "the Sample's file"); break; }
            r->body.blob=dm_blob_add(m,e+off,sz); r->body.off=0; r->body.n=sz;
            if(own) free(e);
            B=&m->b[b]; r=&B->rs[i];
        }
        if(nold<64) old[nold++]=r->snode;
        r->snode=nu; moved++;
    }
    free(mark);
    if(fail){ dp_cancel(p); return 1; }
    /* the file names the moved Samples left, once nothing reads them, would stay in §3 as dead bytes */
    for(int q=0;q<nold;q++){ int k=dm_node_index(B,old[q]); if(k<0) continue;
        int used=0; for(int i=0;i<B->nrs && !used;i++) used= B->rs[i].snode==old[q] || B->rs[i].node==old[q];
        for(int j=0;j<B->nnd && !used;j++) for(int w=0;w<B->nd[j].nw && !used;w++) used= B->nd[j].w[w].kind==DM_W_PTR && B->nd[j].w[w].v==old[q];
        if(!used) dm_del_node(B,k); }
    if(out_n) *out_n=moved;
    dp_commit(p); return 0;
}
/* the external files a bank's records name, for a picker */
int op_ct_bank_files(DareProj *p, int b, char (*names)[64], int cap){
    DmBank *B; if(op_bank_any(p,b,&B)) return 0;
    int n=0;
    for(int i=0;i<B->nrs;i++){ const DmRes *r=&B->rs[i]; if(!r->snode) continue; int k=dm_node_index(B,r->snode); if(k<0) continue;
        char f[64]; int j=0; for(;j<63 && (uint32_t)j<B->nd[k].n && B->nd[k].bytes[j];j++) f[j]=(char)B->nd[k].bytes[j]; f[j]=0; while(j>0 && f[j-1]==' ') f[--j]=0;
        int dup=0; for(int q=0;q<n;q++) if(!strcasecmp(names[q],f)) dup=1;
        if(!dup && n<cap) snprintf(names[n++],64,"%s",f); }
    return n;
}

/* retail's area: Amb_<map>_<area>.SS0 of mono type-5 streams, looping Ambiance Sounds (an EZoneInfo's AmbianceSounds) and
 * a Random of Random FX Sounds (an ESoundVolume's RandomFXEvent); records copied from the install's MAPS.SM0 */
typedef struct { const DmBank *bb, *rb; const DmRes *bed, *one, *rnd; const DmEvent *bedP, *rndP; } AreaTpl;
static int area_t5(const DmRes *r, int loop){
    return rd32(r->rec,4)==1 && !r->inl && r->snode && rd32(r->rec,0x50)==3 && rd32(r->rec,0x4C)==1 && (rd32(r->rec,0x28)==1)==loop;
}
static int area_templates(const DmModel *D, AreaTpl *t){
    memset(t,0,sizeof *t);
    for(int b=0;b<D->nb && !(t->bed && t->rnd);b++){ const DmBank *B=&D->b[b]; if(B->type==1) continue;
        for(int i=0;i<B->nev;i++){ const DmEvent *e=&B->ev[i];
            if(rd32(e->rec,4)!=1 || e->a.kind!=DM_REF_RES) continue;
            int ri=dm_res_index(B,e->a.uid); if(ri<0) continue;
            const DmRes *r=&B->rs[ri];
            if(!t->bed && area_t5(r,1)){ t->bed=r; t->bedP=e; t->bb=B; }
            if(!t->rnd && rd32(r->rec,4)==4){
                uint32_t mu[64]; int n=dm_members(B,r,mu,NULL,64), ok= n>0 && n<=64;
                for(int k=0;k<n && ok;k++){ int mi=dm_res_index(B,mu[k]); ok= mi>=0 && area_t5(&B->rs[mi],0); }
                if(ok){ t->rnd=r; t->rndP=e; t->rb=B; t->one=&B->rs[dm_res_index(B,mu[0])]; } } } }
    return !(t->bed && t->rnd);
}
/* a template Sample's type-5 header, from its file in dir */
static int area_hdr(const DmBank *B, const DmRes *r, const char *dir, uint8_t *hdr){
    int k=dm_node_index(B,r->snode); if(k<0) return 1;
    char fn[128]; int j=0; for(;j<127 && (uint32_t)j<B->nd[k].n && B->nd[k].bytes[j];j++) fn[j]=(char)B->nd[k].bytes[j]; fn[j]=0; while(j>0 && fn[j-1]==' ') fn[--j]=0;
    char path[1600]; snprintf(path,sizeof path,"%s/%s",dir,fn);
    FILE *f=fopen(path,"rb"); if(!f) return 1;
    int ok= !fseek(f,(long)rd32(r->rec,0x10),SEEK_SET) && fread(hdr,1,28,f)==28 && hdr[0]==5;
    fclose(f); return !ok;
}
typedef struct { uint8_t *d; size_t n; long fr; int rate; } AreaWav;
static int area_encode(const char *wav, const uint8_t *hdr, AreaWav *w){
    long fr; int ch, rate; int16_t *pcm=op_read_wav(wav,&fr,&ch,&rate);
    if(!pcm) return op_fail("%s is not a 16-bit PCM WAV",wav);
    if(rate<4000 || rate>48000 || fr<=10){ free(pcm); return op_fail("%s: %d Hz, %ld frames (4000..48000 Hz and more than 10 frames)",wav,rate,fr); }
    if(ch==2) for(long i=0;i<fr;i++) pcm[i]=(int16_t)(((int)pcm[2*i]+(int)pcm[2*i+1])/2);   /* retail's area audio is mono */
    int rc=dare_encode_ubi_v(pcm,fr,1,5,hdr,&w->d,&w->n); free(pcm);
    if(rc) return op_fail("%s: the encode failed",wav);
    w->fr=fr; w->rate=rate; return 0;
}
static uint32_t area_sample(DmModel *m, DmBank *B, const DmRes *tpl, uint32_t band, uint32_t nu, const AreaWav *w, int loop){
    DmRes *r=dm_new_res(m,B,-1); memcpy(r->rec,tpl->rec,DM_S2);
    uint32_t F=(uint32_t)w->fr, N=(uint32_t)w->n;
    wr32(r->rec,0,ct_res_id(B,band)); wr32(r->rec,0x08,N); wr32(r->rec,0x10,0); wr32(r->rec,0x14,0);
    wr32(r->rec,0x28,(uint32_t)loop);
    wr32(r->rec,0x30,loop? 0 : F); wr32(r->rec,0x34,loop? 0 : N); wr32(r->rec,0x38,loop? F : 0); wr32(r->rec,0x3C,loop? N : 0);
    wr32(r->rec,0x40,(uint32_t)w->rate/2); wr32(r->rec,0x44,(uint32_t)w->rate); wr32(r->rec,0x48,16); wr32(r->rec,0x4C,1); wr32(r->rec,0x50,3);
    r->inl=0; r->node=0; r->snode=nu; r->sub=r->ord=0xFFFFFFFFu; r->padn=0;
    uint32_t uid=r->uid;
    uint32_t blob=dm_blob_add(m,w->d,N);
    r=&B->rs[dm_res_index(B,uid)]; r->body.blob=blob; r->body.off=0; r->body.n=N;
    return uid;
}
static void area_play(DmModel *m, DmBank *B, const DmEvent *tpl, uint32_t id, uint32_t res){
    DmEvent *e=dm_new_event(m,B,-1); memcpy(e->rec,tpl->rec,DM_EVMAX);
    wr32(e->rec,0,id); wr32(e->rec,4,1);
    e->a.kind=DM_REF_RES; e->a.uid=res; e->a.raw=0; e->b.kind=DM_REF_RAW; e->b.raw=rd32(e->rec,12);
}
int op_ct_add_area(DareProj *p, int b, const char *area, const char *const *bed, int nbed, const char *const *one, int none, char *msg, int cap){
    op_clear_error(); if(msg && cap) msg[0]=0;
    DmBank *B; if(op_bank_any(p,b,&B)) return 1;
    DmModel *m=dp_model(p);
    if(m->dialect!=DM_SCCT || m->lm) return op_fail("an ambient area goes into a Chaos Theory MAPS.SM0");
    if(!area || !*area) return op_fail("the area needs a name");
    for(const char *c=area;*c;c++) if(!((*c>='0'&&*c<='9')||(*c>='A'&&*c<='Z')||(*c>='a'&&*c<='z')||*c=='_')) return op_fail("an area name is letters, digits and _");
    if(nbed<0 || nbed>4) return op_fail("an area has at most four Ambiance Sounds");
    if(none<0 || none>64) return op_fail("a Random holds at most 64 Random FX Sounds");
    if(!nbed && !none) return op_fail("give the area Ambiance Sounds, Random FX Sounds or both");
    char file[64], pkg[96], nm[5][128];
    snprintf(file,sizeof file,"Amb_%s_%s.SS0",B->name,area);
    if(strlen(file)>35) return op_fail("%s is longer than the 35 characters a file name holds: shorten the area name",file);
    snprintf(pkg,sizeof pkg,"SCX_Amb_%s",B->name);
    for(int k=0;k<nbed;k++) snprintf(nm[k],sizeof nm[k],"Play_Amb_%s_%s_%d",B->name,area,k+1);
    snprintf(nm[4],sizeof nm[4],"Play_random_Amb_%s_%s_Rnd",B->name,area);
    char dir[1400]; snprintf(dir,sizeof dir,"%s",dp_uax_dir(p)? dp_uax_dir(p) : "");   /* a copy: the mints reload the project's */
    if(!dir[0]) return op_fail("the project has no Sounds folder");
    { long en=0; int own=0; uint8_t *e=dp_file(p,file,&en,&own); if(e && own) free(e); if(e) return op_fail("%s already exists",file); }
    char src[1500]; snprintf(src,sizeof src,"%s/MAPS.SM0",dir);
    DmModel *D=op_donor(src); if(!D) return 1;
    AreaTpl t; if(area_templates(D,&t)) return op_fail("%s has no ambient bed and Random to take the records from",src);
    uint8_t hb[28], ho[28];
    if(area_hdr(t.bb,t.bed,dir,hb) || area_hdr(t.rb,t.one,dir,ho)) return op_fail("the template Samples' files are not in %s",dir);
    /* everything that can fail before anything is written */
    AreaWav w[68]; memset(w,0,sizeof w); int nw=0, rc=0;
    for(int k=0;k<nbed && !rc;k++) rc=area_encode(bed[k],hb,&w[nw++]);
    for(int k=0;k<none && !rc;k++) rc=area_encode(one[k],ho,&w[nw++]);
    char up[1600]; snprintf(up,sizeof up,"%s/%s.uax",dir,pkg);
    DareUaxPkg *u= rc? NULL : dare_uaxpkg_open(up);
    if(u){ for(int k=0;k<5 && !rc;k++){ if(k<4 && k>=nbed) continue; if(k==4 && !none) continue;
               if(dare_uaxpkg_find(u,nm[k])>=0) rc=op_fail("%s.uax already names %s",pkg,nm[k]); } }
    /* the names: the package first (made with the first of them), then the rest */
    uint32_t id[5]={0}, band=0; int first=-1;
    if(!rc && u){ uint32_t x=0; if(dare_uaxpkg_count(u)>0) dare_uaxpkg_get(u,0,NULL,0,&x,NULL,0); band=x>>16; if(!band) rc=op_fail("%s.uax names no id to take its band from",pkg); }
    if(u) dare_uaxpkg_close(u);
    if(!rc && !band){ first= nbed? 0 : 4; rc=op_new_package(p,pkg,nm[first],&id[first]); band=id[first]>>16; }
    for(int k=0;k<5 && !rc;k++){ if(k==first || (k<4 && k>=nbed) || (k==4 && !none)) continue;
        rc=op_ct_mint_event(p,band,B->name,nm[k],&id[k],NULL,0); }
    if(rc){ for(int k=0;k<nw;k++) free(w[k].d); return 1; }
    /* the bank, as one step */
    dp_step(p,"Ambient area"); dp_touch(p,b); dp_touch(p,-1); B=&m->b[b];
    { char key[160]; snprintf(key,sizeof key,"newfile:%s",file); dm_kv_set(&m->kv,key,"",0); }
    uint32_t nu=0; name_node(m,B,file,&nu);
    for(int k=0;k<nbed;k++){ uint32_t r=area_sample(m,B,t.bed,band,nu,&w[k],1); area_play(m,B,t.bedP,id[k],r); }
    if(none){
        uint32_t mu[64]; for(int k=0;k<none;k++) mu[k]=area_sample(m,B,t.one,band,nu,&w[nbed+k],0);
        DmNode *x=dm_new_node(m,B,-1); uint32_t xu=x->uid; x->et=4; x->stride=16;
        DmRes *r=dm_new_res(m,B,-1); memcpy(r->rec,t.rnd->rec,DM_S2);
        /* +0x54 names a file on some retail Randoms and is -1 on most; the template's would point into another bank's §3 */
        wr32(r->rec,0,ct_res_id(B,band)); wr32(r->rec,0x14,0); wr32(r->rec,(size_t)cnt_off(B,4),0); wr32(r->rec,0x54,0xFFFFFFFFu);
        r->node=xu; r->snode=0; r->inl=0; r->body.n=0; r->sub=r->ord=0xFFFFFFFFu;
        uint32_t wt=65536u/(uint32_t)none;
        for(int k=0;k<none;k++){ uint8_t el[64]={0}; dm_elem_insert(B,r,k,el,mu[k]); dm_elem_set_value(B,r,k, k+1<none? wt : 65536u-wt*(uint32_t)(none-1)); }
        area_play(m,B,t.rndP,id[4],r->uid);
    }
    for(int k=0;k<nw;k++) free(w[k].d);
    dp_commit(p);
    if(msg && cap) snprintf(msg,(size_t)cap,"Area %s: %d Ambiance Sound%s and %d Random FX Sound%s in %s, named in %s.uax",
                            area,nbed,nbed==1? "" : "s",none,none==1? "" : "s",file,pkg);
    return 0;
}

/* retail's EMusic, the same 38 events in every campaign SCX_Mus_<map>: a looping Theme of Ogg segments per state, endings for
 * Stress / StressHigh / Fight, and a type-3 Stop per transition and ending; every record copies a retail one */
typedef struct { const DmBank *B; const DmRes *loop, *end, *part; const DmEvent *play, *trans, *stop; } MusTpl;
static int mus_ogg_part(const DmBank *B, const DmRes *th){
    uint32_t mu[64]; int n=dm_members(B,th,mu,NULL,64); if(n<1 || n>64) return 0;
    int i=dm_res_index(B,mu[0]); return i>=0 && rd32(B->rs[i].rec,4)==1 && !B->rs[i].inl && rd32(B->rs[i].rec,0x50)==4;
}
static int mus_templates(const DmModel *D, MusTpl *t){
    for(int b=0;b<D->nb;b++){ const DmBank *B=&D->b[b]; if(B->type==1) continue;
        memset(t,0,sizeof *t); t->B=B;
        for(int i=0;i<B->nev;i++){ const DmEvent *e=&B->ev[i]; const uint32_t et=rd32(e->rec,4);
            if(et==3 && !t->stop) t->stop=e;
            if(et!=1 || e->a.kind!=DM_REF_RES) continue;
            int ri=dm_res_index(B,e->a.uid); if(ri<0) continue;
            const DmRes *r=&B->rs[ri]; if(rd32(r->rec,4)!=5 || !mus_ogg_part(B,r)) continue;
            const int parts=(int)rd32(r->rec,0x28), once=(int)rd32(r->rec,0x1C);
            if(parts>1 && !once){ if(!t->loop){ uint32_t mu[1]; dm_members(B,r,mu,NULL,1); t->loop=r; t->part=&B->rs[dm_res_index(B,mu[0])]; }
                if(!rd32(e->rec,0x14) && !t->play) t->play=e;
                if(rd32(e->rec,0x14) && !t->trans) t->trans=e; }
            if(parts==1 && once && !t->end) t->end=r; }
        if(t->loop && t->end && t->play && t->trans && t->stop) return 0; }
    return 1;
}
typedef struct { uint8_t *d; long n; uint32_t fr, nom; int ch, rate; } MusOgg;
/* a WAV made Ogg by the oggenc.exe (vorbis-tools) shipped in System\ */
static int mus_oggenc(const char *dir, const char *wav, const char *opts, char *out){
#ifdef _WIN32
    char exe[1600]; snprintf(exe,sizeof exe,"%s\\..\\..\\System\\oggenc.exe",dir);
    if(GetFileAttributesA(exe)==INVALID_FILE_ATTRIBUTES) return op_fail("%s is a WAV: System\\oggenc.exe makes it Ogg, and it is not there",wav);
    char tdir[MAX_PATH]; if(!GetTempPathA(sizeof tdir,tdir) || !GetTempFileNameA(tdir,"rdm",0,out)) return op_fail("no temporary file for %s",wav);
    char cmd[4000]; snprintf(cmd,sizeof cmd,"\"%s\" -Q %s -o \"%s\" \"%s\"",exe,opts,out,wav);
    STARTUPINFOA si; PROCESS_INFORMATION pi; memset(&si,0,sizeof si); si.cb=sizeof si;
    if(!CreateProcessA(NULL,cmd,NULL,NULL,FALSE,CREATE_NO_WINDOW,NULL,NULL,&si,&pi)){ DeleteFileA(out); return op_fail("cannot run %s",exe); }
    WaitForSingleObject(pi.hProcess,INFINITE);
    DWORD code=1; GetExitCodeProcess(pi.hProcess,&code); CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    if(code){ DeleteFileA(out); return op_fail("oggenc could not encode %s",wav); }
    return 0;
#else
    (void)dir; (void)opts; (void)out; return op_fail("%s is a WAV: give a finished .ogg",wav);
#endif
}
static int mus_read(const char *dir, const char *path, const char *opts, MusOgg *o){
    size_t L=strlen(path); char tmp[MAX_PATH+1]="";
    if(L>4 && !strcasecmp(path+L-4,".wav")){ if(mus_oggenc(dir,path,opts,tmp)) return 1; }
    o->d=read_file_all(tmp[0]? tmp : path,&o->n);
#ifdef _WIN32
    if(tmp[0]) DeleteFileA(tmp);
#endif
    if(!o->d) return op_fail("cannot read %s",path);
    if(ogg_info(o->d,o->n,&o->ch,&o->rate,&o->fr,&o->nom)) return op_fail("%s is not an Ogg Vorbis stream reDARE can read",path);
    return 0;
}
static uint32_t mus_sample(DmModel *m, DmBank *B, const DmRes *tpl, uint32_t band, uint32_t nu, const MusOgg *o){
    DmRes *r=dm_new_res(m,B,-1); memcpy(r->rec,tpl->rec,DM_S2);
    wr32(r->rec,0,ct_res_id(B,band)); wr32(r->rec,0x08,(uint32_t)o->n); wr32(r->rec,0x10,0); wr32(r->rec,0x28,0);
    wr32(r->rec,0x30,o->fr); wr32(r->rec,0x34,(uint32_t)o->n); wr32(r->rec,0x38,0); wr32(r->rec,0x3C,0);
    wr32(r->rec,0x40,o->nom/8); wr32(r->rec,0x44,(uint32_t)o->rate); wr32(r->rec,0x48,16); wr32(r->rec,0x4C,(uint32_t)o->ch); wr32(r->rec,0x50,4);
    r->inl=0; r->node=0; r->snode=nu; r->sub=r->ord=0xFFFFFFFFu; r->padn=0;
    uint32_t uid=r->uid, blob=dm_blob_add(m,o->d,(uint32_t)o->n);
    r=&B->rs[dm_res_index(B,uid)]; r->body.blob=blob; r->body.off=0; r->body.n=(uint32_t)o->n;
    return uid;
}
/* a Theme over parts (Sample uids), each lasting its Sample; +0x20 the whole length, +0x54 the file it streams from */
static uint32_t mus_theme(DmModel *m, DmBank *B, const DmRes *tpl, uint32_t band, uint32_t nu, const uint32_t *part, const MusOgg *o, int n){
    DmNode *x=dm_new_node(m,B,-1); uint32_t xu=x->uid; x->et=5; x->stride=20;
    DmRes *r=dm_new_res(m,B,-1); memcpy(r->rec,tpl->rec,DM_S2);
    wr32(r->rec,0,ct_res_id(B,band)); wr32(r->rec,0x14,0); wr32(r->rec,(size_t)cnt_off(B,5),0);
    r->node=xu; r->snode=nu; r->inl=0; r->body.n=0; r->sub=r->ord=0xFFFFFFFFu;
    uint64_t tot=0;
    for(int k=0;k<n;k++){ uint8_t el[64]={0}; uint32_t d=(uint32_t)(((uint64_t)o[k].fr<<16)/(uint64_t)o[k].rate); tot+=d;
        dm_elem_insert(B,r,k,el,part[k]); dm_elem_set_value(B,r,k,d); }
    wr32(r->rec,0x20,(uint32_t)tot);
    return r->uid;
}
static void mus_event(DmModel *m, DmBank *B, const DmEvent *tpl, uint32_t id, uint32_t res){
    DmEvent *e=dm_new_event(m,B,-1); memcpy(e->rec,tpl->rec,DM_EVMAX); wr32(e->rec,0,id);
    if(res){ e->a.kind=DM_REF_RES; e->a.uid=res; e->a.raw=0; }
    else { e->a.kind=DM_REF_RAW; e->a.raw=rd32(e->rec,8); }   /* type 3: its +0x08 / +0x0C are a fade, not refs */
    e->b.kind=DM_REF_RAW; e->b.raw=rd32(e->rec,12);
}
int op_ct_add_music(DareProj *p, int b, const char *const *const seg[4], const int nseg[4], const char *const end[4], char *msg, int cap){
    static const char *const FULL[4]={ "Explo","Stress","StressHigh","Fight" }, *const SHORT[4]={ "Exp","Str","StrH","Fig" },
                      *const EOPEND[4]={ "","Stress","StressH","Fight" };
    static const int TR[10][2]={ {0,3},{0,1},{0,2},{3,0},{3,2},{2,3},{2,1},{1,0},{1,3},{1,2} };   /* retail's ten transitions */
    op_clear_error(); if(msg && cap) msg[0]=0;
    DmBank *B; if(op_bank_any(p,b,&B)) return 1;
    DmModel *m=dp_model(p);
    if(m->dialect!=DM_SCCT || m->lm) return op_fail("music goes into a Chaos Theory MAPS.SM0");
    if(nseg[0]<1) return op_fail("the music needs Explo segments, the state it starts in");
    for(int s=0;s<4;s++){ if(nseg[s]<0 || nseg[s]>64) return op_fail("a Theme holds at most 64 segments");
        if(s && end[s] && !nseg[s]) return op_fail("%s has an ending but no segments",FULL[s]); }
    const char *t=B->name;
    char file[64], pkg[96]; snprintf(file,sizeof file,"Mus_%s.SS0",t); snprintf(pkg,sizeof pkg,"SCX_Mus_%s",t);
    if(strlen(file)>35) return op_fail("%s is longer than the 35 characters a file name holds",file);
    /* the names and what each plays: Theme s (0..3), ending s (4..7, as 4+s), or nothing (a type-3 Stop) */
    char nm[48][96]; int kind[48], tgt[48], nn=0;
    for(int s=0;s<4;s++){ if(!nseg[s]) continue;
        snprintf(nm[nn],96,"Play_%s_Str%s",t,FULL[s]); kind[nn]=1; tgt[nn++]=s;
        snprintf(nm[nn],96,"Play_%s_Eop%s",t,FULL[s]); kind[nn]=1; tgt[nn++]=s; }
    for(int k=0;k<10;k++){ const int a=TR[k][0], z=TR[k][1]; if(!nseg[a] || !nseg[z]) continue;
        snprintf(nm[nn],96,"Play_%s_Sng%sTo%s",t,SHORT[a],SHORT[z]); kind[nn]=2; tgt[nn++]=z;
        snprintf(nm[nn],96,"Stop_%s_Sng%sTo%s",t,SHORT[a],SHORT[z]); kind[nn]=3; tgt[nn++]=-1; }
    snprintf(nm[nn],96,"Stop_%s_SngEndExplo",t); kind[nn]=3; tgt[nn++]=-1;
    for(int s=1;s<4;s++){ if(!end[s]) continue;
        snprintf(nm[nn],96,"Play_%s_SngEnd%s",t,FULL[s]); kind[nn]=1; tgt[nn++]=4+s;
        snprintf(nm[nn],96,"Play_%s_EopEnd%s",t,EOPEND[s]); kind[nn]=1; tgt[nn++]=4+s;
        snprintf(nm[nn],96,"Stop_%s_SngEnd%s",t,FULL[s]); kind[nn]=3; tgt[nn++]=-1; }
    char dir[1400]; snprintf(dir,sizeof dir,"%s",dp_uax_dir(p)? dp_uax_dir(p) : "");
    if(!dir[0]) return op_fail("the project has no Sounds folder");
    { long en=0; int own=0; uint8_t *e=dp_file(p,file,&en,&own); if(e && own) free(e); if(e) return op_fail("%s already exists",file); }
    char src[1500]; snprintf(src,sizeof src,"%s/MAPS.SM0",dir);
    DmModel *D=op_donor(src); if(!D) return 1;
    MusTpl T; if(mus_templates(D,&T)) return op_fail("%s has no map music to take the records from",src);
    /* every segment read before anything is written */
    MusOgg og[4][64], oe[4]; memset(og,0,sizeof og); memset(oe,0,sizeof oe); int rc=0;
    for(int s=0;s<4 && !rc;s++){ for(int k=0;k<nseg[s] && !rc;k++) rc=mus_read(dir,seg[s][k],"-b 128",&og[s][k]);
        if(!rc && s && end[s]) rc=mus_read(dir,end[s],"-b 128",&oe[s]); }
    char up[1600]; snprintf(up,sizeof up,"%s/%s.uax",dir,pkg);
    DareUaxPkg *u= rc? NULL : dare_uaxpkg_open(up);
    uint32_t band=0, id[48]={0}; int first=-1;
    if(u){ for(int k=0;k<nn && !rc;k++) if(dare_uaxpkg_find(u,nm[k])>=0) rc=op_fail("%s.uax already names %s",pkg,nm[k]);
        uint32_t x=0; if(!rc && dare_uaxpkg_count(u)>0) dare_uaxpkg_get(u,0,NULL,0,&x,NULL,0); band=x>>16;
        if(!rc && !band) rc=op_fail("%s.uax names no id to take its band from",pkg); dare_uaxpkg_close(u); }
    if(!rc && !band){ first=0; rc=op_new_package(p,pkg,nm[0],&id[0]); band=id[0]>>16; }
    for(int k=0;k<nn && !rc;k++){ if(k==first) continue; rc=op_ct_mint_event(p,band,B->name,nm[k],&id[k],NULL,0); }
    if(rc){ for(int s=0;s<4;s++){ for(int k=0;k<64;k++) free(og[s][k].d); free(oe[s].d); } return 1; }
    /* the bank, as one step */
    dp_step(p,"Music"); dp_touch(p,b); dp_touch(p,-1); B=&m->b[b];
    { char key[160]; snprintf(key,sizeof key,"newfile:%s",file); dm_kv_set(&m->kv,key,"",0); }
    uint32_t nu=0; name_node(m,B,file,&nu);
    uint32_t th[8]={0};
    for(int s=0;s<4;s++){ if(!nseg[s]) continue;
        uint32_t part[64]; for(int k=0;k<nseg[s];k++) part[k]=mus_sample(m,B,T.part,band,nu,&og[s][k]);
        th[s]=mus_theme(m,B,T.loop,band,nu,part,og[s],nseg[s]);
        if(s && end[s]){ uint32_t pe=mus_sample(m,B,T.part,band,nu,&oe[s]); th[4+s]=mus_theme(m,B,T.end,band,nu,&pe,&oe[s],1); } }
    for(int k=0;k<nn;k++) mus_event(m,B, kind[k]==3? T.stop : kind[k]==2? T.trans : T.play, id[k], tgt[k]>=0? th[tgt[k]] : 0);
    int segs=0; for(int s=0;s<4;s++){ segs+=nseg[s]; for(int k=0;k<64;k++) free(og[s][k].d); free(oe[s].d); }
    dp_commit(p);
    if(msg && cap) snprintf(msg,(size_t)cap,"Music: %d segments in %s, %d events named in %s.uax",segs,file,nn,pkg);
    return 0;
}

/* retail's lines: mono Ogg, 24 kHz at 64 kbps, end to end in int\SCX_Voice_<map>.LS0, lipsync \SCX_Voice_<map>\<line>.bin;
 * a custom map's int\ files serve every language (EnhancedSCCT falls back to int) */
static int voice_template(const DmModel *D, const DmBank **tb, const DmRes **tr, const DmEvent **te){
    for(int b=0;b<D->nb;b++){ const DmBank *B=&D->b[b];
        for(int i=0;i<B->nev;i++){ const DmEvent *e=&B->ev[i];
            if(rd32(e->rec,4)!=1 || e->a.kind!=DM_REF_RES) continue;
            int ri=dm_res_index(B,e->a.uid); if(ri<0) continue;
            const DmRes *r=&B->rs[ri];
            if(rd32(r->rec,4)==1 && !r->inl && r->snode && rd32(r->rec,0x50)==4 && rd32(r->rec,0x4C)==1 && rd32(r->rec,0x44)==24000 && !rd32(r->rec,0x28)){
                *tb=B; *tr=r; *te=e; return 0; } } }
    return 1;
}
int op_ct_add_voice(DareProj *p, int b, const char *const *files, int n, int rate, int kbps, int32_t level, char *msg, int cap){
    enum { VO_MAX=256 };
    op_clear_error(); if(msg && cap) msg[0]=0;
    DmBank *B; if(op_bank_any(p,b,&B)) return 1;
    DmModel *m=dp_model(p);
    if(m->dialect!=DM_SCCT || !m->lm) return op_fail("dialogue lines go into a Chaos Theory MAPS.LM0");
    if(n<1 || n>VO_MAX) return op_fail("give 1 to %d lines",VO_MAX);
    if(rate<8000 || rate>48000) return op_fail("a sample rate is 8000..48000 Hz");
    if(kbps<32 || kbps>320) return op_fail("a bitrate is 32..320 kbps");
    char file[64], pkg[96]; snprintf(file,sizeof file,"SCX_Voice_%s.LS0",B->name); snprintf(pkg,sizeof pkg,"SCX_Voice_%s",B->name);
    if(strlen(file)>35) return op_fail("%s is longer than the 35 characters a file name holds",file);
    static char nm[VO_MAX][96];
    for(int k=0;k<n;k++){
        const char *s=strrchr(files[k],'\\'), *s2=strrchr(files[k],'/'); if(s2>s) s=s2; s= s? s+1 : files[k];
        const char *dot=strrchr(s,'.'); int L= dot? (int)(dot-s) : (int)strlen(s);
        if(L<1 || L>58) return op_fail("%s: a line's name is its file name, 1 to 58 characters",files[k]);
        for(int j=0;j<L;j++){ char c=s[j]; if(!((c>='0'&&c<='9')||(c>='A'&&c<='Z')||(c>='a'&&c<='z')||c=='_')) return op_fail("%s: a line's file name is letters, digits and _",files[k]); }
        snprintf(nm[k],sizeof nm[k],"Play_%.*s",L,s);
        for(int j=0;j<k;j++) if(!strcasecmp(nm[j],nm[k])) return op_fail("two lines are named %s",nm[k]+5);
    }
    char dir[1400]; snprintf(dir,sizeof dir,"%s",dp_uax_dir(p)? dp_uax_dir(p) : "");
    if(!dir[0]) return op_fail("the project has no Sounds folder");
    char src[1500]; snprintf(src,sizeof src,"%s/int/MAPS.LM0",dir);
    DmModel *D=op_donor(src); if(!D) return 1;
    const DmBank *TB; const DmRes *TR; const DmEvent *TE;
    if(voice_template(D,&TB,&TR,&TE)) return op_fail("%s has no voice line to take the records from",src);
    /* every line read before anything is written */
    static MusOgg og[VO_MAX]; memset(og,0,sizeof og); int rc=0;
    char opts[96]; snprintf(opts,sizeof opts,"-b %d --resample %d --downmix",kbps,rate);
    for(int k=0;k<n && !rc;k++){ rc=mus_read(dir,files[k],opts,&og[k]);
        if(!rc && og[k].ch!=1) rc=op_fail("%s is stereo: a voice line plays from its speaker, so it is mono",files[k]); }
    char up[1600]; snprintf(up,sizeof up,"%s/%s.uax",dir,pkg);
    DareUaxPkg *u= rc? NULL : dare_uaxpkg_open(up);
    uint32_t band=0, id[VO_MAX]={0}; int first=-1;
    if(u){ for(int k=0;k<n && !rc;k++) if(dare_uaxpkg_find(u,nm[k])>=0) rc=op_fail("%s.uax already names %s",pkg,nm[k]);
        uint32_t x=0; if(!rc && dare_uaxpkg_count(u)>0) dare_uaxpkg_get(u,0,NULL,0,&x,NULL,0); band=x>>16;
        if(!rc && !band) rc=op_fail("%s.uax names no id to take its band from",pkg); dare_uaxpkg_close(u); }
    if(!rc && !band){ first=0; rc=op_new_package(p,pkg,nm[0],&id[0]); band=id[0]>>16; }
    for(int k=0;k<n && !rc;k++){ if(k==first) continue; rc=op_ct_mint_event(p,band,B->name,nm[k],&id[k],NULL,0); }
    if(rc){ for(int k=0;k<n;k++) free(og[k].d); return 1; }
    /* a file found nowhere is the project's own: the export writes it from the lines' audio alone */
    char key[160]; snprintf(key,sizeof key,"newfile:%s",file);
    uint32_t kn=0; int fresh=0;
    if(!dm_kv_get(&m->kv,key,&kn)){ long en=0; int own=0; uint8_t *e=dp_file(p,file,&en,&own); fresh= !e; if(e && own) free(e); }
    /* the bank, as one step */
    dp_step(p,"Dialogue lines"); dp_touch(p,b); dp_touch(p,-1); B=&m->b[b];
    if(fresh) dm_kv_set(&m->kv,key,"",0);
    uint32_t nu=0; name_node(m,B,file,&nu);
    for(int k=0;k<n;k++){ uint32_t r=mus_sample(m,B,TR,band,nu,&og[k]);
        wr32(B->rs[dm_res_index(B,r)].rec,0x14,(uint32_t)level);
        mus_event(m,B,TE,id[k],r); free(og[k].d); }
    dp_commit(p);
    /* lipsync wherever Data\Lipsync\int\<pkg>\<line>.bin already exists; reDARE makes none */
    char lsd[1500]; snprintf(lsd,sizeof lsd,"%s/../Lipsync/int",dir);
    DareLipScan ls; memset(&ls,0,sizeof ls); if(op_lipsync_scan(up,lsd,&ls)) op_clear_error();
    if(msg && cap) snprintf(msg,(size_t)cap,"%d line%s in %s, named in %s.uax; lipsync bound for %d",
                            n,n==1? "" : "s",file,pkg,ls.bound+ls.kept);
    return 0;
}
