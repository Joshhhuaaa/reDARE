/* The project's tree: built from the model the way tree.c builds a container's, so the browser
 * draws a project and the container it was made from alike. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dare.h"
#include "view.h"

#define rd32 dm_rd

typedef struct {
    DareNodeKind kind;
    int  parent, bank, ri;               /* ri: resource index (leaf/node) or event index (event) */
    int  kid0, kidn, leaf0, leafn;
    uint32_t pkg;
    char *name; int own_name;
    char *file;
    int  unreached;
    char *ev_stop, *ev_go, *ev_stop_ref; int ev_xstop, ev_xgo;
} VNode;

typedef struct { char name[128]; uint8_t *d; long n; int16_t *pcm; size_t nsamp; int pch, prate, pcm_tried; int owned; } Ext;

struct DareView {
    DareProj *p;
    uint32_t gen; int built;
    VNode *nd; int nn, ncap;
    int *gl; uint32_t *gv; int gn, gcap;
    int *bnode, nb;
    int **resnode, **evnode;              /* per bank: index -> its node */
    char game[200];
    Ext ext[24]; int next;
};

static int nd_new(DareView *v, DareNodeKind k, int parent, int bank){
    if(v->nn>=v->ncap){ v->ncap=v->ncap? v->ncap*2 : 512; v->nd=(VNode*)realloc(v->nd,(size_t)v->ncap*sizeof(VNode)); }
    VNode *n=&v->nd[v->nn]; memset(n,0,sizeof *n);
    n->kind=k; n->parent=parent; n->bank=bank; n->ri=-1;
    return v->nn++;
}
static void gl_push_v(DareView *v, int x, uint32_t val){
    if(v->gn>=v->gcap){ v->gcap=v->gcap? v->gcap*2 : 2048; v->gl=(int*)realloc(v->gl,(size_t)v->gcap*sizeof(int)); v->gv=(uint32_t*)realloc(v->gv,(size_t)v->gcap*sizeof(uint32_t)); }
    v->gv[v->gn]=val; v->gl[v->gn++]=x;
}
static void gl_push(DareView *v, int x){ gl_push_v(v,x,0xFFFFFFFFu); }
static void nodes_free(DareView *v){
    for(int i=0;i<v->nn;i++){ VNode *n=&v->nd[i]; if(n->own_name) free(n->name); free(n->file); free(n->ev_stop); free(n->ev_go); free(n->ev_stop_ref); }
    free(v->nd); v->nd=NULL; v->nn=v->ncap=0;
    free(v->gl); free(v->gv); v->gl=NULL; v->gv=NULL; v->gn=v->gcap=0;
    for(int b=0;b<v->nb;b++){ free(v->resnode[b]); free(v->evnode[b]); }
    free(v->resnode); free(v->evnode); free(v->bnode); v->resnode=v->evnode=NULL; v->bnode=NULL; v->nb=0;
}

static const char* ev_name(DareView *v, const DmBank *B, uint32_t id){ return dp_event_name_hint(v->p,id,B->name); }
/* the file a sample names: SC1 keeps it in the record at +0x50; Chaos Theory points +0x54 at a
 * space-padded name in §3 (the resource's snode), and names nothing for an inline body */
static void res_file(const DmBank *B, const DmRes *r, char *out, int cap){
    int i=0;
    if(B->ct){
        out[0]=0; if(!r->snode) return;
        int k=dm_node_index(B,r->snode); if(k<0) return;
        const DmNode *x=&B->nd[k];
        for(;i<(int)x->n && i<cap-1 && i<127;i++){ char c=(char)x->bytes[i]; if(!c) break; out[i]=c; }
        while(i && (out[i-1]==' '||out[i-1]=='\t')) i--;
        out[i]=0; return;
    }
    for(;i<0x28 && i<cap-1;i++){ char c=(char)r->rec[0x50+i]; if(!c || (unsigned char)c<0x20) break; out[i]=c; } out[i]=0;
}
static int is_external(const DmBank *B, const DmRes *r){
    if(rd32(r->rec,4)!=1) return 0;
    if(B->ct) return !r->inl && r->snode;
    char f[48]; res_file(B,r,f,sizeof f); size_t L=strlen(f);
    return L>=4 && (!strcasecmp(f+L-4,".ss0")||!strcasecmp(f+L-4,".ls0")||!strcasecmp(f+L-4,".ss2")||!strcasecmp(f+L-4,".ls2"));
}
static int is_leaf_et_b(const DmBank *B, uint32_t et){ return et==1 || (!B->ct && et==13) || (B->ct==2 && et==6); }
#define is_leaf_et(et) is_leaf_et_b(B,(et))
/* a Play: SC1 fires a resource from every event but Stop / StopGo / a volume block; CT from type 1 */
static int ev_plays(const DmBank *B, const DmEvent *e){
    uint32_t t=rd32(e->rec,4);
    if(e->a.kind!=DM_REF_RES) return 0;
    return B->ct? t==1 : (t!=2 && t!=4 && t!=10);
}
static const char* pkg_stem(DareView *v, const DmBank *B, uint32_t pkg){
    const char *s=dp_package_name(v->p,pkg,B->name);
    return s;
}

/* pk: the package of the event a name came from (Chaos Theory files a package-less Sample there) */
typedef struct { char **nm; uint8_t *own; uint32_t *pk; } Names;
static int res_at(const DmBank *B, uint32_t uid){ return dm_res_index(B,uid); }

static void name_flow(const DmBank *B, Names *N){
    for(int more=1, pass=0; more && pass<16; pass++){
        more=0;
        for(int j=0;j<B->nrs;j++){
            if(!N->nm[j] || is_leaf_et(rd32(B->rs[j].rec,4))) continue;
            uint32_t u[256]; int n=dm_members(B,&B->rs[j],u,NULL,256);
            for(int k=0;k<n && k<256;k++){ int t=res_at(B,u[k]); if(t>=0 && !N->nm[t]){ N->nm[t]=N->nm[j]; N->own[t]=0; N->pk[t]=N->pk[j]; more=1; } }
        }
    }
}
static void bank_names(DareView *v, const DmBank *B, Names *N){
    /* a Play event names its target; the first in event order wins */
    for(int i=0;i<B->nev;i++){
        const DmEvent *e=&B->ev[i];
        if(rd32(e->rec,4)!=1 || e->a.kind!=DM_REF_RES) continue;
        const char *nm=ev_name(v,B,rd32(e->rec,0)); if(!nm) continue;
        int t=res_at(B,e->a.uid); if(t<0 || N->nm[t]) continue;
        N->nm[t]=strdup(nm); N->own[t]=1; N->pk[t]=rd32(e->rec,0)>>16;
    }
    name_flow(B,N);
    /* a resource nothing fires is named from what it plays */
    for(int j=0;j<B->nrs;j++){
        const DmRes *r=&B->rs[j];
        if(N->nm[j] || is_leaf_et(rd32(r->rec,4))) continue;
        uint32_t u[64]; int nm=dm_members(B,r,u,NULL,64); if(nm>64) nm=64;
        if(!nm) continue;
        uint32_t pkg=rd32(r->rec,0)>>16;
        const char *stem=pkg_stem(v,B,pkg);
        char parts[12][96]; int np=0;
        for(int k=0;k<nm && np<12;k++){
            int t=res_at(B,u[k]); if(t<0) continue;
            char part[96];
            if(N->nm[t]) snprintf(part,sizeof part,"%s",N->nm[t]);
            else {
                if(rd32(B->rs[t].rec,4)!=1 || B->ct) continue;   /* CT names no inline sample */
                res_file(B,&B->rs[t],part,sizeof part); if(!part[0]) continue;
                char *dot=strrchr(part,'.'); if(dot) *dot=0;
                char *us=strrchr(part,'_');
                if(us && us[1]){ int dig=1; for(const char *c=us+1;*c;c++) if(*c<'0'||*c>'9') dig=0; if(dig) *us=0; }
            }
            if(stem){ size_t sl=strlen(stem); if(!strncmp(part,stem,sl) && part[sl]=='.') memmove(part,part+sl+1,strlen(part+sl+1)+1); }
            int dup=0; for(int m=0;m<np && !dup;m++) dup=!strcmp(parts[m],part);
            if(!dup) snprintf(parts[np++],96,"%s",part);
        }
        if(!np) continue;
        char out[400]; int n= stem? snprintf(out,sizeof out,"%s.",stem) : snprintf(out,sizeof out,"0x%04x.",pkg);
        for(int m=0;m<np && n<(int)sizeof out-1;m++) n+=snprintf(out+n,sizeof out-(size_t)n,"%s%s",m?"+":"",parts[m]);
        N->nm[j]=strdup(out); N->own[j]=1; N->pk[j]=pkg;
    }
    name_flow(B,N);
}

/* the file a leaf takes: the record's own name for an inline body, the container's stem for an
 * external one (a scripted voice line's own number), the stream for a MultiTrack */
static char* leaf_file(const DmBank *B, const DmRes *r, const char *evname){
    char nm[128], f[128]; res_file(B,r,f,sizeof f);
    uint32_t et=rd32(r->rec,4);
    if(et==13){
        char s[25]; int i=0; for(;i<0x18;i++){ char c=(char)r->rec[0x34+i]; if(!c||(unsigned char)c<0x20||(unsigned char)c>0x7e) break; s[i]=c; } s[i]=0;
        if(i && r->rec[0x34+i]) s[0]=0;
        snprintf(nm,sizeof nm,"%s",s[0]? s : "STREAM.SS0"); char *d=strrchr(nm,'.'); if(d) *d=0; return strdup(nm);
    }
    if(!is_external(B,r)){
        if(!f[0] || B->ct) return NULL;
        uint32_t c=rd32(r->rec,0x4C);
        char stem[120]; snprintf(stem,sizeof stem,"%.119s",f); char *d=strrchr(stem,'.'); if(d) *d=0;
        snprintf(nm,sizeof nm,"%s.%s",stem, c==4? "ima" : c==2? "adp" : "wav"); return strdup(nm);
    }
    const char *dot= evname? strchr(evname,'.') : NULL;
    if(dot && evname[0]=='S' && evname[1]>='0' && evname[1]<='9' && dot-evname>5 && !strncmp(dot-5,"Voice",5) && !strncmp(dot+1,"Play_",5) && dot[6]){
        int scripted=1; for(const char *c=dot+6;*c;c++) if(!((*c>='0'&&*c<='9')||*c=='_')) scripted=0;
        if(scripted) return strdup(dot+6);
    }
    snprintf(nm,sizeof nm,"%s",f); char *d=strrchr(nm,'.'); if(d) *d=0; return strdup(nm);
}

/* a package's events: by the name after the verb, then Play / Stop / StopGo / the cues in the
 * order they act */
static VNode *g_sort_nd;
static const char* ev_base(const char *nm, int *verb){
    const char *dd=strchr(nm,'.'); const char *s= dd? dd+1 : nm;
    *verb=3;
    if(!strncmp(s,"ev_",3)){ *verb=7; return s; }
    if(!strncmp(s,"Play_",5))   { *verb=0; return s+5; }
    if(!strncmp(s,"Stop_",5))   { *verb=1; return s+5; }
    if(!strncmp(s,"StopGo_",7)) { *verb=2; return s+7; }
    if(!strncmp(s,"Init_",5))   { *verb=3; return s+5; }
    if(!strncmp(s,"VolIn_",6))  { *verb=4; return s+6; }
    if(!strncmp(s,"VolOut_",7)) { *verb=5; return s+7; }
    *verb=6;
    const char *u=strchr(s,'_'); return u? u+1 : s;
}
static int ev_order(const void *A, const void *B){
    const VNode *x=&g_sort_nd[*(const int*)A], *y=&g_sort_nd[*(const int*)B];
    int vx,vy; const char *bx=ev_base(x->name,&vx), *by=ev_base(y->name,&vy);
    if((vx==7)!=(vy==7)) return vx==7? 1 : -1;
    int c=strcasecmp(bx,by); if(c) return c;
    if(vx!=vy) return vx<vy? -1 : 1;
    return x->ri<y->ri? -1 : x->ri>y->ri;
}

static void build(DareView *v){
    nodes_free(v);
    DmModel *m=dp_model(v->p);
    int root=nd_new(v,DN_PROJECT,-1,-1);
    v->nb=m->nb;
    v->bnode=(int*)malloc(sizeof(int)*(size_t)(m->nb+1));
    v->resnode=(int**)calloc((size_t)m->nb+1,sizeof(int*)); v->evnode=(int**)calloc((size_t)m->nb+1,sizeof(int*));
    for(int bi=0;bi<m->nb;bi++) v->bnode[bi]=nd_new(v,DN_BANK,root,bi);
    v->nd[root].kid0=v->gn; for(int bi=0;bi<m->nb;bi++) gl_push(v,v->bnode[bi]); v->nd[root].kidn=m->nb;
    int fx=dm_fix_bank(m);
    for(int bi=0;bi<m->nb;bi++){
        DmBank *B=&m->b[bi]; int BN=v->bnode[bi];
        v->nd[BN].name=B->name;
        int nr=B->nrs, ne=B->nev;
        Names N; N.nm=(char**)calloc((size_t)nr+1,sizeof(char*)); N.own=(uint8_t*)calloc((size_t)nr+1,1);
        N.pk=(uint32_t*)malloc(sizeof(uint32_t)*((size_t)nr+1)); for(int i=0;i<nr;i++) N.pk[i]=0xFFFFFFFFu;
        bank_names(v,B,&N);
        /* a resource's package: its Id's, or on CT (where most Samples' Ids carry none) the one
         * its name came from */
        uint32_t *rp=(uint32_t*)malloc(sizeof(uint32_t)*((size_t)nr+1));
        for(int i=0;i<nr;i++){ rp[i]=rd32(B->rs[i].rec,0)>>16; if(B->ct && !rp[i] && N.pk[i]!=0xFFFFFFFFu) rp[i]=N.pk[i]; }
        int *recnd=(int*)malloc(sizeof(int)*(size_t)(nr+1)); v->resnode[bi]=recnd;
        uint8_t *refd=(uint8_t*)calloc((size_t)nr+1,1);
        for(int i=0;i<nr;i++){
            uint32_t et=rd32(B->rs[i].rec,4);
            int n=nd_new(v, is_leaf_et(et)? DN_LEAF : DN_NODE, BN, bi);
            v->nd[n].ri=i; v->nd[n].pkg=rp[i];
            if(N.nm[i]){ v->nd[n].name=N.nm[i]; v->nd[n].own_name=N.own[i]; } else v->nd[n].name=(char*)"-";
            if(is_leaf_et(et)) v->nd[n].file=leaf_file(B,&B->rs[i],N.nm[i]);
            recnd[i]=n;
        }
        /* what the Play events reach, through every element */
        {   uint8_t *rch=(uint8_t*)calloc((size_t)nr+1,1); int *stk=(int*)malloc(sizeof(int)*(size_t)(nr*2+16)); int sp=0;
            for(int e=0;e<ne;e++){ if(!ev_plays(B,&B->ev[e])) continue;
                int r=res_at(B,B->ev[e].a.uid); if(r>=0 && !rch[r]){ rch[r]=1; stk[sp++]=r; } }
            while(sp){ int i=stk[--sp]; if(is_leaf_et(rd32(B->rs[i].rec,4))) continue;
                uint32_t u[256]; int n=dm_members(B,&B->rs[i],u,NULL,256);
                for(int k=0;k<n && k<256;k++){ int t=res_at(B,u[k]); if(t>=0 && !rch[t] && sp<nr*2+16){ rch[t]=1; stk[sp++]=t; } } }
            for(int i=0;i<nr;i++) v->nd[recnd[i]].unreached= ne>0 && !rch[i];
            free(rch); free(stk); }
        /* a resource's children: what it plays, each once; a leaf's parent is the first reaching it */
        for(int i=0;i<nr;i++){
            if(is_leaf_et(rd32(B->rs[i].rec,4))) continue;
            int Nn=recnd[i]; v->nd[Nn].kid0=v->gn; int c=0;
            uint32_t u[256], val[256]; int n=dm_members(B,&B->rs[i],u,val,256); if(n>256) n=256;
            for(int k=0;k<n;k++){
                int t=res_at(B,u[k]); if(t<0) continue;
                int seen=0; for(int q=0;q<c && !seen;q++) seen= v->gl[v->nd[Nn].kid0+q]==recnd[t];
                if(seen) continue;
                gl_push_v(v,recnd[t],val[k]); c++;
                if(!refd[t] && is_leaf_et(rd32(B->rs[t].rec,4))) v->nd[recnd[t]].parent=Nn;
                refd[t]=1;
            }
            v->nd[Nn].kidn=c;
        }
        v->nd[BN].leaf0=v->gn; int ln=0;
        for(int i=0;i<nr;i++) if(is_leaf_et(rd32(B->rs[i].rec,4))){ gl_push(v,recnd[i]); ln++; }
        v->nd[BN].leafn=ln;
        /* packages ascending: what the resources and events carry, and any declared empty */
        uint32_t decl[256]; int ndecl=0;
        { uint32_t L; const uint8_t *kv=dm_kv_get(&B->kv,"packages",&L); for(uint32_t o=0;kv && o+4<=L && ndecl<256;o+=4) decl[ndecl++]=rd32(kv,o); }
        int *groups=NULL, gcnt=0, gcap=0; uint32_t last=0; int havelast=0;
        for(;;){
            uint32_t best=0; int found=0;
            for(int i=0;i<nr;i++){ uint32_t p=rp[i]; if(havelast && p<=last) continue; if(!found||p<best){ best=p; found=1; } }
            for(int e=0;e<ne;e++){ uint32_t p=rd32(B->ev[e].rec,0)>>16; if(havelast && p<=last) continue; if(!found||p<best){ best=p; found=1; } }
            for(int k=0;k<ndecl;k++){ uint32_t p=decl[k]; if(havelast && p<=last) continue; if(!found||p<best){ best=p; found=1; } }
            if(!found) break;
            int g=nd_new(v,DN_GROUP,BN,bi);
            if(gcnt>=gcap){ gcap=gcap? gcap*2 : 32; groups=(int*)realloc(groups,(size_t)gcap*sizeof(int)); }
            groups[gcnt++]=g;
            char nm[96]; const char *stem=pkg_stem(v,B,best);
            if(stem) snprintf(nm,sizeof nm,"%s (0x%04x)",stem,best); else snprintf(nm,sizeof nm,"package 0x%04x",best);
            v->nd[g].name=strdup(nm); v->nd[g].own_name=1; v->nd[g].pkg=best;
            last=best; havelast=1;
        }
        /* the events, every kind: a Play's child is the resource it plays */
        int *evnd=(int*)malloc(sizeof(int)*(size_t)(ne+1)); v->evnode[bi]=evnd;
        uint8_t *played=(uint8_t*)calloc((size_t)nr+1,1);
        for(int e=0;e<ne;e++){
            const DmEvent *x=&B->ev[e]; uint32_t id=rd32(x->rec,0), t=rd32(x->rec,4);
            int E=nd_new(v,DN_EVENT,BN,bi); evnd[e]=E;
            v->nd[E].ri=e; v->nd[E].pkg=id>>16;
            const char *nm=ev_name(v,B,id); char tmp[32]; if(!nm){ snprintf(tmp,sizeof tmp,"ev_%08x",id); nm=tmp; }
            v->nd[E].name=strdup(nm); v->nd[E].own_name=1;
            v->nd[E].kid0=v->gn; v->nd[E].kidn=0;
            (void)t;
            if(ev_plays(B,x)){
                int r=res_at(B,x->a.uid);
                if(r>=0){ gl_push(v,recnd[r]); v->nd[E].kidn=1; played[r]=1; }
            }
        }
        /* Stop / StopGo: what they act on, by name; across banks against the namesake Play */
        const DmBank *FB= (fx>=0 && fx!=bi)? &m->b[fx] : NULL;
        for(int e=0;e<ne;e++){
            const DmEvent *x=&B->ev[e]; uint32_t t=rd32(x->rec,4);
            if(t!=2 && t!=4) continue;
            VNode *xn=&v->nd[evnd[e]];
            for(int w=0;w<(t==4?2:1);w++){
                const DmRef *r= w? &x->b : &x->a; char tn[200]="";
                if(r->kind==DM_REF_RAW && r->raw>=0xFFFFFFFEu) continue;   /* no event (a CT StopGo's empty half) */
                int cross= r->kind==DM_REF_FIXEV || (r->kind==DM_REF_RAW && B->type!=1 && (r->raw&0x80000000u) && r->raw<0xFFFFFFFEu);
                if(r->kind==DM_REF_EV){ int k=dm_ev_index(B,r->uid); if(k>=0) snprintf(tn,sizeof tn,"%s",v->nd[evnd[k]].name); }
                else if(r->kind==DM_REF_FIXEV && FB){ int k=dm_ev_index(FB,r->uid); if(k>=0){ const char *n2=ev_name(v,FB,rd32(FB->ev[k].rec,0)); if(n2) snprintf(tn,sizeof tn,"%s",n2); else snprintf(tn,sizeof tn,"event %d of the Map Fix",k); } }
                if(!tn[0]) snprintf(tn,sizeof tn, cross? "event %u of the Map Fix" : "event %u", r->raw&0x3FFFFFFFu);
                if(cross){ if(w) xn->ev_xgo=1; else xn->ev_xstop=1; }
                if(cross && !w && FB){
                    const char *self=xn->name, *dot=strchr(self,'.'); const char *ev= dot? dot+1 : self;
                    const char *base= !strncmp(ev,"StopGo_",7)? ev+7 : !strncmp(ev,"Stop_",5)? ev+5 : NULL;
                    for(int k=0;base && k<FB->nev;k++){ const char *n2=ev_name(v,FB,rd32(FB->ev[k].rec,0)); if(!n2) continue;
                        const char *d2=strchr(n2,'.'); if(!d2 || !dot || (size_t)(d2-n2)!=(size_t)(dot-self) || strncmp(n2,self,(size_t)(dot-self))) continue;
                        if(strncmp(d2+1,"Play_",5) || strcmp(d2+6,base)) continue;
                        if(strcmp(n2,tn)){ xn->ev_stop_ref=strdup(tn); snprintf(tn,sizeof tn,"%s",n2); }
                        break; }
                }
                if(w) xn->ev_go=strdup(tn); else xn->ev_stop=strdup(tn);
            }
        }
        for(int gi=0;gi<gcnt;gi++){
            int g=groups[gi]; uint32_t best=v->nd[g].pkg;
            v->nd[g].leaf0=v->gn; int c=0;
            for(int i=0;i<nr;i++) if(is_leaf_et(rd32(B->rs[i].rec,4)) && rp[i]==best){ gl_push(v,recnd[i]); c++; }
            v->nd[g].leafn=c;
            int nev=0; int *ord=(int*)malloc(sizeof(int)*(size_t)(ne+1));
            for(int e=0;e<ne;e++) if((rd32(B->ev[e].rec,0)>>16)==best){ ord[nev++]=evnd[e]; v->nd[evnd[e]].parent=g; }
            g_sort_nd=v->nd; if(nev>1) qsort(ord,(size_t)nev,sizeof(int),ev_order);
            v->nd[g].kid0=v->gn; c=0;
            for(int k=0;k<nev;k++){ gl_push(v,ord[k]); c++; }
            free(ord);
            for(int i=0;i<nr;i++) if(!is_leaf_et(rd32(B->rs[i].rec,4)) && rp[i]==best && !refd[i] && !played[i]){ gl_push(v,recnd[i]); c++; }
            for(int i=0;i<nr;i++) if(is_leaf_et(rd32(B->rs[i].rec,4)) && rp[i]==best && !refd[i] && !played[i]){ gl_push(v,recnd[i]); c++; v->nd[recnd[i]].parent=g; }
            v->nd[g].kidn=c;
        }
        free(played);
        v->nd[BN].kid0=v->gn; for(int gi=0;gi<gcnt;gi++) gl_push(v,groups[gi]); v->nd[BN].kidn=gcnt;
        free(groups); free(refd);
        free(N.nm); free(N.own); free(N.pk); free(rp);     /* the names now belong to their nodes */
    }
    v->nd[root].leaf0=v->gn; int tot=0;
    for(int bi=0;bi<m->nb;bi++){ int BN=v->bnode[bi]; for(int k=0;k<v->nd[BN].leafn;k++){ gl_push(v,v->gl[v->nd[BN].leaf0+k]); tot++; } }
    v->nd[root].leafn=tot;
    snprintf(v->game,sizeof v->game,"project %s (%d sound map%s)",dp_source_name(v->p),m->nb,m->nb==1?"":"s");
    v->gen=m->gen; v->built=1;
}
static void ext_drop(DareView *v){ for(int i=0;i<v->next;i++){ if(v->ext[i].owned) free(v->ext[i].d); free(v->ext[i].pcm); } v->next=0; }
/* a carried file can change with the model, so the cached ones go with the tree */
static void fresh(DareView *v){ if(!v->built || v->gen!=dp_model(v->p)->gen){ ext_drop(v); build(v); } }

DareView* dv_open(DareProj *p){ if(!p) return NULL; DareView *v=(DareView*)calloc(1,sizeof *v); v->p=p; build(v); return v; }
void dv_close(DareView *v){
    if(!v) return;
    nodes_free(v);
    ext_drop(v);
    free(v);
}
const char* dv_game(DareView *v){ if(!v) return ""; fresh(v); return v->game; }
int dv_count(DareView *v){ if(!v) return 0; fresh(v); return v->nn; }


#define NODE_OK(v,node) (v && (fresh(v),1) && node>=0 && node<v->nn)
int dv_children(DareView *v, int node, int *out, int cap){
    if(!NODE_OK(v,node)) return -1;
    const VNode *n=&v->nd[node]; if(n->kind==DN_LEAF) return 0;
    if(out) for(int i=0;i<n->kidn && i<cap;i++) out[i]=v->gl[n->kid0+i];
    return n->kidn;
}
int dv_child_values(DareView *v, int node, uint32_t *out, int cap){
    if(!NODE_OK(v,node)) return -1;
    const VNode *n=&v->nd[node]; if(n->kind==DN_LEAF) return 0;
    if(out) for(int i=0;i<n->kidn && i<cap;i++) out[i]= n->kind==DN_NODE? v->gv[n->kid0+i] : 0xFFFFFFFFu;
    return n->kidn;
}
int dv_parent(DareView *v, int node){ if(!NODE_OK(v,node)) return -1; return v->nd[node].parent; }
int dv_bank_of(DareView *v, int node){ if(!NODE_OK(v,node)) return -1; return v->nd[node].bank; }
int dv_bank_node(DareView *v, int bank){ if(!v) return -1; fresh(v); return bank>=0 && bank<v->nb? v->bnode[bank] : -1; }
int dv_event_index(DareView *v, int node){ if(!NODE_OK(v,node)) return -1; return v->nd[node].kind==DN_EVENT? v->nd[node].ri : -1; }
int dv_res_index(DareView *v, int node){ if(!NODE_OK(v,node)) return -1; return (v->nd[node].kind==DN_LEAF||v->nd[node].kind==DN_NODE)? v->nd[node].ri : -1; }
int dv_find_event(DareView *v, int bank, uint32_t uid){
    if(!v) return -1; fresh(v); if(bank<0||bank>=v->nb) return -1;
    int i=dm_ev_index(&dp_model(v->p)->b[bank],uid); return i<0? -1 : v->evnode[bank][i];
}
int dv_find_res(DareView *v, int bank, uint32_t uid){
    if(!v) return -1; fresh(v); if(bank<0||bank>=v->nb) return -1;
    int i=dm_res_index(&dp_model(v->p)->b[bank],uid); return i<0? -1 : v->resnode[bank][i];
}

static void leaves_under(DareView *v, int node, int *out, int cap, int *cnt, uint8_t *seen, int depth){
    const VNode *n=&v->nd[node];
    if(n->kind==DN_LEAF){ if(seen[n->ri]) return; seen[n->ri]=1; if(out && *cnt<cap) out[*cnt]=node; (*cnt)++; return; }
    if(depth>16) return;
    for(int i=0;i<n->kidn;i++) leaves_under(v,v->gl[n->kid0+i],out,cap,cnt,seen,depth+1);
}
static int cmp_int(const void *a, const void *b){ int x=*(const int*)a, y=*(const int*)b; return x<y?-1:x>y; }
int dv_leaves(DareView *v, int node, int *out, int cap){
    if(!NODE_OK(v,node)) return -1;
    const VNode *n=&v->nd[node];
    if(n->kind==DN_LEAF){ if(out && cap>0) out[0]=node; return 1; }
    if(n->kind==DN_PROJECT || n->kind==DN_BANK || n->kind==DN_GROUP){
        if(out) for(int i=0;i<n->leafn && i<cap;i++) out[i]=v->gl[n->leaf0+i];
        return n->leafn; }
    const DmBank *B=&dp_model(v->p)->b[n->bank];
    uint8_t *seen=(uint8_t*)calloc((size_t)B->nrs+1,1); int *tmp=(int*)malloc(sizeof(int)*(size_t)(B->nrs+1)); int cnt=0;
    leaves_under(v,node,tmp,B->nrs,&cnt,seen,0); if(cnt>B->nrs) cnt=B->nrs;
    qsort(tmp,(size_t)cnt,sizeof(int),cmp_int);
    if(out) for(int i=0;i<cnt && i<cap;i++) out[i]=tmp[i];
    free(tmp); free(seen); return cnt;
}

static uint32_t f2fx(uint32_t raw){ float f; memcpy(&f,&raw,4); return (uint32_t)(int32_t)(f*65536.0f); }
static DareS3Kind s3kind_of(const DmBank *B, uint32_t et){
    if(B->ct) switch(et){ case 2:return NK_SEQUENCE; case 3:return NK_SWITCH; case 4:return NK_RANDOM;
                          case 5:return NK_THEME; case 7:return NK_ROUTER; case 8:return NK_SILENCE; default:return NK_NONE; }
    switch(et){ case 10:return NK_RANDOM; case 8:return NK_SWITCH; case 12:return NK_THEME;
                case 4:return NK_SEQUENCE; case 13:return NK_STREAMREF; case 14:return NK_ROUTER;
                case 15:return NK_SILENCE; default:return NK_NONE; }
}
/* playback rate: freq through the package's 16.16 pitch when every event of it agrees on one */
static uint32_t pkg_rate(const DmBank *B, uint32_t id, uint32_t freq){
    uint32_t pkg=id>>16, pv=0; int amb=0;
    for(int i=0;i<B->nev;i++) if((rd32(B->ev[i].rec,0)>>16)==pkg){ uint32_t p=rd32(B->ev[i].rec,0x10); if(p){ if(!pv) pv=p; else if(p!=pv) amb=1; } }
    uint32_t pit=(pv && !amb)? pv : 0x10000u;
    long long r=((long long)freq*pit)/65536;
    return (uint32_t)(r>0? r : (freq? (long long)freq : 22050));
}
static const uint8_t* mt_desc(const DmBank *B, const DmRes *r){
    if(!r->node) return NULL; int k=dm_node_index(B,r->node); if(k<0 || B->nd[k].n<72) return NULL; return B->nd[k].bytes;
}
static void stream_name(const DmRes *r, char *out, int cap){
    int i=0; for(;i<0x18 && i<cap-1;i++){ char c=(char)r->rec[0x34+i]; if(!c||(unsigned char)c<0x20||(unsigned char)c>0x7e) break; out[i]=c; }
    out[i]=0; if(i && i<0x18 && r->rec[0x34+i]) out[0]=0;
}

int dv_get(DareView *v, int node, DareNode *out){
    if(!out || !NODE_OK(v,node)) return 1;
    const VNode *n=&v->nd[node]; DmModel *m=dp_model(v->p);
    memset(out,0,sizeof *out);
    out->kind=n->kind; out->name=n->name? n->name : "-"; out->file="-"; out->source="-"; out->pkg=n->pkg;
    if(n->kind==DN_PROJECT){ out->name=dp_path(v->p); return 0; }
    const DmBank *B=&m->b[n->bank];
    if(n->kind==DN_BANK){ out->events=(uint32_t)B->nev; out->resources=(uint32_t)B->nrs; return 0; }
    if(n->kind==DN_GROUP) return 0;
    if(n->kind==DN_EVENT){
        const DmEvent *e=&B->ev[n->ri];
        out->id=rd32(e->rec,0); out->rec=(uint32_t)n->ri; out->etype=rd32(e->rec,4);
        out->ev_stop=n->ev_stop; out->ev_go=n->ev_go; out->ev_xstop=n->ev_xstop; out->ev_xgo=n->ev_xgo; out->ev_stop_ref=n->ev_stop_ref;
        return 0;
    }
    const DmRes *r=&B->rs[n->ri];
    out->id=rd32(r->rec,0); out->etype=rd32(r->rec,4); out->rec=(uint32_t)n->ri; out->unreached=n->unreached;
    if(n->kind==DN_NODE){ out->s3kind=s3kind_of(B,out->etype);
        if(out->s3kind==NK_SILENCE) out->silence= B->ct==2? f2fx(rd32(r->rec,0x1C)) : rd32(r->rec,B->ct? 0x18 : 0x1C);
        return 0; }
    out->file=n->file? n->file : "-";
    if(B->ct==2 && out->etype==6){
        /* Double Agent v2 Xbox MultiTrack: a layered track of a mus_*.SS2, found by its layer count
         * (+0x20) and data size (+0x2C); 48-byte descriptor rows: rate, bits, channels, 3, dB, frames */
        out->codec_kind=DK_STREAM; out->ch=2; out->rate=28000; out->inlined=0;
        out->size=rd32(r->rec,0x2C);
        static char mn[96]; long mo=0; mn[0]=0;
        int nl=(int)rd32(r->rec,0x20);
        if(nl>=1 && nl<=8 && !dp_da_mus_find(v->p,nl,out->size,mn,sizeof mn,&mo)){
            out->off=(uint32_t)mo; out->source=mn;
            static char stem[96]; snprintf(stem,sizeof stem,"%s",mn); char *dot=strrchr(stem,'.'); if(dot) *dot=0; out->file=stem; }
        else out->source="mus_*.SS2";
        const uint8_t *dsc=NULL; int dn=0;
        if(r->node){ int k=dm_node_index(B,r->node); if(k>=0){ dsc=B->nd[k].bytes; dn=(int)B->nd[k].n; } }
        for(int k=0;k<nl && k<4 && dsc && (k+1)*48<=dn;k++){
            if(!k){ uint32_t f=rd32(dsc,0), fr=rd32(dsc,20); if(f>=8000 && f<=48000) out->rate=f; out->frames= fr<(1u<<28)? fr : 0; }
            out->layer_vol[k]=(int32_t)rd32(dsc,(size_t)k*48+16); out->layers=k+1; }
        return 0;
    }
    if(B->ct==2){
        /* Double Agent v2 Xbox: size +0x08, offset +0x10, frames A +0x28 and B +0x30, rate +0x3C,
         * channels +0x44, codec +0x48 (0 Xbox IMA, 1 PCM, 3 type-5) */
        out->size=rd32(r->rec,0x08); out->off=rd32(r->rec,0x10);
        uint32_t wa=rd32(r->rec,0x28), wb=rd32(r->rec,0x30);
        out->frames=wa+wb; if(wb){ out->loop_start=wa; out->loop_frames=wb; }
        out->inlined=r->inl;
        out->codec=rd32(r->rec,0x48);
        out->codec_kind= out->codec==0? DK_XBOX_IMA : out->codec==1? DK_PCM : out->codec==3? DK_UBI_V : DK_NONE;   /* DA codec 1: 16-bit PCM */
        out->ch=rd32(r->rec,0x44); if(out->ch<1||out->ch>2) out->ch=1;
        out->rate=rd32(r->rec,0x3C);
        if(r->inl) out->source="maps";
        else { static char fn2[128]; res_file(B,r,fn2,sizeof fn2); out->source= fn2[0]? fn2 : "-"; }
        return 0;
    }
    if(B->ct){
        /* Chaos Theory PC: size +0x08, offset +0x10, channels +0x4C, codec +0x50 (0/1 PCM, 3 type-5,
         * 4 Ogg Vorbis); no package pitch */
        out->size=rd32(r->rec,0x08); out->off=rd32(r->rec,0x10);
        uint32_t w30=rd32(r->rec,0x30), w38=rd32(r->rec,0x38);
        out->frames=w30+w38; if(w38){ out->loop_start=w30; out->loop_frames=w38; }
        out->inlined=r->inl;
        out->codec=rd32(r->rec,0x50);
        out->codec_kind= out->codec<=1? DK_PCM : out->codec==3? DK_UBI_V : out->codec==4? DK_VORBIS : DK_NONE;
        out->ch=rd32(r->rec,0x4C); if(out->ch<1||out->ch>2) out->ch=1;
        out->rate=rd32(r->rec,0x44);
        if(r->inl) out->source="maps";
        else { static char fn[128]; res_file(B,r,fn,sizeof fn); out->source= fn[0]? fn : "-"; }
        return 0;
    }
    out->size=rd32(r->rec,0x0C); out->off=rd32(r->rec,0x14);
    if(out->etype==13){
        out->codec_kind=DK_STREAM; out->ch=2; out->rate=36000; out->inlined=0;
        static char sn[32]; stream_name(r,sn,sizeof sn); out->source= sn[0]? sn : "STREAM.SS0";
        const uint8_t *dsc=mt_desc(B,r);
        if(dsc){ uint32_t f=rd32(dsc,0), fr=rd32(dsc,20); if(f>=8000 && f<=48000) out->rate=f; out->frames= fr<(1u<<28)? fr : 0;
            out->layers=3; for(int k=0;k<3;k++) out->layer_vol[k]=(int32_t)rd32(dsc,(size_t)k*24+0x0c); }
        return 0;
    }
    uint32_t w30=rd32(r->rec,0x30), w38=rd32(r->rec,0x38);
    out->frames=w30+w38; if(w38){ out->loop_start=w30; out->loop_frames=w38; }
    out->inlined=r->inl;
    out->codec=rd32(r->rec,0x4C);
    out->codec_kind= out->codec==1? (dm_sc1_is_xbox_ima(r)? DK_XBOX_IMA : DK_PCM) : out->codec==2? DK_ADPCM8 : out->codec==4? DK_UBI_V : DK_NONE;   /* per Sample: a replaced one is PCM */
    uint32_t freq=rd32(r->rec,0x44), br=rd32(r->rec,0x40);
    out->ch= freq? (br+freq)/(freq*2) : 1; if(out->ch<1||out->ch>2) out->ch=1;
    out->rate=pkg_rate(B,out->id,freq);
    if(r->inl) out->source="maps";
    else { static char fn[48]; res_file(B,r,fn,sizeof fn); out->source= fn[0]? fn : "-"; }
    return 0;
}

int dv_s3(DareView *v, int bank_node, DareS3 *out){
    memset(out,0,sizeof *out);
    if(!NODE_OK(v,bank_node) || v->nd[bank_node].kind!=DN_BANK) return 1;
    int bi=v->nd[bank_node].bank; const DmBank *B=&dp_model(v->p)->b[bi];
    int nn=0, nm=0;
    for(int i=0;i<B->nrs;i++) if(!is_leaf_et(rd32(B->rs[i].rec,4))){ nn++; nm+=dm_members(B,&B->rs[i],NULL,NULL,0); }
    out->node=(DareS3Node*)calloc((size_t)nn+1,sizeof(DareS3Node));
    out->mem=(DareS3Member*)calloc((size_t)nm+1,sizeof(DareS3Member));
    for(int i=0;i<B->nrs;i++){
        const DmRes *r=&B->rs[i]; if(is_leaf_et(rd32(r->rec,4))) continue;
        DareS3Node *e=&out->node[out->nnode++];
        e->rec=(uint32_t)i; e->id=rd32(r->rec,0); e->etype=rd32(r->rec,4); e->kind=s3kind_of(B,e->etype);
        e->name=v->nd[v->resnode[bi][i]].name; e->member0=out->nmem;
        uint32_t u[256], val[256]; int n=dm_members(B,r,u,val,256); if(n>256) n=256;
        /* a member in the fix bank is not one of this bank's records, so it is no edge here */
        for(int k=0;k<n;k++){ int t=dm_res_index(B,u[k]); if(t<0) continue; DareS3Member *mm=&out->mem[out->nmem++]; mm->target=(uint32_t)t; mm->value=val[k]; mm->flags=0; }
        e->members=out->nmem-e->member0;
    }
    return 0;
}

static Ext* ext_get(DareView *v, const char *name){
    for(int i=0;i<v->next;i++) if(!strcasecmp(v->ext[i].name,name)) return v->ext[i].d? &v->ext[i] : NULL;
    if(v->next>=(int)(sizeof v->ext/sizeof v->ext[0])){
        Ext *e=&v->ext[0]; if(e->owned) free(e->d); free(e->pcm);
        memmove(v->ext,v->ext+1,sizeof(Ext)*(size_t)(v->next-1)); v->next--; }
    Ext *e=&v->ext[v->next++]; memset(e,0,sizeof *e); snprintf(e->name,sizeof e->name,"%s",name);
    int own=0; e->d=dp_file(v->p,name,&e->n,&own); e->owned=own;
    return e->d? e : NULL;
}

/* a MultiTrack's stream file: the name it bakes at +0x34, else STREAM.SS0 / CUSTOM.SS0 with a
 * v2 header at its offset and a TotalSize that matches */
static Ext* mt_file(DareView *v, const DmRes *r){
    uint32_t off=rd32(r->rec,0x14), sz=rd32(r->rec,0x0C);
    char sn[32]; stream_name(r,sn,sizeof sn);
    if(sn[0]){ Ext *e=ext_get(v,sn); if(e && dare_stream_layers(e->d,e->n,(long)off)) return e; }
    static const char *cand[2]={"STREAM.SS0","CUSTOM.SS0"};
    for(int pass=0;pass<2;pass++) for(int c=0;c<2;c++){
        Ext *e=ext_get(v,cand[c]); if(!e || (long)off+24>e->n || !dare_stream_layers(e->d,e->n,(long)off)) continue;
        if(pass==0 && sz && rd32(e->d,off+8)!=sz) continue;
        return e; }
    return NULL;
}
/* a DA v2 Xbox MultiTrack's mus_*.SS2 and the track's offset in it */
static Ext* da_track(DareView *v, const DmRes *r, long *off){
    char nm[96]; int nl=(int)rd32(r->rec,0x20);
    if(nl<1 || nl>8 || dp_da_mus_find(v->p,nl,rd32(r->rec,0x2C),nm,sizeof nm,off)) return NULL;
    Ext *e=ext_get(v,nm); return (e && dare_stream_layers(e->d,e->n,*off))? e : NULL;
}
static int ensure_pcm(Ext *c){
    if(c->pcm_tried) return c->pcm!=NULL;
    c->pcm_tried=1;
    if(c->n<4 || rd32(c->d,0)!=8) return 0;
    DareBank *bk=NULL; int bc=0;
    if(codec8_decode_each(c->d,(size_t)c->n,&bk,&bc) || bc<=0){ dare_free_banks(bk,bc); return 0; }
    size_t tot=0; for(int i=0;i<bc;i++) tot+=bk[i].nsamp;
    c->pcm=(int16_t*)malloc((tot?tot:1)*sizeof(int16_t));
    if(c->pcm){ size_t w=0; for(int i=0;i<bc;i++){ memcpy(c->pcm+w,bk[i].pcm,bk[i].nsamp*sizeof(int16_t)); w+=bk[i].nsamp; } c->nsamp=w; c->pch=bk[0].channels; c->prate=bk[0].sample_rate; }
    dare_free_banks(bk,bc); return c->pcm!=NULL;
}
static int16_t* decode_c8(const uint8_t *b, long n, int *ns, int *ch, int *rate){
    DareBank *bk=NULL; int bc=0; int16_t *p=NULL;
    if(codec8_decode_each(b,(size_t)n,&bk,&bc)==0 && bc>0){
        size_t tot=0; for(int i=0;i<bc;i++) tot+=bk[i].nsamp;
        p=(int16_t*)malloc((tot?tot:1)*sizeof(int16_t));
        if(p){ size_t w=0; for(int i=0;i<bc;i++){ memcpy(p+w,bk[i].pcm,bk[i].nsamp*sizeof(int16_t)); w+=bk[i].nsamp; } *ns=(int)tot; *ch=bk[0].channels<1?1:bk[0].channels; if(bk[0].sample_rate>0) *rate=bk[0].sample_rate; }
    }
    dare_free_banks(bk,bc); return p;
}

int dv_stream_layers(DareView *v, int node){
    if(!NODE_OK(v,node) || v->nd[node].kind!=DN_LEAF) return 0;
    const DmRes *r=&dp_model(v->p)->b[v->nd[node].bank].rs[v->nd[node].ri];
    const DmBank *B=&dp_model(v->p)->b[v->nd[node].bank];
    if(B->ct==2 && rd32(r->rec,4)==6){ long off=0; Ext *e=da_track(v,r,&off); return e? dare_stream_layers(e->d,e->n,off) : 0; }
    if(rd32(r->rec,4)!=13) return 0;
    Ext *e=mt_file(v,r); return e? dare_stream_layers(e->d,e->n,(long)rd32(r->rec,0x14)) : 0;
}

int dv_bytes(DareView *v, int node, const uint8_t **b, long *n){
    if(!b || !n || !NODE_OK(v,node) || v->nd[node].kind!=DN_LEAF) return 1;
    DmModel *m=dp_model(v->p); const DmBank *B=&m->b[v->nd[node].bank]; const DmRes *r=&B->rs[v->nd[node].ri];
    if(rd32(r->rec,4)!=1) return 1;
    /* an inline body, or a CT / DA external Sample's replaced audio waiting for export */
    if(r->inl || (B->ct && r->body.n)){ *b=dm_body(m,&r->body); *n=(long)r->body.n; return *b? 0 : 1; }
    char fn[128]; res_file(B,r,fn,sizeof fn); Ext *e= fn[0]? ext_get(v,fn) : NULL; if(!e) return 1;
    long off=(long)rd32(r->rec,B->ct? 0x10 : 0x14), sz=(long)rd32(r->rec,B->ct? 0x08 : 0x0C);   /* CT and DA alike */
    if(off<0 || off>=e->n) return 1;
    if(sz<=0 || off+sz>e->n) sz=e->n-off;
    *b=e->d+off; *n=sz; return 0;
}

int dv_decode(DareView *v, int node, int layer, int16_t **pcm, int *nsamp, int *ch, int *rate){
    if(!pcm || !nsamp || !NODE_OK(v,node) || v->nd[node].kind!=DN_LEAF) return 1;
    DmModel *m=dp_model(v->p); const DmBank *B=&m->b[v->nd[node].bank]; const DmRes *r=&B->rs[v->nd[node].ri];
    DareNode d; dv_get(v,node,&d);
    int ns=0, c=1, rt=(int)(d.rate? d.rate : 22050); int16_t *p=NULL;
    if(B->ct==2 && d.etype==6){
        long off=0; Ext *e=da_track(v,r,&off); if(!e) return 1;
        p=dare_decode_stream_layer(e->d,e->n,off,layer,&ns,&c,&rt);
    } else if(d.etype==13){
        Ext *e=mt_file(v,r); if(!e) return 1;
        rt=36000; p=dare_decode_stream_layer(e->d,e->n,(long)rd32(r->rec,0x14),layer,&ns,&c,&rt);
    } else if(B->ct){
        /* Chaos Theory: an inline body is PCM; an external one is +0x08 bytes at +0x10 in the file +0x54
         * names (codec 4 Ogg is not decoded here: dv_bytes hands the GUI the stream) */
        const uint8_t *sl; long sz;
        if(r->inl || r->body.n){ sl=dm_body(m,&r->body); sz=(long)r->body.n; if(!sl) return 1; }   /* replaced audio, before export */
        else {
            char fn[128]; res_file(B,r,fn,sizeof fn); Ext *e= fn[0]? ext_get(v,fn) : NULL; if(!e) return 1;
            long off=(long)rd32(r->rec,0x10); sz=(long)rd32(r->rec,0x08);
            if(off<0 || off>=e->n) return 1;
            if(sz<=0 || off+sz>e->n) sz=e->n-off;
            sl=e->d+off;
        }
        c=(int)d.ch;
        if(d.codec_kind==DK_XBOX_IMA) p=dare_decode_xbox_ima(sl,(size_t)sz,c,(size_t)d.frames,&ns);
        else if(d.codec_kind==DK_UBI_V){
            /* an intro and a body: two streams (CT +0x34 / DA +0x2C is the intro's bytes) */
            long ib= (d.loop_frames && d.loop_start)? (long)rd32(r->rec,B->ct==2? 0x2C : 0x34) : 0;
            p=dare_decode_ubi_v_slots(sl,sz,ib,(long)d.loop_start,&ns,&c); if(p && d.frames && (long)d.frames*c<ns) ns=(int)d.frames*c; }
        else if(d.codec_kind==DK_PCM){ ns=(int)(sz/2); p=(int16_t*)malloc((size_t)(ns>0?ns:1)*sizeof(int16_t)); if(p) memcpy(p,sl,(size_t)ns*2); }
    } else if(r->inl){
        const uint8_t *body=dm_body(m,&r->body); long bn=(long)r->body.n; if(!body) return 1;
        if(d.codec_kind==DK_PCM){ c=(int)d.ch; ns=(int)(bn/2); p=(int16_t*)malloc((size_t)(ns>0?ns:1)*sizeof(int16_t)); if(p) memcpy(p,body,(size_t)ns*2); }
        else if(d.codec_kind==DK_XBOX_IMA){ c=(int)d.ch; p=dare_decode_xbox_ima(body,(size_t)bn,c,(size_t)d.frames,&ns); }
        else if(d.codec_kind==DK_UBI_V){ p=dare_decode_ubi_v(body,bn,&ns,&c); if(p && d.frames && (long)d.frames*c<ns) ns=(int)d.frames*c; }
        else if(d.codec_kind==DK_ADPCM8) p=decode_c8(body,bn,&ns,&c,&rt);
    } else {
        char fn[48]; res_file(B,r,fn,sizeof fn); Ext *e= fn[0]? ext_get(v,fn) : NULL; if(!e) return 1;
        long off=(long)rd32(r->rec,0x14), sz=(long)rd32(r->rec,0x0C);
        uint32_t codec=rd32(r->rec,0x4C);
        if(codec==1 && ensure_pcm(e)){
            /* the legacy DLC music: offsets into the decoded stream, not the file */
            long s0=off/2, sn=sz/2; s0-=s0%(long)(e->pch<1?1:e->pch);
            if(s0<0 || s0>=(long)e->nsamp) return 1;
            if(sn<=0 || s0+sn>(long)e->nsamp) sn=(long)e->nsamp-s0;
            p=(int16_t*)malloc((size_t)(sn>0?sn:1)*sizeof(int16_t)); if(p){ memcpy(p,e->pcm+s0,(size_t)sn*2); ns=(int)sn; c=e->pch; rt=e->prate; }
        } else {
            if(off<0 || off>=e->n) return 1;
            if(sz<=0 || off+sz>e->n) sz=e->n-off;
            const uint8_t *sl=e->d+off;
            if(sz>=24 && sl[0]==2 && sl[1]==0) p=dare_decode_stream_at(e->d,e->n,off,&ns,&c,&rt);
            else if(sz>=4 && rd32(sl,0)==8) p=decode_c8(sl,sz,&ns,&c,&rt);
            else if(dare_is_ubi_v(sl,sz) || codec==4) p=dare_decode_ubi_v(sl,sz,&ns,&c);
        }
    }
    if(!p || ns<=0){ free(p); return 1; }
    *pcm=p; *nsamp=ns; if(ch) *ch=c<1?1:c; if(rate) *rate=rt;
    return 0;
}
