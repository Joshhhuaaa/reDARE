/* The .redare project file: SQLite, one file. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dare.h"
#include "proj.h"
#include "sqlite3.h"
#ifndef _WIN32
#include <dirent.h>
#include <strings.h>
#endif
#ifdef _WIN32
#define SEP '\\'
#else
#define SEP '/'
#endif

#define FORMAT_VERSION 1
#define UNDO_DEPTH 200

typedef struct { uint32_t id; char *name; } Sym;
typedef struct { int bank; uint8_t *st; uint32_t n; } Snap;
typedef struct { char label[96]; int full; Snap *s; int ns; uint8_t *ckv; uint32_t nckv; } Step;

struct DareProj {
    char     path[1600], source[260], srcpath[1600], uax[1600], err[600];
    sqlite3 *db;
    DmModel *m;
    Sym     *sym; int nsym;
    Step    *undo; int nundo, ucap;
    Step    *redo; int nredo, rcap;
    Step     cur; int open;
    int      dirty, full_dirty, undo_dirty;
    int      nxfiles;                 /* external files the last export wrote (replaced Samples) */
};

static int fail(DareProj *p, const char *what){
    snprintf(p->err,sizeof p->err,"%s: %s",what,p->db? sqlite3_errmsg(p->db) : "no database");
    return 1;
}
static int exec(DareProj *p, const char *sql){
    char *e=NULL;
    if(sqlite3_exec(p->db,sql,NULL,NULL,&e)!=SQLITE_OK){ snprintf(p->err,sizeof p->err,"%s",e? e : "sqlite"); sqlite3_free(e); return 1; }
    return 0;
}

static int cmp_sym(const void *a, const void *b){
    uint32_t x=((const Sym*)a)->id, y=((const Sym*)b)->id; return x<y?-1:x>y;
}
static void sym_free(DareProj *p){ for(int i=0;i<p->nsym;i++) free(p->sym[i].name); free(p->sym); p->sym=NULL; p->nsym=0; }
static void sym_add(DareProj *p, uint32_t id, const char *name, int *cap){
    if(p->nsym>=*cap){ *cap=*cap? *cap*2 : 1024; p->sym=(Sym*)realloc(p->sym,(size_t)*cap*sizeof(Sym)); }
    p->sym[p->nsym].id=id; p->sym[p->nsym].name=strdup(name); p->nsym++;
}
static int sym_from_uax(DareProj *p, const char *dir){
    DareUax *x=dare_uax_open(dir); if(!x) return 1;
    sym_free(p); int cap=0;
    for(int i=0;i<dare_uax_count(x);i++){ uint32_t id; const char *nm=dare_uax_at(x,i,&id); if(nm) sym_add(p,id,nm,&cap); }
    dare_uax_close(x);
    qsort(p->sym,(size_t)p->nsym,sizeof(Sym),cmp_sym);   /* stable enough: equal ids keep no order, lookups take the first */
    return 0;
}
static int sym_save(DareProj *p){
    if(exec(p,"DELETE FROM sym")) return 1;
    sqlite3_stmt *st; if(sqlite3_prepare_v2(p->db,"INSERT INTO sym(id,name) VALUES(?,?)",-1,&st,NULL)) return fail(p,"names");
    for(int i=0;i<p->nsym;i++){ sqlite3_bind_int64(st,1,p->sym[i].id); sqlite3_bind_text(st,2,p->sym[i].name,-1,SQLITE_STATIC);
        if(sqlite3_step(st)!=SQLITE_DONE){ sqlite3_finalize(st); return fail(p,"names"); } sqlite3_reset(st); }
    sqlite3_finalize(st); return 0;
}

int dp_nsym(const DareProj *p){ return p? p->nsym : 0; }
const char* dp_sym_at(const DareProj *p, int i, uint32_t *id){ if(!p||i<0||i>=p->nsym) return NULL; if(id) *id=p->sym[i].id; return p->sym[i].name; }
const char* dp_event_name(const DareProj *p, uint32_t id){
    if(!p) return NULL;
    int lo=0, hi=p->nsym-1, hit=-1;
    while(lo<=hi){ int mid=(lo+hi)/2; if(p->sym[mid].id>=id){ if(p->sym[mid].id==id) hit=mid; hi=mid-1; } else lo=mid+1; }
    return hit>=0? p->sym[hit].name : NULL;
}
/* an id several packages export (the custom-map band binds the same ids from several maps):
 * the one whose package shares the most leading characters with hint, the bank name */
const char* dp_event_name_hint(const DareProj *p, uint32_t id, const char *hint){
    if(!p) return NULL;
    int lo=0, hi=p->nsym-1, at=-1;
    while(lo<=hi){ int mid=(lo+hi)/2; if(p->sym[mid].id>=id){ if(p->sym[mid].id==id) at=mid; hi=mid-1; } else lo=mid+1; }
    if(at<0) return NULL;
    const char *best=p->sym[at].name; int bl=-1;
    for(int i=at;i<p->nsym && p->sym[i].id==id;i++){
        const char *nm=p->sym[i].name; int L=0;
        if(hint) while(hint[L] && nm[L] && nm[L]!='.' && (hint[L]|32)==(nm[L]|32)) L++;
        if(L>bl){ bl=L; best=nm; }
    }
    return best;
}
/* several stems can share a package (the custom-map band): the one sharing the most leading
 * characters with hint, the bank name, wins -- 1_1_2Tbilisi picks 1_1_2Ambiance */
const char* dp_package_name(const DareProj *p, uint32_t pkg, const char *hint){
    static char out[96]; const char *best=NULL; int bl=-1, bn=0;
    if(!p) return NULL;
    int lo=0, hi=p->nsym-1, at=p->nsym;
    while(lo<=hi){ int mid=(lo+hi)/2; if((p->sym[mid].id>>16)>=pkg){ at=mid; hi=mid-1; } else lo=mid+1; }
    for(int i=at;i<p->nsym && (p->sym[i].id>>16)==pkg;i++){
        if(!p->sym[i].id) continue;   /* an UnrealEd stub has no band yet, so it names no package */
        const char *nm=p->sym[i].name, *dot=strchr(nm,'.'); int sl= dot? (int)(dot-nm) : (int)strlen(nm);
        int L=0; if(hint) while(L<sl && hint[L] && (hint[L]|32)==(nm[L]|32)) L++;
        if(L>bl){ bl=L; best=nm; bn=sl; }
    }
    if(!best) return NULL;
    snprintf(out,sizeof out,"%.*s",bn,best); return out;
}
int dp_reload_symbols(DareProj *p, const char *uax_dir){
    if(!p || !uax_dir || !*uax_dir) return 1;
    if(sym_from_uax(p,uax_dir)){ snprintf(p->err,sizeof p->err,"cannot read the UAX folder %s",uax_dir); return 1; }
    snprintf(p->uax,sizeof p->uax,"%s",uax_dir);
    if(exec(p,"BEGIN")) return 1;
    if(sym_save(p)){ exec(p,"ROLLBACK"); return 1; }
    { sqlite3_stmt *st; sqlite3_prepare_v2(p->db,"INSERT OR REPLACE INTO meta(key,value) VALUES('uax',?)",-1,&st,NULL);
      sqlite3_bind_text(st,1,p->uax,-1,SQLITE_STATIC); sqlite3_step(st); sqlite3_finalize(st); }
    return exec(p,"COMMIT");
}

static void step_free(Step *s){
    for(int i=0;i<s->ns;i++) free(s->s[i].st);
    free(s->s); free(s->ckv); memset(s,0,sizeof *s);
}
static int step_has(const Step *s, int bank){ for(int i=0;i<s->ns;i++) if(s->s[i].bank==bank) return 1; return 0; }
static void step_snap(Step *s, DmModel *m, int bank){
    s->s=(Snap*)realloc(s->s,sizeof(Snap)*(size_t)(s->ns+1));
    Snap *x=&s->s[s->ns++]; x->bank=bank; dm_bank_save(&m->b[bank],&x->st,&x->n);
}
/* every bank and the container's own state, as they stand -- except the banks this step already
 * holds, whose saved state is the one from before the step */
static void step_make_full(Step *s, DmModel *m){
    if(s->full) return;
    Step t; memset(&t,0,sizeof t);
    t.s=(Snap*)calloc((size_t)m->nb+1,sizeof(Snap));
    for(int b=0;b<m->nb;b++){
        int have=-1; for(int i=0;i<s->ns;i++) if(s->s[i].bank==b) have=i;
        if(have>=0){ t.s[t.ns++]=s->s[have]; s->s[have].st=NULL; }
        else { Snap *x=&t.s[t.ns++]; x->bank=b; dm_bank_save(&m->b[b],&x->st,&x->n); }
    }
    dm_kv_save(&m->kv,&t.ckv,&t.nckv);
    t.full=1; memcpy(t.label,s->label,sizeof t.label);
    step_free(s); *s=t;
}
/* puts the step's states back and returns the step that would undo that */
static int step_apply(DareProj *p, Step *s, Step *inv){
    DmModel *m=p->m; memset(inv,0,sizeof *inv); memcpy(inv->label,s->label,sizeof inv->label);
    if(s->full){
        inv->s=(Snap*)calloc((size_t)m->nb+1,sizeof(Snap));
        for(int b=0;b<m->nb;b++){ Snap *x=&inv->s[inv->ns++]; x->bank=b; dm_bank_save(&m->b[b],&x->st,&x->n); }
        dm_kv_save(&m->kv,&inv->ckv,&inv->nckv); inv->full=1;
        for(int b=0;b<m->nb;b++) dm_bank_clear(&m->b[b]);
        if(s->ns>m->bcap){ m->b=(DmBank*)realloc(m->b,sizeof(DmBank)*(size_t)s->ns); m->bcap=s->ns; }
        memset(m->b,0,sizeof(DmBank)*(size_t)s->ns); m->nb=s->ns;
        for(int i=0;i<s->ns;i++) if(dm_bank_restore(m,&m->b[s->s[i].bank],s->s[i].st,s->s[i].n)){ snprintf(p->err,sizeof p->err,"%s",m->err); return 1; }
        dm_kv_restore(&m->kv,s->ckv,s->nckv);
        p->full_dirty=1;
    } else {
        for(int i=0;i<s->ns;i++){ int b=s->s[i].bank; if(b<0||b>=m->nb) continue; step_snap(inv,m,b); }
        for(int i=0;i<s->ns;i++){ int b=s->s[i].bank; if(b<0||b>=m->nb) continue;
            if(dm_bank_restore(m,&m->b[b],s->s[i].st,s->s[i].n)){ snprintf(p->err,sizeof p->err,"%s",m->err); return 1; }
            m->b[b].dirty=1; }
    }
    p->dirty=1; p->undo_dirty=1; m->gen++;
    return 0;
}
static void push(Step **arr, int *n, int *cap, Step *s){
    if(*n>=UNDO_DEPTH){ step_free(&(*arr)[0]); memmove(*arr,*arr+1,sizeof(Step)*(size_t)(*n-1)); (*n)--; }
    if(*n>=*cap){ *cap=*cap? *cap*2 : 32; *arr=(Step*)realloc(*arr,sizeof(Step)*(size_t)*cap); }
    (*arr)[(*n)++]=*s; memset(s,0,sizeof *s);
}

void dp_step(DareProj *p, const char *label){
    if(!p) return;
    if(p->open) dp_commit(p);
    memset(&p->cur,0,sizeof p->cur); snprintf(p->cur.label,sizeof p->cur.label,"%s",label? label : "Edit"); p->open=1;
}
void dp_touch(DareProj *p, int bank){
    if(!p) return;
    if(!p->open) dp_step(p,"Edit");
    if(bank<0){ step_make_full(&p->cur,p->m); p->full_dirty=1; }
    else if(bank<p->m->nb){ if(!p->cur.full && !step_has(&p->cur,bank)) step_snap(&p->cur,p->m,bank); p->m->b[bank].dirty=1; }
    p->dirty=1; p->m->gen++;
}
void dp_commit(DareProj *p){
    if(!p || !p->open) return;
    p->open=0; p->m->gen++;
    if(!p->cur.full && !p->cur.ns){ step_free(&p->cur); return; }
    push(&p->undo,&p->nundo,&p->ucap,&p->cur);
    for(int i=0;i<p->nredo;i++) step_free(&p->redo[i]); p->nredo=0;
    p->undo_dirty=1;
}
void dp_cancel(DareProj *p){
    if(!p || !p->open) return;
    p->open=0; Step inv; step_apply(p,&p->cur,&inv); step_free(&inv); step_free(&p->cur);
}
int dp_undo(DareProj *p){
    if(!p || p->open || !p->nundo) return 1;
    Step s=p->undo[--p->nundo], inv;
    int rc=step_apply(p,&s,&inv); step_free(&s);
    push(&p->redo,&p->nredo,&p->rcap,&inv); return rc;
}
int dp_redo(DareProj *p){
    if(!p || p->open || !p->nredo) return 1;
    Step s=p->redo[--p->nredo], inv;
    int rc=step_apply(p,&s,&inv); step_free(&s);
    push(&p->undo,&p->nundo,&p->ucap,&inv); return rc;
}
/* a project's starting point: what was done to set it up is not an edit to undo */
void dp_clear_history(DareProj *p){
    if(!p) return;
    if(p->open) dp_commit(p);
    for(int i=0;i<p->nundo;i++) step_free(&p->undo[i]);
    for(int i=0;i<p->nredo;i++) step_free(&p->redo[i]);
    p->nundo=p->nredo=0; p->undo_dirty=1;
}
/* the last n undo steps as one: each bank keeps the oldest state any of them saved, so one Undo
 * goes back to before the first. A partial step never changes the bank list, so its banks still
 * index a later full step's states. */
static void step_fold(Step *a, Step *b){
    if(a->full){ step_free(b); return; }
    if(b->full){
        for(int i=0;i<a->ns;i++) for(int j=0;j<b->ns;j++) if(b->s[j].bank==a->s[i].bank){ free(b->s[j].st); b->s[j]=a->s[i]; a->s[i].st=NULL; break; }
        char lb[sizeof a->label]; memcpy(lb,a->label,sizeof lb);
        step_free(a); *a=*b; memset(b,0,sizeof *b); memcpy(a->label,lb,sizeof lb); return;
    }
    for(int j=0;j<b->ns;j++){
        if(step_has(a,b->s[j].bank)) continue;
        a->s=(Snap*)realloc(a->s,sizeof(Snap)*(size_t)(a->ns+1)); a->s[a->ns++]=b->s[j]; b->s[j].st=NULL;
    }
    step_free(b);
}
void dp_merge(DareProj *p, int n, const char *label){
    if(!p || p->open || n<2 || n>p->nundo) return;
    Step *a=&p->undo[p->nundo-n];
    for(int k=1;k<n;k++) step_fold(a,&p->undo[p->nundo-n+k]);
    p->nundo-=n-1;
    if(label) snprintf(a->label,sizeof a->label,"%s",label);
    p->undo_dirty=1;
}
int dp_can_undo(const DareProj *p){ return p && p->nundo>0; }
int dp_undo_depth(const DareProj *p){ return p? p->nundo : 0; }
int dp_can_redo(const DareProj *p){ return p && p->nredo>0; }
const char* dp_undo_label(const DareProj *p){ return p && p->nundo? p->undo[p->nundo-1].label : ""; }
const char* dp_redo_label(const DareProj *p){ return p && p->nredo? p->redo[p->nredo-1].label : ""; }

/* a step as bytes, for the undo table */
typedef struct { uint8_t *d; uint32_t n, cap; } Out;
static void oput(Out *o, const void *s, uint32_t k){
    if(o->n+k>o->cap){ while(o->n+k>o->cap) o->cap=o->cap? o->cap*2 : 4096; o->d=(uint8_t*)realloc(o->d,o->cap); }
    memcpy(o->d+o->n,s,k); o->n+=k;
}
static void o32(Out *o, uint32_t v){ uint8_t t[4]; dm_wr(t,0,v); oput(o,t,4); }
static void step_pack(const Step *s, Out *o){
    o32(o,(uint32_t)s->full); o32(o,(uint32_t)s->ns);
    for(int i=0;i<s->ns;i++){ o32(o,(uint32_t)s->s[i].bank); o32(o,s->s[i].n); oput(o,s->s[i].st,s->s[i].n); }
    o32(o,s->nckv); if(s->nckv) oput(o,s->ckv,s->nckv);
}
static int step_unpack(Step *s, const uint8_t *d, uint32_t n, const char *label){
    memset(s,0,sizeof *s); snprintf(s->label,sizeof s->label,"%s",label? label : "");
    uint32_t at=0;
    #define G32(v) do{ if(at+4>n) goto bad; (v)=dm_rd(d,at); at+=4; }while(0)
    uint32_t full, ns; G32(full); G32(ns); if(ns>100000) goto bad;
    s->full=(int)full; s->s=(Snap*)calloc((size_t)ns+1,sizeof(Snap));
    for(uint32_t i=0;i<ns;i++){ uint32_t b,k; G32(b); G32(k); if(at+k>n) goto bad;
        Snap *x=&s->s[s->ns++]; x->bank=(int)b; x->n=k; x->st=(uint8_t*)malloc(k?k:1); memcpy(x->st,d+at,k); at+=k; }
    { uint32_t k; G32(k); if(at+k>n) goto bad; if(k){ s->ckv=(uint8_t*)malloc(k); memcpy(s->ckv,d+at,k); s->nckv=k; } }
    #undef G32
    return 0;
bad:
    step_free(s); return 1;
}

static const char *SCHEMA =
    "CREATE TABLE meta(key TEXT PRIMARY KEY, value);"
    "CREATE TABLE blob(id INTEGER PRIMARY KEY, bytes BLOB NOT NULL);"
    "CREATE TABLE bank(pos INTEGER PRIMARY KEY, name TEXT, state BLOB NOT NULL);"
    "CREATE TABLE sym(id INTEGER, name TEXT);"
    "CREATE TABLE undo(kind INTEGER, seq INTEGER, label TEXT, payload BLOB, PRIMARY KEY(kind,seq));";

static int meta_set(DareProj *p, const char *key, const void *v, int n, int text){
    sqlite3_stmt *st;
    if(sqlite3_prepare_v2(p->db,"INSERT OR REPLACE INTO meta(key,value) VALUES(?,?)",-1,&st,NULL)) return fail(p,"meta");
    sqlite3_bind_text(st,1,key,-1,SQLITE_STATIC);
    if(text) sqlite3_bind_text(st,2,(const char*)v,-1,SQLITE_STATIC); else sqlite3_bind_blob(st,2,v,n,SQLITE_STATIC);
    int rc=sqlite3_step(st)==SQLITE_DONE? 0 : fail(p,"meta"); sqlite3_finalize(st); return rc;
}
static int meta_int(DareProj *p, const char *key, int64_t v){
    sqlite3_stmt *st;
    if(sqlite3_prepare_v2(p->db,"INSERT OR REPLACE INTO meta(key,value) VALUES(?,?)",-1,&st,NULL)) return fail(p,"meta");
    sqlite3_bind_text(st,1,key,-1,SQLITE_STATIC); sqlite3_bind_int64(st,2,v);
    int rc=sqlite3_step(st)==SQLITE_DONE? 0 : fail(p,"meta"); sqlite3_finalize(st); return rc;
}
/* NULL when absent; *n gets its length. The returned pointer lives until the next call. */
static const void* meta_get(DareProj *p, const char *key, int *n, sqlite3_stmt **keep){
    if(*keep){ sqlite3_finalize(*keep); *keep=NULL; }
    if(sqlite3_prepare_v2(p->db,"SELECT value FROM meta WHERE key=?",-1,keep,NULL)) return NULL;
    sqlite3_bind_text(*keep,1,key,-1,SQLITE_STATIC);
    if(sqlite3_step(*keep)!=SQLITE_ROW) return NULL;
    if(n) *n=sqlite3_column_bytes(*keep,0);
    const void *v=sqlite3_column_blob(*keep,0);
    return v? v : "";
}
static int64_t meta_geti(DareProj *p, const char *key, int64_t dflt){
    sqlite3_stmt *st; int64_t v=dflt;
    if(sqlite3_prepare_v2(p->db,"SELECT value FROM meta WHERE key=?",-1,&st,NULL)) return dflt;
    sqlite3_bind_text(st,1,key,-1,SQLITE_STATIC);
    if(sqlite3_step(st)==SQLITE_ROW) v=sqlite3_column_int64(st,0);
    sqlite3_finalize(st); return v;
}

static int save_banks(DareProj *p, int all){
    DmModel *m=p->m;
    if(all && exec(p,"DELETE FROM bank")) return 1;
    sqlite3_stmt *st;
    if(sqlite3_prepare_v2(p->db,"INSERT OR REPLACE INTO bank(pos,name,state) VALUES(?,?,?)",-1,&st,NULL)) return fail(p,"banks");
    for(int b=0;b<m->nb;b++){
        if(!all && !m->b[b].dirty) continue;
        uint8_t *d; uint32_t n; dm_bank_save(&m->b[b],&d,&n);
        sqlite3_bind_int(st,1,b); sqlite3_bind_text(st,2,m->b[b].name,-1,SQLITE_STATIC); sqlite3_bind_blob(st,3,d,(int)n,SQLITE_STATIC);
        int ok=sqlite3_step(st)==SQLITE_DONE; sqlite3_reset(st); free(d);
        if(!ok){ sqlite3_finalize(st); return fail(p,"banks"); }
    }
    sqlite3_finalize(st); return 0;
}
static int save_blobs(DareProj *p){
    DmModel *m=p->m; sqlite3_stmt *st;
    if(sqlite3_prepare_v2(p->db,"INSERT OR REPLACE INTO blob(id,bytes) VALUES(?,?)",-1,&st,NULL)) return fail(p,"blobs");
    for(int i=0;i<m->nblob;i++){
        if(m->blob[i].saved) continue;
        sqlite3_bind_int(st,1,i); sqlite3_bind_blob(st,2,m->blob[i].d,(int)m->blob[i].n,SQLITE_STATIC);
        int ok=sqlite3_step(st)==SQLITE_DONE; sqlite3_reset(st);
        if(!ok){ sqlite3_finalize(st); return fail(p,"blobs"); }
    }
    sqlite3_finalize(st); return 0;
}
static int save_undo(DareProj *p){
    if(exec(p,"DELETE FROM undo")) return 1;
    sqlite3_stmt *st;
    if(sqlite3_prepare_v2(p->db,"INSERT INTO undo(kind,seq,label,payload) VALUES(?,?,?,?)",-1,&st,NULL)) return fail(p,"undo");
    for(int k=0;k<2;k++){
        Step *arr= k? p->redo : p->undo; int n= k? p->nredo : p->nundo;
        for(int i=0;i<n;i++){
            Out o={0}; step_pack(&arr[i],&o);
            sqlite3_bind_int(st,1,k); sqlite3_bind_int(st,2,i); sqlite3_bind_text(st,3,arr[i].label,-1,SQLITE_STATIC);
            sqlite3_bind_blob(st,4,o.d,(int)o.n,SQLITE_STATIC);
            int ok=sqlite3_step(st)==SQLITE_DONE; sqlite3_reset(st); free(o.d);
            if(!ok){ sqlite3_finalize(st); return fail(p,"undo"); }
        }
    }
    sqlite3_finalize(st); return 0;
}

/* The blobs hold whole files. At save, when enough stored bytes are named by nothing (no body of a bank or
 * the history, no carried file), each such blob is rebuilt from the ranges still named; ids never change. */
typedef struct { uint32_t off, n, to; } Rng;
typedef struct { Rng *r; int n, cap; int whole; } Use;
static void use_add(Use *u, uint32_t off, uint32_t n){
    if(!n) return;
    if(u->n>=u->cap){ u->cap=u->cap? u->cap*2 : 64; u->r=(Rng*)realloc(u->r,sizeof(Rng)*(size_t)u->cap); }
    u->r[u->n].off=off; u->r[u->n].n=n; u->r[u->n].to=0; u->n++;
}
typedef struct { Use *use; int nblob; } Gc;
static void gc_body(uint8_t *w, void *ctx){
    Gc *g=(Gc*)ctx; uint32_t b=dm_rd(w,0);
    if(b<(uint32_t)g->nblob) use_add(&g->use[b],dm_rd(w,4),dm_rd(w,8));
}
static void gc_kv(Gc *g, const DmKVs *k){
    for(int i=0;i<k->n;i++) if(!strncmp(k->e[i].key,"file:",5) && k->e[i].n>=4){
        uint32_t b=dm_rd(k->e[i].v,0); if(b<(uint32_t)g->nblob) g->use[b].whole=1; }
}
static int cmp_rng(const void *a, const void *b){ uint32_t x=((const Rng*)a)->off, y=((const Rng*)b)->off; return x<y?-1:x>y; }
static const Rng* rng_find(const Use *u, uint32_t off){
    int lo=0, hi=u->n-1;
    while(lo<=hi){ int mid=(lo+hi)/2; const Rng *r=&u->r[mid];
        if(off<r->off) hi=mid-1; else if(off>=r->off+r->n) lo=mid+1; else return r; }
    return NULL;
}
static void gc_move(uint8_t *w, void *ctx){
    Gc *g=(Gc*)ctx; uint32_t b=dm_rd(w,0);
    if(b>=(uint32_t)g->nblob || g->use[b].whole || !g->use[b].r) return;
    const Rng *r=rng_find(&g->use[b],dm_rd(w,4)); if(r) dm_wr(w,4,r->to+(dm_rd(w,4)-r->off));
}
static void gc_steps(Gc *g, Step *arr, int n, void (*fn)(uint8_t*,void*)){
    for(int i=0;i<n;i++){ Step *s=&arr[i];
        for(int k=0;k<s->ns;k++) if(s->s[k].st) dm_state_bodies(s->s[k].st,s->s[k].n,fn,g);
        if(fn==gc_body && s->full && s->ckv){ DmKVs t={0}; if(!dm_kv_restore(&t,s->ckv,s->nckv)) gc_kv(g,&t); dm_kv_clear(&t); } }
}
static int64_t pragma_int(DareProj *p, const char *sql){
    sqlite3_stmt *st; int64_t v=0;
    if(sqlite3_prepare_v2(p->db,sql,-1,&st,NULL)!=SQLITE_OK) return 0;
    if(sqlite3_step(st)==SQLITE_ROW) v=sqlite3_column_int64(st,0);
    sqlite3_finalize(st); return v;
}
/* returns 1 when it moved anything (the caller then rewrites every bank, the history and the file) */
static int compact(DareProj *p){
    DmModel *m=p->m; if(m->nblob<=0) return 0;
    Gc g={ (Use*)calloc((size_t)m->nblob,sizeof(Use)), m->nblob };
    for(int b=0;b<m->nb;b++) for(int i=0;i<m->b[b].nrs;i++){ const DmRes *r=&m->b[b].rs[i];
        if(r->body.blob<(uint32_t)m->nblob) use_add(&g.use[r->body.blob],r->body.off,r->body.n); }
    gc_kv(&g,&m->kv);
    gc_steps(&g,p->undo,p->nundo,gc_body); gc_steps(&g,p->redo,p->nredo,gc_body);
    /* merge each blob's ranges and measure what it would keep */
    uint64_t total=0, kept=0;
    for(int b=0;b<m->nblob;b++){ Use *u=&g.use[b]; total+=m->blob[b].n;
        if(u->whole){ kept+=m->blob[b].n; continue; }
        if(u->n){ qsort(u->r,(size_t)u->n,sizeof(Rng),cmp_rng);
            int k=0; for(int i=1;i<u->n;i++){ Rng *c=&u->r[k], *x=&u->r[i];
                if(x->off<=c->off+c->n){ uint32_t e=x->off+x->n; if(e>c->off+c->n) c->n=e-c->off; } else u->r[++k]=*x; }
            u->n=k+1; }
        for(int i=0;i<u->n;i++) kept+=u->r[i].n; }
    /* worth a rewrite only when a real share of the file is dead: a whole-container project's
     * records and headers (named by no body) stay, a three-of-26-bank one sheds the rest */
    int moved=0;
    if(total-kept>=(1u<<20) && (total-kept)*10>=total){
        for(int b=0;b<m->nblob;b++){ Use *u=&g.use[b]; DmBlob *x=&m->blob[b];
            if(u->whole) continue;
            uint64_t k=0; for(int i=0;i<u->n;i++) k+=u->r[i].n;
            if(k+(64u<<10)>x->n && k) { free(u->r); u->r=NULL; u->n=0; continue; }   /* not worth moving */
            uint8_t *nd=(uint8_t*)malloc(k? (size_t)k : 1); uint32_t at=0;
            for(int i=0;i<u->n;i++){ Rng *r=&u->r[i]; if(r->off+r->n>x->n) r->n= r->off<x->n? x->n-r->off : 0;
                memcpy(nd+at,x->d+r->off,r->n); r->to=at; at+=r->n; }
            free(x->d); x->d=nd; x->n=at; x->saved=0; moved=1;
            if(!u->r){ u->r=(Rng*)malloc(sizeof(Rng)); u->cap=1; u->n=0; }   /* named by nothing: emptied */
        }
        if(moved){
            for(int b=0;b<m->nb;b++) for(int i=0;i<m->b[b].nrs;i++){ DmRes *r=&m->b[b].rs[i];
                uint8_t w[12]; dm_wr(w,0,r->body.blob); dm_wr(w,4,r->body.off); dm_wr(w,8,r->body.n); gc_move(w,&g); r->body.off=dm_rd(w,4); }
            gc_steps(&g,p->undo,p->nundo,gc_move); gc_steps(&g,p->redo,p->nredo,gc_move);
            m->gen++;
            dare_log(DARE_LOG_INFO,"project: %.1f MB of %.1f MB stored was named by nothing -- left out\n",(double)(total-kept)/1048576.0,(double)total/1048576.0);
        }
    }
    for(int b=0;b<m->nblob;b++) free(g.use[b].r);
    free(g.use);
    return moved;
}

int dp_save(DareProj *p){
    if(!p) return 1;
    if(p->open) dp_commit(p);
    DmModel *m=p->m;
    const int compacted=compact(p);
    if(compacted){ p->full_dirty=1; p->undo_dirty=1; }
    if(exec(p,"BEGIN")) return 1;
    int rc=0;
    rc|=meta_int(p,"version",FORMAT_VERSION);
    rc|=meta_set(p,"source",p->source,0,1);
    rc|=meta_set(p,"source_path",p->srcpath,0,1);
    rc|=meta_set(p,"uax",p->uax,0,1);
    rc|=meta_int(p,"lm",m->lm); rc|=meta_int(p,"xbox",m->xbox); rc|=meta_int(p,"magic",m->magic); rc|=meta_int(p,"descOff",m->descOff);
    rc|=meta_int(p,"next_uid",m->next_uid);
    rc|=meta_set(p,"pre",m->pre,(int)m->npre,0);
    { uint8_t *k; uint32_t kn; dm_kv_save(&m->kv,&k,&kn); rc|=meta_set(p,"kv",k,(int)kn,0); free(k); }
    if(!rc) rc=save_blobs(p);
    if(!rc) rc=save_banks(p,p->full_dirty);
    if(!rc && p->undo_dirty) rc=save_undo(p);
    if(rc){ char e[600]; snprintf(e,sizeof e,"%s",p->err); exec(p,"ROLLBACK"); snprintf(p->err,sizeof p->err,"%s",e); return 1; }
    if(exec(p,"COMMIT")) return 1;
    for(int i=0;i<m->nblob;i++) m->blob[i].saved=1;
    for(int b=0;b<m->nb;b++) m->b[b].dirty=0;
    p->dirty=p->full_dirty=p->undo_dirty=0;
    /* the freed pages only leave the file when it is rebuilt: after a compaction, or once a quarter
     * of the file is free pages (a project made of a few banks drops the others' saved states) */
    int vac=compacted;
    if(!vac){ int64_t fr=pragma_int(p,"PRAGMA freelist_count"), pc=pragma_int(p,"PRAGMA page_count");
        vac= fr>=256 && fr*4>=pc; }
    if(vac && exec(p,"VACUUM")) return 1;
    return 0;
}

/* the project, saved, copied to another file and carried on there */
int dp_save_as(DareProj *p, const char *path){
    if(!p || !path || !*path) return 1;
    if(dp_save(p)) return 1;
    remove(path);
    sqlite3 *nd=NULL;
    if(sqlite3_open_v2(path,&nd,SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE,NULL)!=SQLITE_OK){ snprintf(p->err,sizeof p->err,"cannot create %s",path); if(nd) sqlite3_close(nd); return 1; }
    sqlite3_backup *bk=sqlite3_backup_init(nd,"main",p->db,"main");
    int rc= bk? sqlite3_backup_step(bk,-1) : SQLITE_ERROR; if(bk) sqlite3_backup_finish(bk);
    if(rc!=SQLITE_DONE){ snprintf(p->err,sizeof p->err,"cannot write %s: %s",path,sqlite3_errmsg(nd)); sqlite3_close(nd); remove(path); return 1; }
    sqlite3_close(p->db); p->db=nd; snprintf(p->path,sizeof p->path,"%s",path);
    return 0;
}

static DareProj* proj_new(const char *path){
    DareProj *p=(DareProj*)calloc(1,sizeof *p);
    snprintf(p->path,sizeof p->path,"%s",path);
    return p;
}
static void err_out(DareProj *p, char *err, int cap){ if(err && cap>0) snprintf(err,(size_t)cap,"%s",p->err); }

DareProj* dp_create(const char *container, const char *uax_dir, const char *path, char *err, int errcap){
    DareProj *p=proj_new(path);
    p->m=dm_load(container);
    if(p->m->err[0]){ snprintf(p->err,sizeof p->err,"%s: %s",container,p->m->err); err_out(p,err,errcap); dp_close(p); return NULL; }
    const char *bs=strrchr(container,'/'), *bs2=strrchr(container,'\\'); if(bs2>bs) bs=bs2;
    snprintf(p->source,sizeof p->source,"%s",bs? bs+1 : container);
    snprintf(p->srcpath,sizeof p->srcpath,"%s",container);
    if(uax_dir && *uax_dir){ if(!sym_from_uax(p,uax_dir)) snprintf(p->uax,sizeof p->uax,"%s",uax_dir); }
    remove(path);
    if(sqlite3_open_v2(path,&p->db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE,NULL)!=SQLITE_OK){ fail(p,path); err_out(p,err,errcap); dp_close(p); return NULL; }
    if(exec(p,SCHEMA) || exec(p,"BEGIN") || sym_save(p) || exec(p,"COMMIT")){ err_out(p,err,errcap); dp_close(p); remove(path); return NULL; }
    p->full_dirty=1; p->undo_dirty=1;
    if(dp_save(p)){ err_out(p,err,errcap); dp_close(p); remove(path); return NULL; }
    return p;
}

DareProj* dp_open(const char *path, char *err, int errcap){
    DareProj *p=proj_new(path);
    if(sqlite3_open_v2(path,&p->db,SQLITE_OPEN_READWRITE,NULL)!=SQLITE_OK){ fail(p,path); err_out(p,err,errcap); dp_close(p); return NULL; }
    int64_t ver=meta_geti(p,"version",0);
    if(ver!=FORMAT_VERSION){ snprintf(p->err,sizeof p->err,"%s is not a reDARE project this build reads (format %lld)",path,(long long)ver); err_out(p,err,errcap); dp_close(p); return NULL; }
    DmModel *m=(DmModel*)calloc(1,sizeof *m); p->m=m;
    sqlite3_stmt *keep=NULL; int n=0; const void *v;
    if((v=meta_get(p,"source",&n,&keep))) snprintf(p->source,sizeof p->source,"%.*s",n,(const char*)v);
    if((v=meta_get(p,"uax",&n,&keep))) snprintf(p->uax,sizeof p->uax,"%.*s",n,(const char*)v);
    if((v=meta_get(p,"source_path",&n,&keep))) snprintf(p->srcpath,sizeof p->srcpath,"%.*s",n,(const char*)v);
    if((v=meta_get(p,"pre",&n,&keep))){ m->npre=(uint32_t)n; m->pre=(uint8_t*)malloc((size_t)n+1); memcpy(m->pre,v,(size_t)n); }
    if((v=meta_get(p,"kv",&n,&keep))) dm_kv_restore(&m->kv,(const uint8_t*)v,(uint32_t)n);
    if(keep) sqlite3_finalize(keep);
    m->lm=(int)meta_geti(p,"lm",0); m->xbox=(int)meta_geti(p,"xbox",0); m->magic=(uint32_t)meta_geti(p,"magic",7); m->descOff=(uint32_t)meta_geti(p,"descOff",12);
    m->dialect= m->magic==DM_CT_MAGIC? DM_SCCT : m->magic==DM_DA2X_MAGIC? DM_SCDA2X : DM_SC1;
    m->next_uid=(uint32_t)meta_geti(p,"next_uid",1);
    /* the blobs, read straight into their buffers */
    {   sqlite3_stmt *st; int64_t maxid=-1;
        if(sqlite3_prepare_v2(p->db,"SELECT max(id) FROM blob",-1,&st,NULL)==SQLITE_OK && sqlite3_step(st)==SQLITE_ROW) maxid=sqlite3_column_int64(st,0);
        sqlite3_finalize(st);
        m->blob=(DmBlob*)calloc((size_t)(maxid+2),sizeof(DmBlob)); m->blobcap=(int)maxid+2; m->nblob=(int)maxid+1;
        for(int64_t i=0;i<=maxid;i++){
            sqlite3_blob *bl;
            if(sqlite3_blob_open(p->db,"main","blob","bytes",i,0,&bl)!=SQLITE_OK) continue;
            int bn=sqlite3_blob_bytes(bl); m->blob[i].d=(uint8_t*)malloc((size_t)bn+1); m->blob[i].n=(uint32_t)bn; m->blob[i].saved=1;
            if(sqlite3_blob_read(bl,m->blob[i].d,bn,0)!=SQLITE_OK){ sqlite3_blob_close(bl); fail(p,"blob"); err_out(p,err,errcap); dp_close(p); return NULL; }
            sqlite3_blob_close(bl);
        }
    }
    {   sqlite3_stmt *st;
        if(sqlite3_prepare_v2(p->db,"SELECT pos,state FROM bank ORDER BY pos",-1,&st,NULL)){ fail(p,"banks"); err_out(p,err,errcap); dp_close(p); return NULL; }
        while(sqlite3_step(st)==SQLITE_ROW){
            if(m->nb>=m->bcap){ m->bcap=m->bcap? m->bcap*2 : 32; m->b=(DmBank*)realloc(m->b,sizeof(DmBank)*(size_t)m->bcap); }
            DmBank *B=&m->b[m->nb++]; memset(B,0,sizeof *B);
            if(dm_bank_restore(m,B,(const uint8_t*)sqlite3_column_blob(st,1),(uint32_t)sqlite3_column_bytes(st,1))){
                snprintf(p->err,sizeof p->err,"%s",m->err); sqlite3_finalize(st); err_out(p,err,errcap); dp_close(p); return NULL; }
        }
        sqlite3_finalize(st);
    }
    {   sqlite3_stmt *st; int cap=0;
        if(sqlite3_prepare_v2(p->db,"SELECT id,name FROM sym",-1,&st,NULL)==SQLITE_OK){
            while(sqlite3_step(st)==SQLITE_ROW) sym_add(p,(uint32_t)sqlite3_column_int64(st,0),(const char*)sqlite3_column_text(st,1),&cap);
            sqlite3_finalize(st); }
        qsort(p->sym,(size_t)p->nsym,sizeof(Sym),cmp_sym);
    }
    {   sqlite3_stmt *st;
        if(sqlite3_prepare_v2(p->db,"SELECT kind,label,payload FROM undo ORDER BY kind,seq",-1,&st,NULL)==SQLITE_OK){
            while(sqlite3_step(st)==SQLITE_ROW){
                Step s; if(step_unpack(&s,(const uint8_t*)sqlite3_column_blob(st,2),(uint32_t)sqlite3_column_bytes(st,2),(const char*)sqlite3_column_text(st,1))) continue;
                if(sqlite3_column_int(st,0)) push(&p->redo,&p->nredo,&p->rcap,&s); else push(&p->undo,&p->nundo,&p->ucap,&s);
            }
            sqlite3_finalize(st); }
    }
    if(!m->nb){ snprintf(p->err,sizeof p->err,"%s holds no banks",path); err_out(p,err,errcap); dp_close(p); return NULL; }
    return p;
}

void dp_close(DareProj *p){
    if(!p) return;
    if(p->open) step_free(&p->cur);
    for(int i=0;i<p->nundo;i++) step_free(&p->undo[i]);
    for(int i=0;i<p->nredo;i++) step_free(&p->redo[i]);
    free(p->undo); free(p->redo);
    sym_free(p);
    if(p->db) sqlite3_close(p->db);
    dm_free(p->m); free(p);
}

DmModel*    dp_model(DareProj *p){ return p? p->m : NULL; }
const char* dp_path(const DareProj *p){ return p? p->path : ""; }
const char* dp_source_name(const DareProj *p){ return p? p->source : ""; }
const char* dp_uax_dir(const DareProj *p){ return p? p->uax : ""; }
const char* dp_source_path(const DareProj *p){ return p? p->srcpath : ""; }
const char* dp_error(const DareProj *p){ return p? p->err : ""; }
int dp_export_files(const DareProj *p){ return p? p->nxfiles : 0; }
int         dp_dirty(const DareProj *p){ return p && (p->dirty || p->open); }

/* CT / DA: a replaced external Sample's audio is appended to a copy of the file it names (DA on 0x800, CT on 4),
 * written beside the export; the original stays untouched for every other record that reads it. */
typedef struct { char name[128]; uint8_t *d; size_t n; } ExtOut;
static void ext_name(const DmBank *B, const DmRes *r, char *out, int cap){
    out[0]=0; if(!r->snode) return;
    int k=dm_node_index(B,r->snode); if(k<0) return;
    const DmNode *x=&B->nd[k]; int i=0;
    for(;i<cap-1 && (uint32_t)i<x->n;i++){ char c=(char)x->bytes[i]; if(!c) break; out[i]=c; }
    out[i]=0; while(i>0 && out[i-1]==' ') out[--i]=0;
}
static int ext_prepare(DareProj *p, ExtOut **out, int *nout){
    DmModel *m=p->m; *out=NULL; *nout=0;
    if(m->dialect==DM_SC1) return 0;
    const size_t A= m->dialect==DM_SCDA2X? 0x800 : 4;
    ExtOut *x=NULL; int nx=0;
    for(int b=0;b<m->nb;b++) for(int i=0;i<m->b[b].nrs;i++){
        DmRes *r=&m->b[b].rs[i];
        if(r->inl || !r->body.n || dm_rd(r->rec,4)!=1) continue;
        char nm[128]; ext_name(&m->b[b],r,nm,sizeof nm);
        if(!nm[0]){ snprintf(p->err,sizeof p->err,"bank %s: a replaced Sample names no file",m->b[b].name); goto fail; }
        int k=-1; for(int j=0;j<nx;j++) if(!strcasecmp(x[j].name,nm)) k=j;
        if(k<0){
            ExtOut *g=(ExtOut*)realloc(x,sizeof(ExtOut)*(size_t)(nx+1)); if(!g) goto fail; x=g; k=nx++;
            memset(&x[k],0,sizeof x[k]); snprintf(x[k].name,sizeof x[k].name,"%s",nm);
            /* a file the project started (op_ct_move_audio) is its audio alone, never a copy of an
             * earlier export of itself */
            char key[160]; snprintf(key,sizeof key,"newfile:%s",nm); uint32_t kn=0;
            long on=0; int own=0; uint8_t *o= dm_kv_get(&m->kv,key,&kn)? (uint8_t*)"" : dp_file(p,nm,&on,&own);
            if(!o){ snprintf(p->err,sizeof p->err,"the replaced Samples are written into a copy of %s, which is not beside the source container or in the UAX folder",nm); goto fail; }
            size_t base=((size_t)on+A-1)/A*A;
            x[k].d=(uint8_t*)calloc(base? base : 1,1); if(!x[k].d){ if(own) free(o); goto fail; }
            memcpy(x[k].d,o,(size_t)on); x[k].n=base; if(own) free(o);
        }
        const uint8_t *bd=dm_body(m,&r->body); if(!bd){ snprintf(p->err,sizeof p->err,"bank %s: a replaced Sample's audio is gone",m->b[b].name); goto fail; }
        size_t at=x[k].n, end=(at+r->body.n+A-1)/A*A;
        uint8_t *g=(uint8_t*)realloc(x[k].d,end); if(!g) goto fail; x[k].d=g;
        memcpy(g+at,bd,r->body.n); memset(g+at+r->body.n,0,end-at-r->body.n); x[k].n=end;
        dm_wr(r->rec,0x10,(uint32_t)at);
    }
    *out=x; *nout=nx; return 0;
fail:
    for(int j=0;j<nx;j++) free(x[j].d); free(x);
    if(!p->err[0]) snprintf(p->err,sizeof p->err,"out of memory");
    return 1;
}
/* every Xbox-ADPCM inline Sample left in the project decoded to PCM, as one step */
int dp_xbox_to_pcm(DareProj *p, int *failed){
    if(failed) *failed=0;
    DmModel *m=p? p->m : NULL; if(!m) return 0;
    int any=0;
    for(int b=0;b<m->nb && !any;b++) for(int i=0;i<m->b[b].nrs && !any;i++) any=dm_sc1_is_xbox_ima(&m->b[b].rs[i]);
    if(!any){ m->xbox=0; return 0; }
    dp_step(p,"Xbox ADPCM decoded to PCM");
    for(int b=0;b<m->nb;b++){ int has=0; for(int i=0;i<m->b[b].nrs && !has;i++) has=dm_sc1_is_xbox_ima(&m->b[b].rs[i]); if(has) dp_touch(p,b); }
    int n=dm_sc1_xbox_to_pcm(m,-1,failed); m->xbox=0;
    dp_commit(p);
    return n;
}
int dp_export(DareProj *p, const char *out_path){
    if(!p) return 1;
    p->err[0]=0;
    /* Xbox ADPCM still under codec 1 (an older project) reads as PCM noise on PC: decoded first, as one undo step */
    {   int bad=0, n=dp_xbox_to_pcm(p,&bad);
        if(n||bad) dare_log(DARE_LOG_INFO,"export: %d Xbox ADPCM inline Sample(s) decoded to PCM first (one undo step)%s\n",n,bad? "; some could not be and stay as they were" : ""); }
    /* SC1: a MultiTrack whose offset is not on its segment's header in the stream file found beside
     * the container plays nothing (a theme minted against another STREAM.SS0): said, not refused */
    if(p->m->dialect==DM_SC1){
        char nm[0x19]="", cur[0x19]=""; uint8_t *sd=NULL; long sn=0; int own=0, tot=0, bad=0;
        for(int b=0;b<p->m->nb;b++) for(int i=0;i<p->m->b[b].nrs;i++){ const DmRes *r=&p->m->b[b].rs[i];
            if(dm_rd(r->rec,4)!=13) continue;
            memcpy(nm,r->rec+0x34,0x18); nm[0x18]=0;
            if(strcasecmp(nm,cur)){ if(own) free(sd); sd=NULL; own=0; snprintf(cur,sizeof cur,"%s",nm); sd=dp_file(p,nm,&sn,&own); }
            if(!sd) continue;
            long o=(long)dm_rd(r->rec,0x14); uint32_t sz=dm_rd(r->rec,0x0C); tot++;
            if(!(o>=0 && o+12<=sn && dm_rd(sd,(size_t)o)==2 && dm_rd(sd,(size_t)o+4)>=1 && dm_rd(sd,(size_t)o+4)<=4 && dm_rd(sd,(size_t)o+8)==sz && o+(long)sz<=sn)) bad++; }
        if(own) free(sd);
        if(bad) dare_log(DARE_LOG_INFO,"export: warning -- %d of %d MultiTrack(s) do not start on their segment in the stream file beside the container, so they play nothing; right-click their Theme: Import / Replace > Re-point segments at the stream file (CLI: reDARE-cli relink)\n",bad,tot);
    }
    ExtOut *xo=NULL; int nxo=0;
    if(ext_prepare(p,&xo,&nxo)) return 1;
    if(dm_write_file(p->m,out_path)){ snprintf(p->err,sizeof p->err,"%s",p->m->err); for(int j=0;j<nxo;j++) free(xo[j].d); free(xo); return 1; }
    char dir[1600]; snprintf(dir,sizeof dir,"%s",out_path);
    char *c=strrchr(dir,'/'), *c2=strrchr(dir,'\\'); if(c2>c) c=c2; if(c) c[1]=0; else dir[0]=0;
    for(int j=0;j<nxo;j++){
        char fp[1800], tp[1810]; snprintf(fp,sizeof fp,"%s%s",dir,xo[j].name); snprintf(tp,sizeof tp,"%s.part",fp);
        FILE *f=fopen(tp,"wb"); size_t w= f? fwrite(xo[j].d,1,xo[j].n,f) : 0; if(f && fclose(f)) f=NULL;
        int bad= !f || w!=xo[j].n;
        if(!bad){ remove(fp); bad= rename(tp,fp)!=0; }
        if(bad){ snprintf(p->err,sizeof p->err,"cannot write %s",fp); for(int k=0;k<nxo;k++) free(xo[k].d); free(xo); return 1; }
    }
    p->nxfiles=nxo;
    for(int j=0;j<nxo;j++) free(xo[j].d);
    free(xo);
    for(int i=0;i<p->m->kv.n;i++){
        const DmKV *e=&p->m->kv.e[i];
        if(strncmp(e->key,"file:",5) || e->n<4) continue;
        uint32_t id=dm_rd(e->v,0); if(id>=(uint32_t)p->m->nblob) continue;
        char fp[1800], tp[1810]; snprintf(fp,sizeof fp,"%s%s",dir,e->key+5); snprintf(tp,sizeof tp,"%s.part",fp);
        FILE *f=fopen(tp,"wb"); size_t w= f? fwrite(p->m->blob[id].d,1,p->m->blob[id].n,f) : 0; if(f && fclose(f)) f=NULL;
        int bad= !f || w!=p->m->blob[id].n;
        if(!bad){ remove(fp); bad= rename(tp,fp)!=0; }
        if(bad){ snprintf(p->err,sizeof p->err,"cannot write %s",fp); return 1; }
    }
    return 0;
}

static int file_kv(const DareProj *p, const char *name){
    for(int i=0;i<p->m->kv.n;i++){ const DmKV *e=&p->m->kv.e[i];
        if(!strncmp(e->key,"file:",5) && !strcasecmp(e->key+5,name) && e->n>=4 && dm_rd(e->v,0)<(uint32_t)p->m->nblob) return i; }
    return -1;
}
static uint8_t* load_file(const char *path, long *n){
    FILE *f=fopen(path,"rb"); if(!f) return NULL;
    fseek(f,0,SEEK_END); long L=ftell(f); fseek(f,0,SEEK_SET);
    uint8_t *d=(uint8_t*)malloc((size_t)(L>0?L:1)); if(!d || (L>0 && fread(d,1,(size_t)L,f)!=(size_t)L)){ fclose(f); free(d); return NULL; }
    fclose(f); *n=L; return d;
}
static uint8_t* load_near(const char *dir, const char *name, long *n){
    char p[2000]; snprintf(p,sizeof p,"%s%c%s",dir,SEP,name);
    uint8_t *d=load_file(p,n); if(d) return d;
#ifndef _WIN32
    DIR *dp=opendir(dir); if(!dp) return NULL;
    struct dirent *de;
    while((de=readdir(dp))) if(!strcasecmp(de->d_name,name)){ snprintf(p,sizeof p,"%s/%s",dir,de->d_name); d=load_file(p,n); break; }
    closedir(dp);
#endif
    return d;
}
static void dir_of(const char *path, char *out, size_t cap){
    snprintf(out,cap,"%s",path); char *c=strrchr(out,'/'), *c2=strrchr(out,'\\'); if(c2>c) c=c2;
    if(c) *c=0; else snprintf(out,cap,".");
}
int dp_has_file(const DareProj *p, const char *name){ return p && name && file_kv(p,name)>=0; }
uint8_t* dp_file(DareProj *p, const char *name, long *n, int *owned){
    *n=0; *owned=0; if(!p || !name || !*name) return NULL;
    int k=file_kv(p,name);
    if(k>=0){ uint32_t id=dm_rd(p->m->kv.e[k].v,0); *n=(long)p->m->blob[id].n; return p->m->blob[id].d; }
    char dirs[6][1700]; int nd=0;
    if(p->srcpath[0]){ dir_of(p->srcpath,dirs[nd],sizeof dirs[nd]); nd++;
        snprintf(dirs[nd],sizeof dirs[nd],"%s%c..",dirs[nd-1],SEP); nd++;
        snprintf(dirs[nd],sizeof dirs[nd],"%s%cEnglish",dirs[nd-2],SEP); nd++; }
    if(p->uax[0]){ snprintf(dirs[nd],sizeof dirs[nd],"%s",p->uax); nd++;
        snprintf(dirs[nd],sizeof dirs[nd],"%s%cEnglish",p->uax,SEP); nd++;
        /* a map folder's <lang>\MAPS.LM0 reads the stock streams of that language: Sounds\<lang> (Chaos Theory's int\) */
        if(p->srcpath[0]){ const char *f=dirs[0]+strlen(dirs[0]); while(f>dirs[0] && f[-1]!='/' && f[-1]!='\\') f--;
            snprintf(dirs[nd],sizeof dirs[nd],"%s%c%s",p->uax,SEP,f); nd++; } }
    for(int i=0;i<nd;i++){ uint8_t *d=load_near(dirs[i],name,n); if(d){ *owned=1; return d; } }
    return NULL;
}
/* Double Agent v2 Xbox: a MultiTrack's track among the mus_*.SS2 of the folders dp_file looks in */
int dp_da_mus_find(DareProj *p, int layers, uint32_t size, char *name, size_t cap, long *off){
    if(!p) return 1;
    char dirs[5][1700]; int nd=0;
    if(p->srcpath[0]){ dir_of(p->srcpath,dirs[nd],sizeof dirs[nd]); nd++;
        snprintf(dirs[nd],sizeof dirs[nd],"%s%c..",dirs[nd-1],SEP); nd++; }
    if(p->uax[0]){ snprintf(dirs[nd],sizeof dirs[nd],"%s",p->uax); nd++; }
    for(int i=0;i<nd;i++) if(!dare_da_mus_find(dirs[i],layers,size,name,cap,off)) return 0;
    return 1;
}
int dp_set_file(DareProj *p, const char *name, const uint8_t *d, long n){
    if(!p || !name || !*name || n<0) return 1;
    uint32_t id=dm_blob_add(p->m,d,(uint32_t)n);
    char key[200]; snprintf(key,sizeof key,"file:%s",name);
    int k=file_kv(p,name); if(k>=0) snprintf(key,sizeof key,"%s",p->m->kv.e[k].key);
    uint8_t v[4]; dm_wr(v,0,id);
    dm_kv_set(&p->m->kv,key,v,4); return 0;
}
