/* Edits that take from a donor container: audits, imports and replacements, and the
 * per-level surface set. An import copies the donor's objects in at once. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dare.h"
#include "ops_int.h"
#include "assets_snow.h"

static struct { char path[1600]; DmModel *m; } g_don[4];
DmModel* op_donor(const char *path){
    op_clear_error();
    if(!path || !*path){ op_fail("no source container"); return NULL; }
    for(int i=0;i<4;i++) if(g_don[i].m && !strcmp(g_don[i].path,path)) return g_don[i].m;
    DmModel *m=dm_load(path);
    if(m->err[0]){ op_fail("%s: %s",path,m->err); dm_free(m); return NULL; }
    dm_free(g_don[3].m); memmove(&g_don[1],&g_don[0],sizeof g_don[0]*3);
    snprintf(g_don[0].path,sizeof g_don[0].path,"%s",path); g_don[0].m=m;
    return m;
}
/* a donor gives to a project of its own game only: the record layouts differ between them */
int op_donor_fit(DareProj *p, const DmModel *d){
    DmModel *m=dp_model(p);
    if(!m || !d) return op_fail("no source container");
    if(d->dialect!=m->dialect) return op_fail("a %s container cannot be imported into a %s project",dm_game_name(d),dm_game_name(m));
    if(d->lm!=m->lm) return 0;
    return 0;
}
int op_donor_bank(const DmModel *d, const char *name){
    if(!d || !name) return -1;
    for(int i=0;i<d->nb;i++) if(!strcasecmp(d->b[i].name,name)) return i;
    return -1;
}

static const char* kind_name_ct(uint32_t et){
    switch(et){ case 1: return "sample"; case 2: return "sequence"; case 3: return "switch"; case 4: return "random";
                case 5: return "theme"; case 6: return "multitrack"; case 7: return "multilayer"; case 8: return "silence"; }
    return "resource";
}
static const char* kind_name(uint32_t et){
    switch(et){ case 1: return "sample"; case 4: return "sequence"; case 8: return "switch"; case 10: return "random";
                case 12: return "theme"; case 13: return "multitrack"; case 14: return "multilayer"; case 15: return "silence"; }
    return "resource";
}
/* every Play, Stop and StopGo of a donor bank whose id this bank lacks, in donor order; volume cues are
 * the map's own */
int op_audit(DareProj *p, int b, const DmModel *donor, int db, DareAuditItem2 *out, int cap, int *out_total){
    if(out_total) *out_total=0;
    DmBank *B; if(op_bank_any(p,b,&B) || op_donor_fit(p,donor)) return -1;
    if(!donor || db<0 || db>=donor->nb){ op_fail("no source map"); return -1; }
    const int ctk= donor->dialect!=DM_SC1;
    const DmBank *S=&donor->b[db];
    int n=0, total=0;
    for(int i=0;i<S->nev;i++){
        const DmEvent *e=&S->ev[i]; uint32_t t=rd32(e->rec,4), id=rd32(e->rec,0);
        if(t!=1 && t!=2 && t!=4) continue;
        total++;
        if(op_ev_by_id(B,id)>=0) continue;
        if(n<cap){ DareAuditItem2 *a=&out[n]; memset(a,0,sizeof *a); a->id=id; a->count=(int)t;
            const char *nm=dp_event_name_hint(p,id,S->name); const char *dot= nm? strchr(nm,'.') : NULL;
            if(dot){ snprintf(a->package,sizeof a->package,"%.*s",(int)(dot-nm),nm); snprintf(a->event,sizeof a->event,"%s",dot+1); }
            if(t!=1 && e->a.kind==DM_REF_EV){ int k=dm_ev_index(S,e->a.uid); if(k>=0) a->target=rd32(S->ev[k].rec,0); }
            if(t==1 && e->a.kind==DM_REF_RES){ int k=dm_res_index(S,e->a.uid); if(k>=0) snprintf(a->kind,sizeof a->kind,"%s",ctk? kind_name_ct(rd32(S->rs[k].rec,4)) : kind_name(rd32(S->rs[k].rec,4))); } }
        n++;
    }
    if(out_total) *out_total=total;
    return n<cap? n : cap;
}

static int u32in(const uint32_t *v, int n, uint32_t x){ for(int i=0;i<n;i++) if(v[i]==x) return 1; return 0; }

/* a donor resource keeps its id unless the target held it before the import (donor records may share an id, and
 * keep sharing it); else it is minted in its package, or moved with its low word when bound to another */
static int held(const DmBank *T, int nrs0, uint32_t id, const uint32_t *taken, int ntaken){
    for(int i=0;i<nrs0;i++) if(rd32(T->rs[i].rec,0)==id) return 1;
    return u32in(taken,ntaken,id);
}
static uint32_t graft_id(const DmBank *T, int nrs0, uint32_t did, uint32_t *taken, int *ntaken, uint32_t from_pkg, uint32_t to_pkg){
    uint32_t id=did;
    if(from_pkg!=to_pkg && (did>>16)==from_pkg){ uint32_t moved=(to_pkg<<16)|(did&0xFFFFu); if(!held(T,nrs0,moved,taken,*ntaken)) id=moved; }
    if(held(T,nrs0,id,taken,*ntaken)){
        uint32_t pk=id&0xFFFF0000u;
        for(uint32_t n=0x8000;n<0xFFFF;n++){ id=pk|n; if(!held(T,nrs0,id,taken,*ntaken) && op_res_by_id(T,id)<0) break; }
        taken[(*ntaken)++]=id;
    }
    return id;
}

int op_graft_in(DareProj *p, int b, DmModel *D, int db, const uint32_t *ids, int nids,
                const uint32_t *from, const uint32_t *to, int nren, int *out_res){
    if(out_res) *out_res=0;
    DmBank *T; if(op_bank_any(p,b,&T) || op_donor_fit(p,D)) return 1;
    if(!D || db<0 || db>=D->nb) return op_fail("no source map");
    const DmBank *S=&D->b[db];
    DmModel *m=dp_model(p);
    const int ctg= m->dialect!=DM_SC1;
    /* the events: requested ones the target lacks, and the Plays a requested Stop acts on */
    uint8_t *take=(uint8_t*)calloc((size_t)S->nev+1,1); int have=0, missing=0;
    for(int i=0;i<nids;i++){
        int k=op_ev_by_id(S,ids[i]); if(k<0){ missing++; continue; }
        uint32_t tid=ids[i]; for(int r=0;r<nren;r++) if(from[r]==ids[i]) tid=to[r];
        if(op_ev_by_id(T,tid)>=0){ have++; continue; }
        take[k]=1;
    }
    for(int k=0;k<S->nev;k++){ if(!take[k]) continue; const DmEvent *e=&S->ev[k]; uint32_t t=rd32(e->rec,4);
        if(t!=2 && t!=4) continue;
        const DmRef *rf[2]={&e->a,&e->b};
        for(int w=0;w<(t==4?2:1);w++) if(rf[w]->kind==DM_REF_EV){ int j=dm_ev_index(S,rf[w]->uid);
            if(j>=0 && op_ev_by_id(T,rd32(S->ev[j].rec,0))<0) take[j]=1; } }
    int nev=0; for(int k=0;k<S->nev;k++) nev+=take[k];
    if(!nev){ free(take);
        return have? op_fail("this sound map already has %s of those events",have==nids? "all" : "the rest") : op_fail("the source map holds none of those events (%d asked for)",missing); }
    /* what they reach */
    uint8_t *rres=(uint8_t*)calloc((size_t)S->nrs+1,1);
    for(int k=0;k<S->nev;k++) if(take[k] && S->ev[k].a.kind==DM_REF_RES) op_closure(S,dm_res_index(S,S->ev[k].a.uid),rres);
    /* the nodes they own, and any node a MultiLayer's tables point into */
    uint8_t *rnd=(uint8_t*)calloc((size_t)S->nnd+1,1);
    for(int i=0;i<S->nrs;i++) if(rres[i] && S->rs[i].node){ int k=dm_node_index(S,S->rs[i].node); if(k>=0) rnd[k]=1; }
    /* CT / DA: an external Sample's file name is a node of its own */
    for(int i=0;i<S->nrs;i++) if(rres[i] && S->rs[i].snode){ int k=dm_node_index(S,S->rs[i].snode); if(k>=0) rnd[k]=1; }
    /* a fix-bank resource the closure names must be in this project's fix bank too */
    if(ctg){ int miss=0;
        for(int k=0;k<S->nev;k++) if(take[k] && S->ev[k].a.kind==DM_REF_FIXRES && !op_fix_res_map(D,m,S->ev[k].a.uid)) miss++;
        for(int k=0;k<S->nnd;k++) if(rnd[k]) for(int w=0;w<S->nd[k].nw;w++) if(S->nd[k].w[w].kind==DM_W_FIXRES && !op_fix_res_map(D,m,S->nd[k].w[w].v)) miss++;
        if(miss){ free(take); free(rres); free(rnd); return op_fail("%d of what those events play is in the source container's Map Fix and not in this project's",miss); } }
    for(int more=1;more;){ more=0;
        for(int k=0;k<S->nnd;k++) if(rnd[k]) for(int w=0;w<S->nd[k].nw;w++) if(S->nd[k].w[w].kind==DM_W_PTR){ int j=dm_node_index(S,S->nd[k].w[w].v); if(j>=0 && !rnd[j]){ rnd[j]=1; more=1; } } }
    uint32_t from_pkg=0xFFFFFFFFu, to_pkg=0xFFFFFFFFu;
    if(nren>0){ from_pkg=from[0]>>16; to_pkg=to[0]>>16; }
    dp_touch(p,b); T=&m->b[b];
    OpMap *map=(OpMap*)malloc(sizeof(OpMap)*(size_t)(S->nev+S->nrs+S->nnd+1)); int nm=0;
    uint32_t *taken=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(S->nrs+1)); int ntaken=0;
    /* the bodies, in one blob */
    uint64_t tot=0; for(int i=0;i<S->nrs;i++) if(rres[i] && S->rs[i].inl) tot+=S->rs[i].body.n;
    uint32_t blob=0, at=0;
    if(tot){ uint8_t *all=(uint8_t*)malloc((size_t)tot); for(int i=0;i<S->nrs;i++) if(rres[i] && S->rs[i].inl){ const uint8_t *bd=dm_body(D,&S->rs[i].body); if(bd) memcpy(all+at,bd,S->rs[i].body.n); else memset(all+at,0,S->rs[i].body.n); at+=S->rs[i].body.n; }
        blob=dm_blob_add(m,all,(uint32_t)tot); free(all); at=0; T=&m->b[b]; }
    for(int k=0;k<S->nnd;k++){ if(!rnd[k]) continue;
        DmNode *x=dm_new_node(m,T,-1); uint32_t nu=x->uid; *x=S->nd[k]; x->uid=nu;
        x->bytes=(uint8_t*)malloc(x->n?x->n:1); memcpy(x->bytes,S->nd[k].bytes,x->n);
        x->w=(DmWord*)malloc(sizeof(DmWord)*(size_t)(x->nw+1)); memcpy(x->w,S->nd[k].w,sizeof(DmWord)*(size_t)x->nw); x->wcap=x->nw+1;
        map[nm].from=S->nd[k].uid; map[nm].to=nu; nm++; }
    int nres=0, nrs0=T->nrs;
    for(int i=0;i<S->nrs;i++){ if(!rres[i]) continue;
        DmRes *r=dm_new_res(m,T,-1); uint32_t nu=r->uid; *r=S->rs[i]; r->uid=nu;
        wr32(r->rec,0,graft_id(T,nrs0,rd32(S->rs[i].rec,0),taken,&ntaken,from_pkg,to_pkg));
        if(r->inl){ r->body.blob=blob; r->body.off=at; at+=r->body.n; }
        if(r->node) r->node=op_map_get(map,nm,r->node);
        if(r->snode) r->snode=op_map_get(map,nm,r->snode);
        if(ctg){ r->sub=r->ord=0xFFFFFFFFu; }   /* the writer places an imported body after this bank's own */
        map[nm].from=S->rs[i].uid; map[nm].to=nu; nm++; nres++; }
    for(int k=0;k<S->nev;k++){ if(!take[k]) continue;
        DmEvent *e=dm_new_event(m,T,-1); uint32_t nu=e->uid; *e=S->ev[k]; e->uid=nu;
        uint32_t id=rd32(e->rec,0); for(int r=0;r<nren;r++) if(from[r]==id) id=to[r];
        wr32(e->rec,0,id);
        map[nm].from=S->ev[k].uid; map[nm].to=nu; nm++; }
    /* references, now that every copy has its uid */
    for(int i=0;i<T->nnd;i++){ DmNode *x=&T->nd[i]; int mine=0; for(int j=0;j<nm;j++) if(map[j].to==x->uid){ mine=1; break; }
        if(!mine) continue;
        for(int w=0;w<x->nw;w++){
            if(x->w[w].kind==DM_W_FIXRES){ x->w[w].v=op_fix_res_map(D,m,x->w[w].v); continue; }
            uint32_t t2=op_map_get(map,nm,x->w[w].v); if(t2) x->w[w].v=t2; } }
    int fx=dm_fix_bank(m), dfx=dm_fix_bank(D);
    for(int i=0;i<T->nev;i++){ DmEvent *e=&T->ev[i]; int mine=0; for(int j=0;j<nm;j++) if(map[j].to==e->uid){ mine=1; break; } if(!mine) continue;
        DmRef *rf[2]={&e->a,&e->b};
        for(int w=0;w<2;w++){ DmRef *r=rf[w];
            if(r->kind==DM_REF_RES){ r->uid=op_map_get(map,nm,r->uid); if(!r->uid){ r->kind=DM_REF_RAW; } }
            else if(r->kind==DM_REF_FIXRES){ r->uid=op_fix_res_map(D,m,r->uid); if(!r->uid) r->kind=DM_REF_RAW; }
            else if(r->kind==DM_REF_EV){
                uint32_t t2=op_map_get(map,nm,r->uid);
                if(t2) r->uid=t2;
                else { int j=dm_ev_index(S,r->uid); int ti= j>=0? op_ev_by_id(T,rd32(S->ev[j].rec,0)) : -1;
                    if(ti>=0) r->uid=T->ev[ti].uid; else { r->kind=DM_REF_RAW; r->uid=0; } } }
            else if(r->kind==DM_REF_FIXEV){
                int j= dfx>=0? dm_ev_index(&D->b[dfx],r->uid) : -1; uint32_t tid= j>=0? rd32(D->b[dfx].ev[j].rec,0) : 0;
                if(T->type==1){ int ti= tid? op_ev_by_id(T,tid) : -1; if(ti>=0){ r->kind=DM_REF_EV; r->uid=T->ev[ti].uid; } else { r->kind=DM_REF_RAW; r->uid=0; } }
                else { int ti= (tid && fx>=0)? op_ev_by_id(&m->b[fx],tid) : -1; if(ti>=0) r->uid=m->b[fx].ev[ti].uid; else { r->kind=DM_REF_RAW; r->uid=0; } } }
        } }
    op_rebind_fixless(p,b);
    free(map); free(taken); free(take); free(rres); free(rnd);
    if(out_res) *out_res=nres;
    dare_log(DARE_LOG_INFO,"import: %s [%s] -> %s: %d event(s), %d resource(s)%s\n",S->name,D->b[db].name,T->name,nev,nres,have? " (some already here, not imported)" : "");
    return 0;
}
int op_graft(DareProj *p, int b, DmModel *donor, int db, const uint32_t *ids, int n, const uint32_t *from, const uint32_t *to, int nren, int *out_res){
    dp_step(p,"Import events");
    if(op_graft_in(p,b,donor,db,ids,n,from,to,nren,out_res)){ dp_cancel(p); return 1; }
    dp_commit(p); return 0;
}
/* the GUI's basket: events picked across several donor banks go in as one step, so one Undo takes
 * the whole commit back. A bind renames a lone pick to this map's own export and may mint its cues. */
int op_graft_basket(DareProj *p, int b, DmModel *donor, const int *banks, const uint32_t *ids, int n,
                    uint32_t bind_to, int cues, int *out_res, int *out_cues){
    if(out_res) *out_res=0; if(out_cues) *out_cues=0;
    if(op_donor_fit(p,donor)) return 1;
    if(dp_model(p)->dialect!=DM_SC1 && bind_to) return op_fail("binding an imported event to another id is SC1's (its cues are SC1's theme cues)");
    if(n<=0) return op_fail("nothing picked");
    if(bind_to && n!=1) return op_fail("only a single event can be bound to another id");
    uint32_t *grp=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)n); if(!grp) return op_fail("out of memory");
    dp_step(p,"Import events");
    for(int db=0;db<donor->nb;db++){
        int k=0; for(int i=0;i<n;i++) if(banks[i]==db) grp[k++]=ids[i];
        if(!k) continue;
        int nr=0;
        if(op_graft_in(p,b,donor,db,grp,k,bind_to? &ids[0]:NULL,bind_to? &bind_to:NULL,bind_to?1:0,&nr)){ free(grp); dp_cancel(p); return 1; }
        if(out_res) *out_res+=nr;
    }
    free(grp);
    if(bind_to && cues){
        /* cues are a nicety: their refusal (-1, op_error) leaves the import standing */
        int nc=op_add_theme_cues_in(p,b,bind_to,donor,banks[0],ids[0]);
        if(out_cues) *out_cues=nc;
    }
    dp_commit(p); return 0;
}

/* a streamed Sample is decoded into a PCM one: its stream file is the donor map's, not this one's */
static int16_t* donor_decode_external(const DmModel *D, const DmRes *r, const char *donor_path, long *frames, int *ch, int *rate);
static const char *g_donor_path;
static uint32_t import_rec(DareProj *p, int b, DmModel *D, const DmBank *S, int si, uint32_t pkg, OpMap *map, int *nm, int depth){
    uint32_t done=op_map_get(map,*nm,S->rs[si].uid); if(done) return done;
    if(depth>12){ op_fail("the source resource nests too deep"); return 0; }
    const DmRes *r=&S->rs[si]; uint32_t et=rd32(r->rec,4);
    DmModel *m=dp_model(p); DmBank *T=&m->b[b];
    uint32_t out=0;
    if(et==12 || et==13){ op_fail("a %s cannot be imported on its own -- import the event that plays it",et==12?"Theme":"MultiTrack"); return 0; }
    if(et==1 && op_is_external(r)){
        long fr; int ch, rate; int16_t *pcm=donor_decode_external(D,r,g_donor_path,&fr,&ch,&rate);
        if(!pcm){ op_fail("the source map's streamed sample could not be decoded"); return 0; }
        if(ch>1){ for(long f=0;f<fr;f++){ long acc=0; for(int c=0;c<ch;c++) acc+=pcm[f*ch+c]; pcm[f]=(int16_t)(acc/ch); } ch=1; }
        char tmp[1800]; snprintf(tmp,sizeof tmp,"%s.import.wav",dp_path(p));
        op_write_wav(tmp,pcm,fr,1,rate); free(pcm);
        char nick[48]; op_res_name(r,nick,sizeof nick); { char *d=strrchr(nick,'.'); if(d) *d=0; }
        int rc=op_add_sample_in(p,b,pkg,tmp,nick[0]? nick : "imported",&out); remove(tmp);
        if(rc) return 0;
    } else {
        dp_touch(p,b);
        uint32_t id=op_mint_res_id(p,b,pkg);
        DmRes *n=dm_new_res(m,T,-1); uint32_t nu=n->uid; *n=*r; n->uid=nu; n->node=0;
        wr32(n->rec,0,id);
        if(r->inl){ const uint8_t *bd=dm_body(D,&r->body); uint32_t bl=dm_blob_add(m,bd,r->body.n); T=&m->b[b]; n=&T->rs[dm_res_index(T,nu)]; n->body.blob=bl; n->body.off=0; }
        out=nu;
        if(r->node){
            int k=dm_node_index(S,r->node); const DmNode *sx=&S->nd[k];
            DmNode *x=dm_new_node(m,T,-1); uint32_t xu=x->uid; *x=*sx; x->uid=xu;
            x->bytes=(uint8_t*)malloc(x->n?x->n:1); memcpy(x->bytes,sx->bytes,x->n);
            x->w=(DmWord*)malloc(sizeof(DmWord)*(size_t)(x->nw+1)); memcpy(x->w,sx->w,sizeof(DmWord)*(size_t)x->nw); x->wcap=x->nw+1;
            T->rs[dm_res_index(T,nu)].node=xu;
            map[*nm].from=r->uid; map[*nm].to=nu; (*nm)++;
            for(int w=0;w<x->nw;w++){
                DmNode *xx=&m->b[b].nd[dm_node_index(&m->b[b],xu)];
                if(xx->w[w].kind==DM_W_PTR){ if(xx->w[w].v==sx->uid) xx->w[w].v=xu; else { op_fail("this resource points into element data it does not own"); return 0; } continue; }
                int ci=dm_res_index(S,xx->w[w].v); if(ci<0) continue;
                uint32_t cu=import_rec(p,b,D,S,ci,pkg,map,nm,depth+1); if(!cu) return 0;
                xx=&m->b[b].nd[dm_node_index(&m->b[b],xu)]; xx->w[w].v=cu;
            }
            return out;
        }
    }
    map[*nm].from=r->uid; map[*nm].to=out; (*nm)++;
    return out;
}
int op_import_resource(DareProj *p, int b, DmModel *D, int db, uint32_t donor_res, uint32_t pkg, uint32_t *out){
    if(op_donor_fit(p,D)) return 1;
    if(dp_model(p)->dialect!=DM_SC1){
        dp_step(p,"Import resource");
        if(ct_import_resource(p,b,D,db,donor_res,out)){ char e[600]; snprintf(e,sizeof e,"%s",op_error()); dp_cancel(p); return op_fail("%s",e); }
        dp_commit(p); return 0;
    }
    if(op_ct_refuse(p)) return 1;
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(!D || db<0 || db>=D->nb) return op_fail("no source map");
    int si=dm_res_index(&D->b[db],donor_res); if(si<0) return op_fail("the source map has no such resource");
    for(int i=0;i<4;i++) if(g_don[i].m==D) g_donor_path=g_don[i].path;
    dp_step(p,"Import resource");
    OpMap *map=(OpMap*)malloc(sizeof(OpMap)*(size_t)(D->b[db].nrs+1)); int nm=0;
    uint32_t u=import_rec(p,b,D,&D->b[db],si,pkg,map,&nm,0); free(map);
    if(!u){ char e[600]; snprintf(e,sizeof e,"%s",op_error()); dp_cancel(p); return op_fail("%s",e); }
    if(out) *out=u;
    dp_commit(p); return 0;
}

/* everything that names old_res names new_res; old_res and what only it held go */
int op_swap_resource(DareProj *p, int b, uint32_t old_res, uint32_t new_res, int *out_removed){
    if(out_removed) *out_removed=0;
    DmBank *B; if(op_bank_any(p,b,&B)) return 1;   /* CT / DA as well: refs are refs */
    int oi=dm_res_index(B,old_res), ni=dm_res_index(B,new_res);
    if(oi<0 || ni<0) return op_fail("both resources must be in this sound map");
    dp_step(p,"Replace resource"); dp_touch(p,b);
    for(int i=0;i<B->nev;i++){ if(B->ev[i].a.kind==DM_REF_RES && B->ev[i].a.uid==old_res) B->ev[i].a.uid=new_res; if(B->ev[i].b.kind==DM_REF_RES && B->ev[i].b.uid==old_res) B->ev[i].b.uid=new_res; }
    uint32_t newnode=B->rs[ni].node;
    for(int k=0;k<B->nnd;k++){ if(B->nd[k].uid==newnode) continue;
        for(int w=0;w<B->nd[k].nw;w++) if(B->nd[k].w[w].kind==DM_W_RES && B->nd[k].w[w].v==old_res) B->nd[k].w[w].v=new_res; }
    uint8_t *gone=(uint8_t*)calloc((size_t)B->nrs+1,1), *kept=(uint8_t*)calloc((size_t)B->nrs+1,1);
    op_closure(B,dm_res_index(B,old_res),gone);
    for(int i=0;i<B->nev;i++) if(B->ev[i].a.kind==DM_REF_RES) op_closure(B,dm_res_index(B,B->ev[i].a.uid),kept);
    for(int i=0;i<B->nrs;i++) if(!gone[i]) op_closure(B,i,kept);
    uint32_t *ru=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(B->nrs+1)); int n=0;
    for(int i=0;i<B->nrs;i++) if(gone[i] && !kept[i]) ru[n++]=B->rs[i].uid;
    for(int k=0;k<n;k++) dm_del_res(B,dm_res_index(B,ru[k]));
    free(ru); free(gone); free(kept);
    if(out_removed) *out_removed=n;
    dp_commit(p); return 0;
}

int op_import_package(DareProj *p, int b, DmModel *D, int db, uint32_t pkg, int *out_n){
    if(op_ct_refuse(p) || op_donor_fit(p,D)) return 1;
    if(out_n) *out_n=0;
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(!D || db<0 || db>=D->nb) return op_fail("no source map");
    const DmBank *S=&D->b[db];
    uint32_t *ids=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(S->nev+1)); int n=0, have=0;
    for(int i=0;i<S->nev;i++){ uint32_t id=rd32(S->ev[i].rec,0); if((id>>16)!=pkg || rd32(S->ev[i].rec,4)==10) continue;
        if(op_ev_by_id(B,id)>=0){ have++; continue; } ids[n++]=id; }
    if(!n){ free(ids); return have? op_fail("this sound map already has all %d of the source map's events in package 0x%04x",have,pkg) : op_fail("the source map %s has no events in package 0x%04x",S->name,pkg); }
    dp_step(p,"Import missing events");
    int rc=op_graft_in(p,b,D,db,ids,n,NULL,NULL,0,NULL); free(ids);
    if(rc){ dp_cancel(p); return 1; }
    if(out_n) *out_n=n;
    dp_commit(p); return 0;
}
/* Replacing a Play removes it, and op_remove_events_in takes every Stop / StopGo naming a removed event with it.
 * So the references of the events that stay are set aside by Id first, and put on the replacements after. */
typedef struct { int bank, half; uint32_t ev, id; uint8_t kind; } EvLink;
static EvLink* links_detach(DareProj *p, int b, const uint32_t *evs, int nev, int *out_n){
    DmModel *m=dp_model(p); const DmBank *B=&m->b[b]; EvLink *l=NULL; int n=0, cap=0;
    for(int ob=0;ob<m->nb;ob++){ if(ob!=b && B->type!=1) continue;   /* another bank only names events of fix */
        const uint8_t kind= ob==b? DM_REF_EV : DM_REF_FIXEV;
        for(int i=0;i<m->b[ob].nev;i++){ DmEvent *e=&m->b[ob].ev[i]; DmRef *rf[2]={&e->a,&e->b};
            if(ob==b && u32in(evs,nev,e->uid)) continue;
            for(int h=0;h<2;h++){ if(rf[h]->kind!=kind || !u32in(evs,nev,rf[h]->uid)) continue;
                int k=dm_ev_index(B,rf[h]->uid); if(k<0) continue;
                if(n==cap){ cap= cap? cap*2 : 16; l=(EvLink*)realloc(l,sizeof(EvLink)*(size_t)cap); }
                dp_touch(p,ob);
                l[n].bank=ob; l[n].half=h; l[n].ev=e->uid; l[n].kind=kind; l[n].id=rd32(B->ev[k].rec,0); n++;
                rf[h]->kind=DM_REF_RAW; rf[h]->uid=0; } } }
    *out_n=n; return l;
}
/* an event whose Play did not come back goes, as it would have with that Play; returns how many. Frees l. */
static int links_attach(DareProj *p, int b, EvLink *l, int n){
    DmModel *m=dp_model(p); int gone=0;
    for(int i=0;i<n;i++){ DmBank *B=&m->b[b], *O=&m->b[l[i].bank];
        int e=dm_ev_index(O,l[i].ev); if(e<0) continue;   /* its other half already took it */
        int k=op_ev_by_id(B,l[i].id);
        if(k<0 || rd32(B->ev[k].rec,4)!=1){
            dare_log(DARE_LOG_INFO,"replace: event 0x%08x of %s removed: 0x%08x, which it acts on, has no replacement\n",rd32(O->ev[e].rec,0),O->name,l[i].id);
            dm_del_event(O,e); gone++; continue; }
        DmRef *r= l[i].half? &O->ev[e].b : &O->ev[e].a; r->kind=l[i].kind; r->uid=B->ev[k].uid; }
    free(l); return gone;
}
int op_replace_event(DareProj *p, int b, uint32_t ev, DmModel *D, int db, uint32_t donor_id, int *out_removed){
    if(op_ct_refuse(p) || op_donor_fit(p,D)) return 1;
    if(out_removed) *out_removed=0;
    DmBank *B; DmEvent *e; if(op_ev(p,b,ev,&B,&e)) return 1;
    if(!D || db<0 || db>=D->nb) return op_fail("no source map");
    if(op_ev_by_id(&D->b[db],donor_id)<0) return op_fail("the source map has no event 0x%08x",donor_id);
    uint32_t id=rd32(e->rec,0);
    dp_step(p,"Replace event");
    int nlk=0; EvLink *lk=links_detach(p,b,&ev,1,&nlk);
    int nev=0,nres=0; op_remove_events_in(p,b,&ev,1,1,&nev,&nres);
    if(op_graft_in(p,b,D,db,&donor_id,1,&donor_id,&id,1,NULL)){ char m2[600]; snprintf(m2,sizeof m2,"%s",op_error()); free(lk); dp_cancel(p); return op_fail("%s",m2); }
    links_attach(p,b,lk,nlk);
    if(out_removed) *out_removed=nres;
    dp_commit(p); return 0;
}
/* a whole package: this bank's events and resources of it go (refused while another package
 * reaches one), and every event the donor has in it comes in with what it reaches */
int op_replace_package(DareProj *p, int b, DmModel *D, int db, uint32_t pkg, DarePackageReplace2 *out){
    if(op_ct_refuse(p) || op_donor_fit(p,D)) return 1;
    if(out) memset(out,0,sizeof *out);
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(!D || db<0 || db>=D->nb) return op_fail("no source map");
    const DmBank *S=&D->b[db];
    uint32_t *dids=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(S->nev+1)); int nd=0;
    for(int i=0;i<S->nev;i++) if((rd32(S->ev[i].rec,0)>>16)==pkg) dids[nd++]=rd32(S->ev[i].rec,0);
    if(!nd){ free(dids); return op_fail("the source map %s has no events in package 0x%04x",S->name,pkg); }
    /* the package's resources must not be reached from outside it */
    for(int i=0;i<B->nev;i++){ const DmEvent *e=&B->ev[i]; if((rd32(e->rec,0)>>16)==pkg || e->a.kind!=DM_REF_RES) continue;
        int t=dm_res_index(B,e->a.uid); if(t>=0 && (rd32(B->rs[t].rec,0)>>16)==pkg){ free(dids); return op_fail("resource 0x%08x is played by an event of another package; replace that package too or unhook it first",rd32(B->rs[t].rec,0)); } }
    for(int i=0;i<B->nrs;i++){ if((rd32(B->rs[i].rec,0)>>16)==pkg) continue;
        uint32_t u[256]; int n=dm_members(B,&B->rs[i],u,NULL,256); if(n>256) n=256;
        for(int k=0;k<n;k++){ int t=dm_res_index(B,u[k]); if(t>=0 && (rd32(B->rs[t].rec,0)>>16)==pkg){ free(dids); return op_fail("resource 0x%08x is an element of a resource of another package",rd32(B->rs[t].rec,0)); } } }
    dp_step(p,"Replace package"); dp_touch(p,b);
    DarePackageReplace2 st; memset(&st,0,sizeof st);
    uint32_t *evs=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(B->nev+1)); int ne=0;
    for(int i=0;i<B->nev;i++) if((rd32(B->ev[i].rec,0)>>16)==pkg) evs[ne++]=B->ev[i].uid;
    int nlk=0; EvLink *lk=links_detach(p,b,evs,ne,&nlk);
    int nev=0,nres=0; if(ne) op_remove_events_in(p,b,evs,ne,0,&nev,&nres); free(evs);
    B=&dp_model(p)->b[b];
    uint32_t *ru=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(B->nrs+1)); int nr=0;
    for(int i=0;i<B->nrs;i++) if((rd32(B->rs[i].rec,0)>>16)==pkg) ru[nr++]=B->rs[i].uid;
    for(int k=0;k<nr;k++) dm_del_res(B,dm_res_index(B,ru[k]));
    free(ru);
    st.events_removed=nev; st.resources_removed=nr;
    if(op_graft_in(p,b,D,db,dids,nd,NULL,NULL,0,NULL)){ char m2[600]; snprintf(m2,sizeof m2,"%s",op_error()); free(dids); free(lk); dp_cancel(p); return op_fail("%s",m2); }
    st.events_removed+=links_attach(p,b,lk,nlk);
    st.events_grafted=nd; free(dids);
    if(out) *out=st;
    dp_commit(p); return 0;
}

/* the donor's codec, level, playback mode and loop point come with its audio, its rate through the two
 * packages' pitches; +0x20 and +0x7C are only reported when they differ */
static void stem_of(const DmRes *r, char *out, int cap){ op_res_name(r,out,cap); char *d=strrchr(out,'.'); if(d) *d=0; }
static int take_audio(DareProj *p, DmBank *T, DmRes *t, const DmModel *D, const DmBank *S, const DmRes *s, DareInlineReplace2 *st){
    DmModel *m=dp_model(p);
    uint32_t tc=rd32(t->rec,0x4C), sc=rd32(s->rec,0x4C);
    if(sc!=1 && sc!=4) return 1;
    const uint8_t *bd=dm_body(D,&s->body); if(!bd) return 1;
    uint32_t tid=rd32(t->rec,0), uid=t->uid;
    uint32_t bl=dm_blob_add(m,bd,s->body.n);
    t=&T->rs[dm_res_index(T,uid)];
    if(tc!=sc) st->adopted++;
    if(rd32(t->rec,0x18)!=rd32(s->rec,0x18)) st->relevelled++;
    if(rd32(t->rec,0x2C)!=rd32(s->rec,0x2C)) st->reflagged++;
    if(rd32(t->rec,0x30)!=rd32(s->rec,0x30) || rd32(t->rec,0x38)!=rd32(s->rec,0x38)) st->loop_differs++;
    if(rd32(t->rec,0x20)!=rd32(s->rec,0x20) || rd32(t->rec,0x7C)!=rd32(s->rec,0x7C)) st->flags_differ++;
    uint32_t sp=op_pkg_pitch(S,rd32(s->rec,0)>>16), tp=op_pkg_pitch(T,tid>>16);
    for(int o=0x0C;o<0x50;o+=4){ if(o==0x10||o==0x14||o==0x1C||o==0x20||o==0x24||o==0x28) continue; wr32(t->rec,(size_t)o,rd32(s->rec,(size_t)o)); }
    wr32(t->rec,0x44,(uint32_t)(((uint64_t)rd32(s->rec,0x44)*sp+tp/2)/tp));
    if(tc!=sc){ char nm[64]; stem_of(t,nm,48); strcat(nm, sc==4? ".ima" : ".wav"); op_set_res_name(t,nm); }
    t->body.blob=bl; t->body.off=0; t->body.n=s->body.n; t->padn=(uint8_t)(((s->body.n+3u)&~3u)-s->body.n); memset(t->pad,0,3);
    return 0;
}
static int replace_inline(DareProj *p, int b, DmModel *D, int only_res, int only_db, uint32_t only_dres, DareInlineReplace2 *out){
    if(op_ct_refuse(p) || op_donor_fit(p,D)) return 1;
    DareInlineReplace2 st; memset(&st,0,sizeof st);
    DmBank *T=&dp_model(p)->b[b];
    int ti=-1;
    if(only_res) for(int i=0;i<T->nrs;i++) if(T->rs[i].uid==(uint32_t)only_res) ti=i;
    dp_touch(p,b);
    for(int i=0;i<T->nrs;i++){
        if(only_res && i!=ti) continue;
        DmRes *t=&T->rs[i]; if(!t->inl || rd32(t->rec,4)!=1) continue;
        st.inline_total++;
        uint32_t tc=rd32(t->rec,0x4C); if(tc!=1 && tc!=4){ st.skipped_codec++; continue; }
        const DmBank *SB=NULL; const DmRes *s=NULL;
        if(only_res){ SB=&D->b[only_db]; int k=dm_res_index(SB,only_dres); if(k>=0) s=&SB->rs[k]; }
        else {
            char stem[64]; stem_of(t,stem,sizeof stem);
            for(int pass=0;pass<2 && !s;pass++) for(int db=0;db<D->nb && !s;db++){
                if((pass==0) != !strcasecmp(D->b[db].name,T->name)) continue;
                for(int k=0;k<D->b[db].nrs;k++){ const DmRes *c=&D->b[db].rs[k]; if(!c->inl || rd32(c->rec,4)!=1) continue;
                    char cs[64]; stem_of(c,cs,sizeof cs); if(!strcasecmp(cs,stem)){ s=c; SB=&D->b[db]; break; } } }
            if(!s){ st.unmatched++; dare_log(DARE_LOG_INFO,"inline replace: no source sample named %s\n",stem); continue; }
        }
        if(!s || take_audio(p,T,t,D,SB,s,&st)){ st.unmatched++; continue; }
        T=&dp_model(p)->b[b];
        st.matched++;
    }
    if(out) *out=st;
    dare_log(DARE_LOG_INFO,"inline replace: %s: %d inline sample(s), %d matched (%d took the source's codec, %d its level, %d its playback mode, %d its loop point), %d unmatched, %d skipped (codec)\n",
             T->name,st.inline_total,st.matched,st.adopted,st.relevelled,st.reflagged,st.loop_differs,st.unmatched,st.skipped_codec);
    return 0;
}
int op_replace_inline(DareProj *p, int b, DmModel *D, DareInlineReplace2 *out){
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(!D) return op_fail("no source container");
    dp_step(p,"Replace samples by name");
    replace_inline(p,b,D,0,0,0,out);
    dp_commit(p); return 0;
}
int op_replace_sample(DareProj *p, int b, uint32_t res, DmModel *D, int db, uint32_t dres, DareInlineReplace2 *out){
    DmBank *B; DmRes *r; if(op_res(p,b,res,&B,&r)) return 1;
    if(!D || db<0 || db>=D->nb) return op_fail("no source map");
    if(!r->inl) return op_fail("only an inline Sample takes another's audio");
    DareInlineReplace2 st;
    dp_step(p,"Replace Sample");
    replace_inline(p,b,D,(int)res,db,dres,&st);
    if(!st.matched){ dp_cancel(p); return op_fail("the Sample could not take that source sample (it is not inline PCM or type-3 IMA)"); }
    if(out) *out=st;
    dp_commit(p); return 0;
}

static uint8_t* slurp_near(const char *dir, const char *name, long *n){
    char path[2000]; snprintf(path,sizeof path,"%s/%s",dir,name);
    FILE *f=fopen(path,"rb"); if(!f) return NULL;
    fseek(f,0,SEEK_END); long L=ftell(f); fseek(f,0,SEEK_SET);
    uint8_t *d=(uint8_t*)malloc((size_t)(L>0?L:1)); if(L<=0 || fread(d,1,(size_t)L,f)!=(size_t)L){ fclose(f); free(d); return NULL; }
    fclose(f); *n=L; return d;
}
static int16_t* donor_decode_external(const DmModel *D, const DmRes *r, const char *donor_path, long *frames, int *ch, int *rate){
    (void)D;
    char fn[48]; op_res_name(r,fn,sizeof fn); if(!fn[0] || !donor_path) return NULL;
    char dir[1600]; snprintf(dir,sizeof dir,"%s",donor_path); char *c=strrchr(dir,'/'), *c2=strrchr(dir,'\\'); if(c2>c) c=c2; if(c) *c=0; else snprintf(dir,sizeof dir,".");
    long n=0; uint8_t *d=slurp_near(dir,fn,&n);
    if(!d){ char d2[1700]; snprintf(d2,sizeof d2,"%s/English",dir); d=slurp_near(d2,fn,&n); }
    if(!d){ char d2[1700]; snprintf(d2,sizeof d2,"%s/..",dir); d=slurp_near(d2,fn,&n); }
    if(!d) return NULL;
    long off=(long)rd32(r->rec,0x14), sz=(long)rd32(r->rec,0x0C);
    if(off<0 || off>=n){ free(d); return NULL; }
    if(sz<=0 || off+sz>n) sz=n-off;
    int ns=0, c3=1, rt=(int)rd32(r->rec,0x44); int16_t *p=NULL; const uint8_t *sl=d+off;
    if(sz>=24 && sl[0]==2 && sl[1]==0) p=dare_decode_stream_at(d,n,off,&ns,&c3,&rt);
    else if(sz>=4 && rd32(sl,0)==8){ DareBank *bk=NULL; int bc=0;
        if(!codec8_decode_each(sl,(size_t)sz,&bk,&bc) && bc>0){ size_t tot=0; for(int i=0;i<bc;i++) tot+=bk[i].nsamp; p=(int16_t*)malloc(tot*2+2);
            size_t w=0; for(int i=0;i<bc;i++){ memcpy(p+w,bk[i].pcm,bk[i].nsamp*2); w+=bk[i].nsamp; } ns=(int)tot; c3=bk[0].channels; if(bk[0].sample_rate>0) rt=bk[0].sample_rate; }
        dare_free_banks(bk,bc); }
    else if(dare_is_ubi_v(sl,sz)) p=dare_decode_ubi_v(sl,sz,&ns,&c3);
    free(d);
    if(!p || ns<=0){ free(p); return NULL; }
    if(c3<1) c3=1;
    *frames=ns/c3; *ch=c3; *rate=rt; return p;
}

int dare_level_code(const char *bank_name, char *out, size_t cap);
static const char *SURF_FAM[3]={"Play_Switch_FisherMove","Play_Switch_NpcMaleMove","Play_Switch_BulletHit"};
static uint32_t sym_id(DareProj *p, const char *want){
    for(int i=0;i<dp_nsym(p);i++){ uint32_t id; const char *nm=dp_sym_at(p,i,&id); if(!strcasecmp(nm,want)) return id; }
    return 0;
}
/* a code Special does not declare falls back to EnhancedSC's <family>_Custom, as the game does */
static uint32_t surf_id(DareProj *p, int f, const char *code){
    char w[160]; snprintf(w,sizeof w,"Special.%s%s",SURF_FAM[f],code);
    uint32_t id=sym_id(p,w);
    if(!id){ snprintf(w,sizeof w,"Special.%s_Custom",SURF_FAM[f]); id=sym_id(p,w); }
    return id;
}
/* the engine reaches footsteps and impacts only through three exports keyed by the bank's five-character
 * level code; a donor's set is imported once, bound to this bank's ids: the move families share every leaf */
int op_surface_set(DareProj *p, int b, DmModel *D, int db, DareSurfaceSet2 *out){
    if(op_ct_refuse(p) || op_donor_fit(p,D)) return 1;
    DareSurfaceSet2 st; memset(&st,0,sizeof st); if(out) *out=st;
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(!D || db<0 || db>=D->nb) return op_fail("a surface set needs a source map");
    if(dare_level_code(B->name,st.code,sizeof st.code) || !st.code[0]) return op_fail("the sound map name '%s' has no level code",B->name);
    if(dare_level_code(D->b[db].name,st.donor_code,sizeof st.donor_code) || !st.donor_code[0]) return op_fail("the source map name '%s' has no level code",D->b[db].name);
    if(!strcmp(st.code,st.donor_code)) return op_fail("the source map's level code is this sound map's own (%s) -- there is nothing to rebind",st.code);
    if(dp_nsym(p)<=0) return op_fail("the project has no UAX names");
    uint32_t carve[3], rf[3], rt[3]; int n=0;
    for(int f=0;f<3;f++){
        char wd[160]; snprintf(wd,sizeof wd,"Special.%s%s",SURF_FAM[f],st.donor_code);
        st.to[f]=surf_id(p,f,st.code); st.from[f]=sym_id(p,wd);
        if(!st.to[f]) st.missing_target++;
        if(!st.from[f]) st.missing_donor++;
        if(!st.to[f] || !st.from[f]) continue;
        if(op_ev_by_id(B,st.to[f])>=0) return op_fail("this sound map already holds event 0x%08x -- clear the family before importing a new set",st.to[f]);
        if(op_ev_by_id(&D->b[db],st.from[f])<0) continue;
        carve[n]=st.from[f]; rf[n]=st.from[f]; rt[n]=st.to[f]; n++;
    }
    st.nfam=n;
    if(!n) return op_fail("Special.uax declares no surface family shared by this sound map's code and the source map's (%s / %s)",st.code,st.donor_code);
    dp_step(p,"Surface set");
    if(op_graft_in(p,b,D,db,carve,n,rf,rt,n,NULL)){ char e[600]; snprintf(e,sizeof e,"%s",op_error()); dp_cancel(p); return op_fail("%s",e); }
    dp_commit(p);
    if(out) *out=st;
    return 0;
}
/* the surface Switch of a family and tier: the root Switch's case for the tier, through a one-layer MultiLayer;
 * bullet impacts have no tier, their root is the material Switch */
static int surf_switch(DareProj *p, int b, int family, int tier, char *code, uint32_t *out_sw){
    DmBank *B=&dp_model(p)->b[b];
    if(dare_level_code(B->name,code,8) || !code[0]) return op_fail("the sound map name '%s' has no level code",B->name);
    if(dp_nsym(p)<=0) return op_fail("the project has no UAX names");
    uint32_t id=surf_id(p,family,code); if(!id) return op_fail("Special.uax declares neither %s%s nor %s_Custom",SURF_FAM[family],code,SURF_FAM[family]);
    int e=op_ev_by_id(B,id); if(e<0) return op_fail("this sound map holds no event 0x%08x -- import the surface set first",id);
    if(B->ev[e].a.kind!=DM_REF_RES) return op_fail("event 0x%08x plays nothing",id);
    uint32_t sw=B->ev[e].a.uid;
    if(family<2){
        int ri=dm_res_index(B,sw); if(ri<0 || rd32(B->rs[ri].rec,4)!=8) return op_fail("the family's root is not a Switch -- this tree is not the retail shape");
        uint32_t u[64], v[64]; int n=dm_members(B,&B->rs[ri],u,v,64); if(n>64) n=64;
        uint32_t child=0; for(int k=0;k<n;k++) if(v[k]==(uint32_t)tier){ child=u[k]; break; }
        if(!child) return op_fail("this tree has no movement case %d -- import from a sound map that carries that tier first",tier);
        int ci=dm_res_index(B,child);
        if(ci>=0 && rd32(B->rs[ci].rec,4)==14){ uint32_t l[4]; if(dm_members(B,&B->rs[ci],l,NULL,4)<1) return op_fail("the tier's MultiLayer reaches nothing"); child=l[0]; ci=dm_res_index(B,child); }
        if(ci<0 || rd32(B->rs[ci].rec,4)!=8) return op_fail("the tier does not lead to a surface Switch");
        sw=child;
    }
    int si=dm_res_index(B,sw); if(si<0 || rd32(B->rs[si].rec,4)!=8) return op_fail("the surface selector is not a Switch");
    *out_sw=sw; return 0;
}
static int surf_case(const DmBank *B, uint32_t sw, int surface, uint32_t *target){
    int si=dm_res_index(B,sw); uint32_t u[64], v[64]; int n=dm_members(B,&B->rs[si],u,v,64); if(n>64) n=64;
    for(int k=0;k<n;k++) if(v[k]==(uint32_t)surface){ if(target) *target=u[k]; return k; }
    return -1;
}
/* the level the tier's own recordings sit at: the most common among the Samples the switch reaches */
static int32_t surf_level(const DmBank *B, uint32_t sw){
    uint8_t *mark=(uint8_t*)calloc((size_t)B->nrs+1,1); op_closure(B,dm_res_index(B,sw),mark);
    int32_t v[512]; int nv=0;
    for(int i=0;i<B->nrs && nv<512;i++) if(mark[i] && rd32(B->rs[i].rec,4)==1) v[nv++]=(int32_t)rd32(B->rs[i].rec,0x18);
    free(mark);
    int32_t best=0; int bn=0; for(int i=0;i<nv;i++){ int c=0; for(int j=0;j<nv;j++) if(v[j]==v[i]) c++; if(c>bn){ bn=c; best=v[i]; } }
    return best;
}
int op_surface_sounds(DareProj *p, int b, int family, int tier, int surface, const char *const *wavs, int nwav, int32_t *out_vol){
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(family<0||family>2) return op_fail("family %d is not one of 0 footsteps, 1 NPC footsteps, 2 bullet impacts",family);
    if(surface<0||surface>25) return op_fail("%d is not an ESurfaceType case (0..25)",surface);
    if(nwav<1) return op_fail("a surface needs at least one recording");
    if(nwav>64) return op_fail("a Random holds at most 64 elements");
    if(family<2 && (tier<0||tier>8)) return op_fail("%d is not a movement case (0 pivot, 1 sneak, 2 walk, 4 run, 6 land, 7 quiet land, 8 heavy land)",tier);
    char code[8]; uint32_t sw; if(surf_switch(p,b,family,tier,code,&sw)) return 1;
    if(surf_case(B,sw,surface,NULL)>=0) return op_fail("this tier already answers surface %d -- remove that case before replacing it",surface);
    int si=dm_res_index(B,sw); if(dm_elem_count(B,&B->rs[si])>=64) return op_fail("a Switch holds at most 64 cases");
    uint32_t pkg=rd32(B->rs[si].rec,0)>>16;
    int32_t lvl=surf_level(B,sw);
    dp_step(p,"Surface recordings");
    uint32_t refs[64];
    for(int i=0;i<nwav;i++){
        char nick[64]; const char *bs=strrchr(wavs[i],'/'), *b2=strrchr(wavs[i],'\\'); if(b2>bs) bs=b2;
        snprintf(nick,sizeof nick,"%s",bs? bs+1 : wavs[i]); { char *d=strrchr(nick,'.'); if(d) *d=0; }
        if(op_add_sample_in(p,b,pkg,wavs[i],nick,&refs[i])){ char e[600]; snprintf(e,sizeof e,"%s",op_error()); dp_cancel(p); return op_fail("%s",e); }
        B=&dp_model(p)->b[b];
        if(lvl) wr32(B->rs[dm_res_index(B,refs[i])].rec,0x18,(uint32_t)lvl);
    }
    uint32_t hook=refs[0];
    if(nwav>1){ char nick[48]; snprintf(nick,sizeof nick,"SURF%d_%d",tier,surface);
        if(op_add_pool_in(p,b,10,pkg,nick,refs,nwav,&hook)){ char e[600]; snprintf(e,sizeof e,"%s",op_error()); dp_cancel(p); return op_fail("%s",e); } }
    B=&dp_model(p)->b[b];
    DmRes *s=&B->rs[dm_res_index(B,sw)]; uint8_t el[8]={0};
    int k=dm_elem_count(B,s); dm_elem_insert(B,s,k,el,hook); dm_elem_set_value(B,s,k,(uint32_t)surface);
    if(out_vol) *out_vol=lvl;
    dare_log(DARE_LOG_INFO,"surface: %s%s case %d tier %d <- %d recording(s) at %.1f dB%s\n",SURF_FAM[family],code,surface,tier,nwav,(double)lvl/65536.0,nwav>1?" through a new Random":"");
    dp_commit(p); return 0;
}
int op_surface_alias(DareProj *p, int b, int family, int tier, int surface, int from_surface){
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(family<0||family>2) return op_fail("no such family");
    if(surface<0||surface>25||from_surface<0||from_surface>25) return op_fail("a surface is an ESurfaceType case 0..25");
    if(surface==from_surface) return op_fail("surface %d cannot borrow from itself",surface);
    char code[8]; uint32_t sw; if(surf_switch(p,b,family,tier,code,&sw)) return 1;
    if(surf_case(B,sw,surface,NULL)>=0) return op_fail("this tier already answers surface %d",surface);
    uint32_t src=0; if(surf_case(B,sw,from_surface,&src)<0) return op_fail("this tier does not answer surface %d, so there is nothing to borrow",from_surface);
    DmRes *s=&B->rs[dm_res_index(B,sw)];
    if(dm_elem_count(B,s)>=64) return op_fail("a Switch holds at most 64 cases");
    dp_step(p,"Surface alias"); dp_touch(p,b);
    s=&B->rs[dm_res_index(B,sw)]; uint8_t el[8]={0}; int k=dm_elem_count(B,s); dm_elem_insert(B,s,k,el,src); dm_elem_set_value(B,s,k,(uint32_t)surface);
    dp_commit(p); return 0;
}
/* one case dropped, and the records it was the only route to with it -- an unreferenced record
 * is a V11 warning on every build. A record another case still reaches stays. */
int op_surface_remove(DareProj *p, int b, int family, int tier, int surface, int *out_dropped){
    if(out_dropped) *out_dropped=0;
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(family<0||family>2) return op_fail("no such family");
    if(surface<0||surface>25) return op_fail("a surface is an ESurfaceType case 0..25");
    char code[8]; uint32_t sw; if(surf_switch(p,b,family,tier,code,&sw)) return 1;
    uint32_t child=0; int k=surf_case(B,sw,surface,&child);
    if(k<0) return op_fail("this tier does not answer surface %d",surface);
    if(dm_elem_count(B,&B->rs[dm_res_index(B,sw)])<2) return op_fail("that is the tier's only surface -- removing it would leave a Switch with no cases");
    dp_step(p,"Remove surface"); dp_touch(p,b);
    uint8_t *clo=(uint8_t*)calloc((size_t)B->nrs+1,1); op_closure(B,dm_res_index(B,child),clo);
    uint32_t *cu=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(B->nrs+1)); int nc=0;
    for(int i=0;i<B->nrs;i++) if(clo[i]) cu[nc++]=B->rs[i].uid;
    free(clo);
    dm_elem_remove(B,&B->rs[dm_res_index(B,sw)],k);
    int gone=0;
    for(int moved=1;moved;){ moved=0;
        for(int i=0;i<nc;i++){ if(!cu[i]) continue; int ri=dm_res_index(B,cu[i]); if(ri<0){ cu[i]=0; continue; }
            if(op_referrers(B,cu[i],NULL,0)) continue;
            dm_del_res(B,ri); cu[i]=0; gone++; moved=1; } }
    free(cu);
    if(out_dropped) *out_dropped=gone;
    dp_commit(p); return 0;
}
int op_surfaces(DareProj *p, int b, int family, int tier, int *cases, int *nrec, int cap){
    DmBank *B; if(op_bank(p,b,&B)) return -1;
    if(family<0||family>2){ op_fail("no such family"); return -1; }
    char code[8]; uint32_t sw; if(surf_switch(p,b,family,tier,code,&sw)) return -1;
    int si=dm_res_index(B,sw); uint32_t u[64], v[64]; int n=dm_members(B,&B->rs[si],u,v,64); if(n>64) n=64;
    int k=0;
    for(int i=0;i<n && k<cap;i++){
        if(cases) cases[k]=(int)v[i];
        if(nrec){ uint8_t *mk=(uint8_t*)calloc((size_t)B->nrs+1,1); op_closure(B,dm_res_index(B,u[i]),mk); int c=0;
            for(int j=0;j<B->nrs;j++) if(mk[j] && rd32(B->rs[j].rec,4)==1) c++; nrec[k]=c; free(mk); }
        k++;
    }
    return k;
}

/* For a level code Special does not declare: every ESurfaceType at every tier, under EnhancedSC's _Custom ids,
 * each tier a fresh Switch. A case is CP, a retail map's own (pinned: some maps record a case differently), SH, an
 * earlier case of this set, or SN, a beta snow set no retail map ships. */
enum { US_NO, US_CP, US_SH, US_SN };
typedef struct { uint8_t how, src; int8_t tier, surf; } UsCase;
typedef struct { int8_t tier; UsCase c[26]; } UsTier;
#define NO        {US_NO,0,0,0}
#define CP(m,t,s) {US_CP,m,t,s}
#define SH(t,s)   {US_SH,0,t,s}
#define SN(k)     {US_SN,k,0,0}
static const char *const US_BANK[]={ "0_0_3_Training", "1_2_1DefenseMinistry", "1_7_1_1VselkaInfiltration", "2_2_3_Kalinatek", "4_1_1ChineseEmbassy", "4_1_2ChineseEmbassy", "4_2_1_Abattoir", "4_3_0ChineseEmbassy" };
static const UsTier US_FOOTSTEPS[]={
    {  1, { CP(4,1,1), SH(1,0), SH(1,0), SH(1,0), CP(5,1,4), SH(1,0), SH(1,0), SH(1,0), SH(1,0), SH(1,0), SH(1,0), SH(1,0), SH(1,0), CP(2,1,13), SH(1,0), CP(4,1,18), SH(1,0), SH(1,0), SH(1,15), CP(0,1,19), CP(4,1,20), CP(4,1,21), SH(1,0), SH(1,4), SH(1,4), SH(1,0) } },
    {  2, { CP(1,2,5), CP(1,2,1), CP(4,2,2), SN(0), CP(5,2,4), SH(2,0), CP(5,2,6), CP(1,2,7), CP(4,2,8), CP(4,2,9), CP(4,2,14), CP(4,2,11), CP(3,2,12), CP(2,2,13), SH(2,10), CP(4,2,18), CP(4,2,16), CP(0,2,17), SH(2,15), CP(0,2,19), CP(4,2,20), CP(4,2,21), SH(2,17), SH(2,4), SH(2,4), SH(2,0) } },
    {  4, { CP(1,4,5), CP(1,4,1), CP(4,4,2), SN(1), CP(5,4,4), SH(4,0), CP(5,4,6), CP(1,4,7), CP(4,4,8), CP(4,4,9), CP(4,4,14), CP(4,4,11), CP(3,4,12), CP(2,4,13), SH(4,10), CP(4,4,18), CP(4,4,16), CP(0,4,17), SH(4,15), CP(0,4,19), CP(4,4,20), CP(4,4,21), SH(4,17), SH(4,4), SH(4,4), SH(4,0) } },
    {  0, { CP(5,0,5), SH(0,0), SH(0,0), CP(2,0,3), CP(5,0,4), SH(0,0), CP(5,0,6), CP(1,0,7), CP(4,0,8), CP(4,0,9), CP(4,0,14), SH(0,6), CP(3,0,12), SN(4), SH(0,10), CP(4,0,18), CP(4,0,16), CP(0,0,17), CP(3,0,12), CP(0,0,19), CP(4,0,20), CP(4,0,21), SH(0,17), SH(0,4), SH(0,4), SH(0,0) } },
    {  6, { CP(1,6,5), CP(1,6,1), CP(4,6,2), SN(2), CP(5,6,4), SH(6,0), CP(5,6,6), CP(1,6,7), CP(4,6,8), CP(4,6,9), CP(7,6,16), CP(4,6,11), CP(3,6,12), CP(2,6,13), SH(6,10), CP(4,6,18), CP(4,6,16), CP(0,6,17), SH(6,15), CP(0,6,19), CP(4,6,20), CP(4,6,21), SH(6,17), SH(6,4), SH(6,4), SH(6,0) } },
    {  7, { CP(4,7,1), SH(7,0), SH(7,0), SH(7,0), CP(4,7,21), SH(7,0), CP(4,7,20), SH(7,0), SH(7,0), SH(7,0), CP(4,7,16), CP(0,7,17), CP(4,7,18), SH(7,0), SH(7,10), SH(7,12), SH(7,10), SH(7,11), SH(7,12), CP(0,7,19), SH(7,6), SH(7,4), SH(7,11), SH(7,0), SH(7,0), SH(7,0) } },
    {  8, { CP(1,8,5), CP(1,8,1), CP(4,8,2), SN(3), CP(5,8,4), SH(8,0), CP(5,8,6), CP(1,8,7), CP(4,8,8), CP(4,8,9), CP(4,8,14), CP(4,8,11), CP(3,8,12), CP(2,8,13), SH(8,10), CP(4,8,18), CP(4,8,16), CP(0,8,17), SH(8,15), CP(0,8,19), CP(4,8,20), CP(4,8,21), SH(8,17), SH(8,4), SH(8,4), SH(8,0) } },
};
static const UsTier US_NPCMOVE[]={
    {  1, { CP(1,2,5), CP(4,1,1), CP(4,2,2), CP(4,1,21), CP(5,1,4), SH(1,0), CP(6,1,6), CP(1,2,7), CP(6,1,8), CP(4,2,9), CP(4,2,14), CP(4,2,11), CP(3,2,12), SH(1,3), SH(1,10), CP(4,1,18), CP(6,1,16), CP(6,1,17), SH(1,15), CP(0,1,19), CP(4,1,20), SH(1,3), SH(1,17), SH(1,4), SH(1,4), SH(1,0) } },
    {  2, { SH(1,0), CP(1,2,1), SH(1,2), CP(4,2,21), CP(5,2,4), SH(1,0), SH(1,6), SH(1,7), SH(1,8), SH(1,9), SH(1,10), SH(1,11), SH(1,12), SH(2,3), SH(1,10), CP(4,2,18), SH(1,16), SH(1,17), SH(2,15), CP(0,2,19), CP(4,2,20), SH(2,3), SH(1,17), SH(2,4), SH(2,4), SH(1,0) } },
    {  4, { CP(1,4,5), CP(1,4,1), CP(4,4,2), CP(4,4,21), CP(5,4,4), SH(4,0), CP(5,4,6), CP(1,4,7), CP(4,4,8), CP(4,4,9), CP(4,4,14), CP(4,4,11), CP(3,4,12), SH(4,3), SH(4,10), CP(4,4,18), CP(4,4,16), CP(0,4,17), SH(4,15), CP(0,4,19), CP(4,4,20), SH(4,3), SH(4,17), SH(4,4), SH(4,4), SH(4,0) } },
    {  8, { CP(1,8,5), CP(1,8,1), CP(4,8,2), SN(3), CP(5,8,4), SH(8,0), CP(5,8,6), CP(1,8,7), CP(4,8,8), CP(4,8,9), CP(4,8,14), CP(4,8,11), CP(3,8,12), CP(2,8,13), SH(8,10), CP(4,8,18), CP(4,8,16), CP(0,8,17), SH(8,15), CP(0,8,19), CP(4,8,20), CP(4,8,21), SH(8,17), SH(8,4), SH(8,4), SH(8,0) } },
    {  0, { CP(5,0,5), SH(0,0), SH(0,0), CP(2,0,3), CP(5,0,4), SH(0,0), CP(5,0,6), CP(1,0,7), CP(4,0,8), CP(4,0,9), CP(4,0,14), SH(0,6), CP(3,0,12), SN(4), SH(0,10), CP(4,0,18), CP(4,0,16), CP(0,0,17), CP(3,0,12), CP(0,0,19), CP(4,0,20), CP(4,0,21), SH(0,17), SH(0,4), SH(0,4), SH(0,0) } },
    {  6, { CP(1,6,5), CP(1,6,1), CP(4,6,2), SN(2), CP(5,6,4), SH(6,0), CP(5,6,6), CP(1,6,7), CP(4,6,8), CP(4,6,9), CP(7,6,16), CP(4,6,11), CP(3,6,12), CP(2,6,13), SH(6,10), CP(4,6,18), CP(4,6,16), CP(0,6,17), SH(6,15), CP(0,6,19), CP(4,6,20), CP(4,6,21), SH(6,17), SH(6,4), SH(6,4), SH(6,0) } },
    {  7, { CP(4,7,1), SH(7,0), SH(7,0), SH(7,0), CP(4,7,21), SH(7,0), CP(4,7,20), SH(7,0), SH(7,0), SH(7,0), CP(4,7,16), CP(0,7,17), CP(4,7,18), SH(7,0), SH(7,10), SH(7,12), SH(7,10), SH(7,11), SH(7,12), CP(0,7,19), SH(7,6), SH(7,4), SH(7,11), SH(7,0), SH(7,0), SH(7,0) } },
};
/* bullet impacts: the root is the material Switch, cases 1..10 */
static const UsTier US_BULLETHIT[]={
    { -1, { NO, CP(4,-1,1), CP(4,-1,2), CP(4,-1,3), CP(4,-1,4), CP(2,-1,5), CP(4,-1,6), CP(4,-1,7), CP(4,-1,8), CP(4,-1,9), CP(4,-1,10), NO, NO, NO, NO, NO, NO, NO, NO, NO, NO, NO, NO, NO, NO, NO } },
};
#undef NO
#undef CP
#undef SH
#undef SN
static const struct { const UsTier *t; int nt; uint32_t id; } US_FAM[3]={
    { US_FOOTSTEPS, 7, 0x000003B0u }, { US_NPCMOVE, 7, 0x000003B1u }, { US_BULLETHIT, 1, 0x000003B2u } };
static const struct { const char *prefix; int n; } US_SNOW[]={ {"WASNOP_",6}, {"RUSNOP_",6}, {"LASNOP_",1}, {"BOSNOP_",1}, {"PISNON_",3} };
enum { US_NBANK = (int)(sizeof US_BANK/sizeof US_BANK[0]), US_NSNOW = (int)(sizeof US_SNOW/sizeof US_SNOW[0]) };
#define US_BETA_LEVEL 0xFFFF0000u   /* -1.0 dB, the level every beta snow record carries */
#define US_FENCE      0x00000008u   /* Special.Play_Random_BulletHitFence */

/* a source map: its container, its bank, and what its records became here, so a leaf several cases
 * or both move families reach is copied once */
typedef struct { const char *name; char path[1400]; DmModel *m; int db; OpMap *map; int nm; } UsSrc;
typedef struct {
    DareProj *p; int b; const char *sounds; char sep;
    DmModel *mod[4]; char modpath[4][1400]; int nmod;
    UsSrc s[16]; int ns;
    uint32_t snow[8];
} UsCtx;

/* a DLC map's bank is in its own folder's container; every retail map's is in the base one */
static UsSrc* us_src(UsCtx *c, const char *bank){
    for(int i=0;i<c->ns;i++) if(!strcasecmp(c->s[i].name,bank)) return &c->s[i];
    if(c->ns>=16){ op_fail("too many source maps"); return NULL; }
    char path[1400]; snprintf(path,sizeof path,"%s%c%s%cMAPS.SM0",c->sounds,c->sep,bank,c->sep);
    FILE *f=fopen(path,"rb"); if(f) fclose(f); else snprintf(path,sizeof path,"%s%cMAPS.SM0",c->sounds,c->sep);
    DmModel *m=NULL;
    for(int k=0;k<c->nmod;k++) if(!strcmp(c->modpath[k],path)) m=c->mod[k];
    if(!m){
        if(c->nmod>=4){ op_fail("too many source containers"); return NULL; }
        m=dm_load(path);
        if(m->err[0]){ op_fail("%s: %s",path,m->err); dm_free(m); return NULL; }
        if(op_donor_fit(c->p,m)){ dm_free(m); return NULL; }
        c->mod[c->nmod]=m; snprintf(c->modpath[c->nmod],sizeof c->modpath[0],"%s",path); c->nmod++;
    }
    int db=op_donor_bank(m,bank); if(db<0){ op_fail("%s holds no sound map %s",path,bank); return NULL; }
    UsSrc *s=&c->s[c->ns++]; memset(s,0,sizeof *s);
    s->name=bank; snprintf(s->path,sizeof s->path,"%s",path); s->m=m; s->db=db;
    s->map=(OpMap*)malloc(sizeof(OpMap)*(size_t)(m->b[db].nrs+1));
    return s;
}
/* the root of a source map's family, by the map's own level code */
static int us_root(UsCtx *c, const DmBank *S, int f, int *ev){
    char code[8], want[160]; dare_level_code(S->name,code,sizeof code);
    snprintf(want,sizeof want,"Special.%s%s",SURF_FAM[f],code);
    uint32_t id=sym_id(c->p,want); int e= id? op_ev_by_id(S,id) : -1;
    if(e<0 || S->ev[e].a.kind!=DM_REF_RES){ op_fail("%s holds no %s",S->name,want+8); return -1; }
    if(ev) *ev=e;
    return dm_res_index(S,S->ev[e].a.uid);
}
/* what a Switch plays for case v, through a one-layer MultiLayer when asked */
static int us_case(const DmBank *S, int ri, int v, int through){
    uint32_t u[64], val[64]; int n=dm_members(S,&S->rs[ri],u,val,64); if(n>64) n=64;
    for(int k=0;k<n;k++){ if(val[k]!=(uint32_t)v) continue;
        int ci=dm_res_index(S,u[k]);
        if(through && ci>=0 && rd32(S->rs[ci].rec,4)==14){ uint32_t l[4]; if(dm_members(S,&S->rs[ci],l,NULL,4)<1) return -1; ci=dm_res_index(S,l[0]); }
        return ci; }
    return -1;
}
/* tier t's surface Switch; bullet impacts (t < 0) switch on the material at the root */
static int us_tier(const DmBank *S, int root, int t){
    if(t<0) return root;
    int ci=us_case(S,root,t,1);
    return (ci>=0 && rd32(S->rs[ci].rec,4)==8)? ci : -1;
}
/* a Switch with a retail one's record and no cases yet */
static uint32_t us_shell(UsCtx *c, const DmBank *S, int si){
    int k=dm_node_index(S,S->rs[si].node); if(k<0){ op_fail("%s: a Switch without elements",S->name); return 0; }
    DmModel *m=dp_model(c->p); DmBank *T=&m->b[c->b];
    uint32_t id=op_mint_res_id(c->p,c->b,0);
    DmNode *x=dm_new_node(m,T,-1); uint32_t xu=x->uid; x->et=S->nd[k].et; x->stride=S->nd[k].stride;
    DmRes *r=dm_new_res(m,T,-1); memcpy(r->rec,S->rs[si].rec,DM_S2); wr32(r->rec,0,id); r->node=xu;
    return r->uid;
}
static void us_add_case(UsCtx *c, uint32_t sw, uint32_t target, int v){
    DmBank *T=&dp_model(c->p)->b[c->b]; DmRes *s=&T->rs[dm_res_index(T,sw)];
    uint8_t el[16]={0}; int k=dm_elem_count(T,s);
    dm_elem_insert(T,s,k,el,target); dm_elem_set_value(T,s,k,(uint32_t)v);
}
static uint32_t us_copy(UsCtx *c, UsSrc *s, int si){
    g_donor_path=s->path;
    return import_rec(c->p,c->b,s->m,&s->m->b[s->db],si,0,s->map,&s->nm,0);
}
/* both move families use the same snow takes: one copy each, shared */
static uint32_t us_snow(UsCtx *c, int k){
    if(c->snow[k]) return c->snow[k];
    uint32_t refs[8]; int n=0;
    char tmp[1800]; snprintf(tmp,sizeof tmp,"%s.import.wav",dp_path(c->p));
    size_t L=strlen(US_SNOW[k].prefix);
    for(int i=0;i<SNOW_NASSETS && n<8;i++){
        if(strncmp(SNOW_ASSETS[i].nick,US_SNOW[k].prefix,L)) continue;
        FILE *f=fopen(tmp,"wb");
        int bad= !f || fwrite(SNOW_ASSETS[i].data,1,(size_t)SNOW_ASSETS[i].len,f)!=(size_t)SNOW_ASSETS[i].len;
        if(f) fclose(f);
        char nick[48]; snprintf(nick,sizeof nick,"%s",SNOW_ASSETS[i].nick); { char *d=strrchr(nick,'.'); if(d) *d=0; }
        int rc= bad? op_fail("cannot write %s",tmp) : op_add_sample_in(c->p,c->b,0,tmp,nick,&refs[n]);
        remove(tmp);
        if(rc) return 0;
        DmBank *T=&dp_model(c->p)->b[c->b]; wr32(T->rs[dm_res_index(T,refs[n])].rec,0x18,US_BETA_LEVEL);
        n++;
    }
    if(n!=US_SNOW[k].n){ op_fail("assets_snow.h holds %d %s take(s), %d expected",n,US_SNOW[k].prefix,US_SNOW[k].n); return 0; }
    uint32_t out=refs[0];
    if(n>1){ char nick[16]; snprintf(nick,sizeof nick,"%.6s",US_SNOW[k].prefix);
        if(op_add_pool_in(c->p,c->b,10,0,nick,refs,n,&out)) return 0; }
    return c->snow[k]=out;
}
static int us_build(UsCtx *c, const int *have, int fence){
    for(int f=0;f<3;f++){
        if(have[f]) continue;
        const UsTier *tt=US_FAM[f].t;
        UsSrc *s0=us_src(c,US_BANK[0]); if(!s0) return 1;
        const DmBank *S0=&s0->m->b[s0->db];
        int ev=-1, r0=us_root(c,S0,f,&ev); if(r0<0) return 1;
        uint32_t root= f<2? us_shell(c,S0,r0) : 0; if(f<2 && !root) return 1;
        uint32_t built[10][26]; memset(built,0,sizeof built);
        for(int t=0;t<US_FAM[f].nt;t++){
            const UsTier *row=&tt[t];
            uint32_t sw=0;
            for(int i=0;i<US_NBANK && !sw;i++){
                UsSrc *s=us_src(c,US_BANK[i]); if(!s) return 1;
                const DmBank *S=&s->m->b[s->db];
                int r=us_root(c,S,f,NULL), si= r<0? -1 : us_tier(S,r,row->tier);
                if(si>=0 && !(sw=us_shell(c,S,si))) return 1;
            }
            if(!sw) return op_fail("no source map has %s tier %d",SURF_FAM[f]+12,row->tier);
            for(int v=0;v<26;v++){
                const UsCase *k=&row->c[v]; uint32_t tgt=0;
                if(k->how==US_NO) continue;
                if(k->how==US_SH){ tgt=built[k->tier+1][k->surf]; if(!tgt) return op_fail("%s tier %d case %d shares a case not made yet",SURF_FAM[f]+12,row->tier,v); }
                else if(k->how==US_SN) tgt=us_snow(c,k->src);
                else {
                    UsSrc *s=us_src(c,US_BANK[k->src]); if(!s) return 1;
                    const DmBank *S=&s->m->b[s->db];
                    int r=us_root(c,S,f,NULL), ts= r<0? -1 : us_tier(S,r,k->tier), ci= ts<0? -1 : us_case(S,ts,k->surf,0);
                    if(ci<0) return op_fail("%s has no %s case %d at tier %d",S->name,SURF_FAM[f]+12,k->surf,k->tier);
                    tgt=us_copy(c,s,ci);
                }
                if(!tgt) return 1;
                us_add_case(c,sw,tgt,v);
                built[row->tier+1][v]=tgt;
            }
            if(f<2) us_add_case(c,root,sw,row->tier); else root=sw;
        }
        /* the Play: a retail family event's record under the _Custom id */
        DmModel *m=dp_model(c->p); DmBank *T=&m->b[c->b];
        DmEvent *e=dm_new_event(m,T,-1); uint32_t eu=e->uid;
        *e=S0->ev[ev]; e->uid=eu; wr32(e->rec,0,US_FAM[f].id); e->a.uid=root;
    }
    /* the fence ricochet is one fixed-name event, the same four takes in every retail map */
    if(!fence){
        UsSrc *s=us_src(c,US_BANK[0]); if(!s) return 1;
        uint32_t id=US_FENCE;
        if(op_graft_in(c->p,c->b,s->m,s->db,&id,1,NULL,NULL,0,NULL)) return 1;
    }
    return 0;
}
int op_surface_universal(DareProj *p, int b, const char *sounds_dir, int *out_res){
    if(out_res) *out_res=0;
    if(op_ct_refuse(p)) return 1;
    DmBank *T; if(op_bank(p,b,&T)) return 1;
    if(dp_nsym(p)<=0) return op_fail("the project has no UAX names");
    const char *sd= sounds_dir && *sounds_dir? sounds_dir : dp_uax_dir(p);
    if(!sd || !*sd) return op_fail("no Sounds folder to build the surface set from");
    /* what the map already holds stays as it is */
    int have[3], all=1; for(int f=0;f<3;f++){ have[f]= op_ev_by_id(T,US_FAM[f].id)>=0; all&=have[f]; }
    const int fence= op_ev_by_id(T,US_FENCE)>=0;
    if(all && fence) return op_fail("this sound map already answers every surface");
    UsCtx *c=(UsCtx*)calloc(1,sizeof(UsCtx)); if(!c) return op_fail("out of memory");
    c->p=p; c->b=b; c->sounds=sd; c->sep= strchr(sd,'\\')? '\\' : '/';
    int nrs0=T->nrs;
    dp_step(p,"Universal surfaces"); dp_touch(p,b);
    int rc=us_build(c,have,fence);
    for(int i=0;i<c->ns;i++) free(c->s[i].map);
    for(int k=0;k<c->nmod;k++) dm_free(c->mod[k]);
    free(c);
    g_donor_path=NULL;
    if(rc){ char e[600]; snprintf(e,sizeof e,"%s",op_error()); dp_cancel(p); return op_fail("%s",e); }
    T=&dp_model(p)->b[b];
    int nres=T->nrs-nrs0, ns=0; uint64_t bytes=0;
    for(int i=nrs0;i<T->nrs;i++) if(T->rs[i].inl){ ns++; bytes+=T->rs[i].body.n; }
    dare_log(DARE_LOG_INFO,"surfaces: %s: Plays 0x%08x/%08x/%08x, %d resource(s), %d sample(s), %llu bytes of audio\n",
             T->name,US_FAM[0].id,US_FAM[1].id,US_FAM[2].id,nres,ns,(unsigned long long)bytes);
    if(out_res) *out_res=nres;
    dp_commit(p); return 0;
}
