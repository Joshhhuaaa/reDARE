/* The edits over the model: field and element edits, new records, removal, the bank itself, and
 * the relabels. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dare.h"
#include "ops_int.h"
#include "assets_camera.h"
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#endif

static char g_err[600];
const char* op_error(void){ return g_err; }
void op_clear_error(void){ g_err[0]=0; }
int op_fail(const char *fmt, ...){ va_list a; va_start(a,fmt); vsnprintf(g_err,sizeof g_err,fmt,a); va_end(a); return 1; }

static int dia_ct(DareProj *p){ DmModel *m=dp_model(p); return m && m->dialect!=DM_SC1; }

/* a Chaos Theory / Double Agent project takes only the edits that change records in place; every op that
 * would write SC1's record layout stops here */
int op_ct_refuse(DareProj *p){
    DmModel *m=dp_model(p);
    if(m && m->dialect!=DM_SC1) return op_fail("%s projects do not take this edit",dm_game_name(m));
    return 0;
}
/* an install edits only its own game's projects; the CLI and the gates set nothing and edit all */
static int g_edit_mask=-1;
void op_set_edit_dialects(int mask){ g_edit_mask=mask; }
int op_editable(DareProj *p){
    DmModel *m=dp_model(p); if(!m) return op_fail("no project");
    if(!(g_edit_mask & (1<<m->dialect))) return op_fail("%s projects are not edited in this install",dm_game_name(m));
    return 0;
}
/* the bank, for the few ops either dialect takes (a bank out of the project) */
int op_bank_any(DareProj *p, int b, DmBank **out){
    op_clear_error();
    if(op_editable(p)) return 1;
    DmModel *m=dp_model(p);
    if(b<0 || b>=m->nb) return op_fail("no sound map %d",b);
    *out=&m->b[b]; return 0;
}
int op_bank(DareProj *p, int b, DmBank **out){
    if(op_bank_any(p,b,out)) return 1;
    return op_ct_refuse(p);
}
int op_res(DareProj *p, int b, uint32_t uid, DmBank **B, DmRes **r){
    if(op_bank(p,b,B)) return 1;
    int i=dm_res_index(*B,uid); if(i<0) return op_fail("that resource is not in sound map %s",(*B)->name);
    *r=&(*B)->rs[i]; return 0;
}
/* the resource, for the edits Chaos Theory and Double Agent take as well (volume, a
 * Silence's length, a loop point, a MultiTrack layer's level, and elements) */
int op_res_edit(DareProj *p, int b, uint32_t uid, DmBank **B, DmRes **r){
    if(op_bank_any(p,b,B)) return 1;
    int i=dm_res_index(*B,uid); if(i<0) return op_fail("that resource is not in sound map %s",(*B)->name);
    *r=&(*B)->rs[i]; return 0;
}
int op_ev(DareProj *p, int b, uint32_t uid, DmBank **B, DmEvent **e){
    if(op_bank(p,b,B)) return 1;
    int i=dm_ev_index(*B,uid); if(i<0) return op_fail("that event is not in sound map %s",(*B)->name);
    *e=&(*B)->ev[i]; return 0;
}
int op_ev_by_id(const DmBank *B, uint32_t id){ for(int i=0;i<B->nev;i++) if(rd32(B->ev[i].rec,0)==id) return i; return -1; }
int op_res_by_id(const DmBank *B, uint32_t id){ for(int i=0;i<B->nrs;i++) if(rd32(B->rs[i].rec,0)==id) return i; return -1; }
void op_res_name(const DmRes *r, char *out, int cap){
    int i=0; for(;i<0x28 && i<cap-1;i++){ char c=(char)r->rec[0x50+i]; if(!c || (unsigned char)c<0x20) break; out[i]=c; } out[i]=0;
}
/* the name runs +0x50..+0x77; +0x78 and +0x7C are words of their own */
void op_set_res_name(DmRes *r, const char *name){ memset(r->rec+0x50,0,0x28); size_t L=strlen(name); if(L>0x27) L=0x27; memcpy(r->rec+0x50,name,L); }
int op_is_external(const DmRes *r){
    if(rd32(r->rec,4)!=1) return 0;
    char f[48]; op_res_name(r,f,sizeof f); size_t L=strlen(f);
    return L>=4 && (!strcasecmp(f+L-4,".ss0")||!strcasecmp(f+L-4,".ls0")||!strcasecmp(f+L-4,".ss2")||!strcasecmp(f+L-4,".ls2"));
}
uint32_t op_pkg_pitch(const DmBank *B, uint32_t pkg){
    uint32_t pv=0; int amb=0;
    for(int i=0;i<B->nev;i++) if((rd32(B->ev[i].rec,0)>>16)==pkg){ uint32_t p=rd32(B->ev[i].rec,0x10); if(p){ if(!pv) pv=p; else if(p!=pv) amb=1; } }
    return (pv && !amb)? pv : 0x10000u;
}
void op_closure(const DmBank *B, int ri, uint8_t *mark){
    if(ri<0 || ri>=B->nrs || mark[ri]) return;
    mark[ri]=1;
    const DmRes *r=&B->rs[ri];
    if(!r->node) return;
    int k=dm_node_index(B,r->node); if(k<0) return;
    const DmNode *x=&B->nd[k];
    for(int w=0;w<x->nw;w++) if(x->w[w].kind==DM_W_RES) op_closure(B,dm_res_index(B,x->w[w].v),mark);
}
int op_referrers(const DmBank *B, uint32_t uid, char *who, int cap){
    int n=0; if(who&&cap) who[0]=0;
    for(int i=0;i<B->nev;i++){ const DmEvent *e=&B->ev[i];
        if((e->a.kind==DM_REF_RES && e->a.uid==uid) || (e->b.kind==DM_REF_RES && e->b.uid==uid)){ if(!n && who) snprintf(who,(size_t)cap,"event 0x%08x",rd32(e->rec,0)); n++; } }
    for(int k=0;k<B->nnd;k++){ const DmNode *x=&B->nd[k];
        for(int w=0;w<x->nw;w++) if(x->w[w].kind==DM_W_RES && x->w[w].v==uid){
            if(!n && who){ int o=-1; for(int r=0;r<B->nrs;r++) if(B->rs[r].node==x->uid){ o=r; break; }
                snprintf(who,(size_t)cap,"resource 0x%08x",o>=0? rd32(B->rs[o].rec,0) : 0u); }
            n++; } }
    return n;
}
void op_unhex(const char *hx, uint8_t *out, int n){
    for(int i=0;i<n;i++){ int v=0; for(int j=0;j<2;j++){ char c=hx[2*i+j]; v=v*16+(c>='0'&&c<='9'? c-'0' : c>='a'&&c<='f'? c-'a'+10 : c>='A'&&c<='F'? c-'A'+10 : 0); } out[i]=(uint8_t)v; }
}
uint32_t op_map_get(const OpMap *m, int n, uint32_t from){ for(int i=0;i<n;i++) if(m[i].from==from) return m[i].to; return 0; }

int16_t* op_read_wav(const char *path, long *frames, int *ch, int *rate){
    FILE *f=fopen(path,"rb"); if(!f) return NULL;
    fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
    uint8_t *d=(uint8_t*)malloc((size_t)(n>0?n:1)); if(!d || n<44 || fread(d,1,(size_t)n,f)!=(size_t)n){ fclose(f); free(d); return NULL; }
    fclose(f);
    if(memcmp(d,"RIFF",4) || memcmp(d+8,"WAVE",4)){ free(d); return NULL; }
    long o=12; int tag=0,c=0,r=0,bits=0; long doff=-1,dlen=0;
    while(o+8<=n){
        uint32_t cl=rd32(d,(size_t)o+4);
        if(!memcmp(d+o,"fmt ",4) && o+24<=n){ tag=d[o+8]|(d[o+9]<<8); c=d[o+10]|(d[o+11]<<8); r=(int)rd32(d,(size_t)o+12); bits=d[o+22]|(d[o+23]<<8); }
        else if(!memcmp(d+o,"data",4)){ doff=o+8; dlen= (uint64_t)cl>(uint64_t)(n-doff)? n-doff : (long)cl; break; }
        if((uint64_t)cl+(cl&1)>(uint64_t)(n-o-8)) break;
        o+=8+(long)cl+((long)cl&1);
    }
    if(tag!=1 || bits!=16 || c<1 || c>2 || doff<0){ free(d); return NULL; }
    if(doff+dlen>n) dlen=n-doff;
    long fr=dlen/(2*c);
    int16_t *pcm=(int16_t*)malloc((size_t)(fr>0?fr:1)*(size_t)c*2);
    if(pcm) memcpy(pcm,d+doff,(size_t)fr*(size_t)c*2);
    free(d); *frames=fr; *ch=c; *rate=r; return pcm;
}
int op_write_wav(const char *path, const int16_t *pcm, long frames, int ch, int rate){ return dare_write_wav(path,pcm,(size_t)frames*(size_t)ch,ch,rate); }

/* an edit: one undo step; every bank it changes is touched first */
#define STEP(label) dp_step(p,label)
#define DONE() do{ dp_commit(p); return 0; }while(0)
#define CANCEL(...) do{ dp_cancel(p); return op_fail(__VA_ARGS__); }while(0)

static int leaf_word(DareProj *p, int b, uint32_t res, int off, uint32_t v, const char *label, int silence_only){
    DmBank *B; DmRes *r; if(op_res(p,b,res,&B,&r)) return 1;
    uint32_t et=rd32(r->rec,4);
    if(et!=1 && et!=15) return op_fail("%s is a Sample's or a Silence's, not a type-%u resource's",label,et);
    if(silence_only && et!=15) return op_fail("only a Silence has a length");
    STEP(label); dp_touch(p,b); wr32(r->rec,(size_t)off,v); DONE();
}
/* SC1 keeps a Sample's level at +0x18; Chaos Theory and Double Agent keep a 16.16 dB level at +0x14 on
 * every resource, so there a node's level is an edit too */
int op_set_volume(DareProj *p, int b, uint32_t res, int32_t vol16){
    DmModel *m=dp_model(p);
    if(m && m->dialect!=DM_SC1){
        DmBank *B; DmRes *r; if(op_res_edit(p,b,res,&B,&r)) return 1;
        if(vol16<(-96<<16) || vol16>(24<<16)) return op_fail("a level is -96..+24 dB");
        if((int32_t)rd32(r->rec,0x14)==vol16) return 0;
        STEP("Volume"); dp_touch(p,b); wr32(r->rec,0x14,(uint32_t)vol16); DONE();
    }
    return leaf_word(p,b,res,0x18,(uint32_t)vol16,"Volume",0);
}
int op_set_playback_mode(DareProj *p, int b, uint32_t res, uint32_t mode){ return leaf_word(p,b,res,0x2C,mode,"Playback mode",0); }
int op_set_silence(DareProj *p, int b, uint32_t res, uint32_t s16){
    if(s16==0 || s16>(600u<<16)) return op_fail("a Silence is 0..600 s");
    DmModel *m=dp_model(p);
    if(m && m->dialect!=DM_SC1){
        /* type 8: Chaos Theory's length is 16.16 seconds at +0x18, Double Agent's a float at +0x1C */
        DmBank *B; DmRes *r; if(op_res_edit(p,b,res,&B,&r)) return 1;
        if(rd32(r->rec,4)!=8) return op_fail("only a Silence has a length");
        uint32_t v=s16; int off=0x18;
        if(B->ct==2){ float f=(float)((double)s16/65536.0); memcpy(&v,&f,4); off=0x1C; }
        STEP("Silence length"); dp_touch(p,b); wr32(r->rec,(size_t)off,v); DONE();
    }
    return leaf_word(p,b,res,0x1C,s16,"Silence length",1);
}
/* the two data slots: intro then a looping body; each slot's byte count
 * follows its frames through the record's bytes per frame, and the two divide the body */
static int ct_set_loop(DareProj *p, int b, uint32_t res, uint32_t intro, uint32_t body);
static int ct_loop_t5(DareProj *p, int b, uint32_t res, uint32_t intro, uint32_t body);
int op_set_loop(DareProj *p, int b, uint32_t res, uint32_t intro, uint32_t body){
    { DmModel *m=dp_model(p); if(m && m->dialect!=DM_SC1) return ct_set_loop(p,b,res,intro,body); }
    DmBank *B; DmRes *r; if(op_res(p,b,res,&B,&r)) return 1;
    if(rd32(r->rec,4)!=1) return op_fail("only a Sample has a loop point");
    uint32_t total=rd32(r->rec,0x30)+rd32(r->rec,0x38);
    if(intro+body!=total) return op_fail("the intro and the body must add up to the sample's %u frames",total);
    uint32_t size=rd32(r->rec,0x0C), ib=0, bb=0;
    if(rd32(r->rec,0x4C)==1){
        uint32_t fq=rd32(r->rec,0x44), br=rd32(r->rec,0x40); uint32_t ch= fq? (br+fq)/(fq*2) : 1; if(ch<1) ch=1; if(ch>2) ch=2;
        ib=intro*2*ch; bb=body*2*ch;
        if(ib+bb!=size) return op_fail("%u + %u frames at %u channel(s) do not divide the sample's %u bytes",intro,body,ch,size);
    } else { ib= total? (uint32_t)(((uint64_t)size*intro)/total) : 0; bb=size-ib; }
    STEP("Loop point"); dp_touch(p,b);
    wr32(r->rec,0x30,intro); wr32(r->rec,0x34,intro? ib : 0); wr32(r->rec,0x38,body); wr32(r->rec,0x3C,body? bb : 0);
    DONE();
}
int op_set_stream_vol(DareProj *p, int b, uint32_t res, int layer, int32_t vol16, int *out_n){
    if(out_n) *out_n=0;
    { DmModel *m=dp_model(p);
      if(m && m->dialect==DM_SCDA2X){
        /* a Double Agent MultiTrack (type 6): one 48-byte descriptor row per layer, its 16.16 dB at
         * +0x10; the record's +0x20 is the layer count. One record, no Theme segments to follow. */
        DmBank *B; DmRes *r; if(op_res_edit(p,b,res,&B,&r)) return 1;
        if(rd32(r->rec,4)!=6) return op_fail("not a MultiTrack");
        int nl=(int)rd32(r->rec,0x20);
        if(layer<0 || layer>=nl) return op_fail("this MultiTrack has tracks 0..%d, not %d",nl-1,layer);
        DmNode *x=dm_node_of(B,r); if(!x || x->n<(uint32_t)(layer+1)*48) return op_fail("the MultiTrack's descriptor is not where its record says");
        if(vol16<(-96<<16) || vol16>(24<<16)) return op_fail("a level is -96..+24 dB");
        STEP("Track level"); dp_touch(p,b); wr32(x->bytes,(size_t)layer*48+0x10,(uint32_t)vol16);
        if(out_n) *out_n=1;
        DONE();
      }
      if(m && m->dialect!=DM_SC1) return op_fail("a %s project has no MultiTrack track levels",dm_game_name(m)); }
    DmBank *B; DmRes *r; if(op_res(p,b,res,&B,&r)) return 1;
    if(rd32(r->rec,4)!=13) return op_fail("not a MultiTrack");
    if(layer<0||layer>2) return op_fail("a MultiTrack has tracks 0..2, not %d",layer);
    /* the track: every MultiTrack of the first Theme that lists this one */
    uint32_t segs[256]; int ns=0;
    for(int i=0;i<B->nrs && !ns;i++){
        if(rd32(B->rs[i].rec,4)!=12) continue;
        uint32_t u[256]; int n=dm_members(B,&B->rs[i],u,NULL,256); if(n>256) n=256;
        int mine=0; for(int k=0;k<n;k++) if(u[k]==res) mine=1;
        if(!mine) continue;
        for(int k=0;k<n;k++){ int dup=0; for(int j=0;j<ns;j++) if(segs[j]==u[k]) dup=1; if(!dup) segs[ns++]=u[k]; }
    }
    if(!ns) segs[ns++]=res;
    STEP("Track volume"); dp_touch(p,b);
    int done=0;
    for(int j=0;j<ns;j++){ int ri=dm_res_index(B,segs[j]); if(ri<0) continue; DmNode *x=dm_node_of(B,&B->rs[ri]);
        if(!x || x->n<72 || rd32(B->rs[ri].rec,4)!=13) continue;
        wr32(x->bytes,(size_t)layer*24+0x0c,(uint32_t)vol16); done++; }
    if(!done) CANCEL("no MultiTrack of the Theme carries track volumes");
    if(out_n) *out_n=done;
    DONE();
}
/* both slots' bytes must still divide the same data, so a point moves only where the codec can cut it:
 * CT PCM per frame (+0x28 = has a body), DA Xbox IMA on 64-frame blocks (+0x20 bit 10 = loop) */
static int ct_set_loop(DareProj *p, int b, uint32_t res, uint32_t intro, uint32_t body){
    DmBank *B; DmRes *r; if(op_res_edit(p,b,res,&B,&r)) return 1;
    if(rd32(r->rec,4)!=1) return op_fail("only a Sample has a loop point");
    uint32_t size=rd32(r->rec,0x08);
    if(B->ct==1){
        uint32_t codec=rd32(r->rec,0x50), ch=rd32(r->rec,0x4C); if(ch<1||ch>2) ch=1;
        if(codec==3) return ct_loop_t5(p,b,res,intro,body);
        if(codec==4) return op_fail("an Ogg Sample's loop is set from two .ogg files, an intro and a body");
        if(codec>4) return op_fail("a codec-%u Sample's loop cannot move",codec);
        uint32_t total=rd32(r->rec,0x30)+rd32(r->rec,0x38);
        if(intro+body!=total) return op_fail("the intro and the body must add up to the sample's %u frames",total);
        uint32_t ib=intro*2*ch, bb=body*2*ch;
        if(ib+bb!=size) return op_fail("%u + %u frames at %u channel(s) do not divide the sample's %u bytes",intro,body,ch,size);
        STEP("Loop point"); dp_touch(p,b);
        wr32(r->rec,0x30,intro); wr32(r->rec,0x34,ib); wr32(r->rec,0x38,body); wr32(r->rec,0x3C,bb); wr32(r->rec,0x28,body? 1u : 0u);
        DONE();
    }
    uint32_t codec=rd32(r->rec,0x48), ch=rd32(r->rec,0x44); if(ch<1||ch>2) ch=1;
    if(codec==1){
        /* DA codec 1 is 16-bit PCM (four Samples, all with an intro and a body) */
        uint32_t total=rd32(r->rec,0x28)+rd32(r->rec,0x30);
        if(intro+body!=total) return op_fail("the intro and the body must add up to the sample's %u frames",total);
        uint32_t ib=intro*2*ch, bb=body*2*ch;
        if(ib+bb!=size) return op_fail("%u + %u frames at %u channel(s) do not divide the sample's %u bytes",intro,body,ch,size);
        STEP("Loop point"); dp_touch(p,b);
        wr32(r->rec,0x28,intro); wr32(r->rec,0x2C,ib); wr32(r->rec,0x30,body); wr32(r->rec,0x34,bb);
        { uint32_t f=rd32(r->rec,0x20); wr32(r->rec,0x20,body? (f|0x400u) : (f&~0x400u)); }
        DONE();
    }
    if(codec==3) return ct_loop_t5(p,b,res,intro,body);
    if(codec!=0) return op_fail("a codec-%u Sample's loop cannot move",codec);
    uint32_t fa=rd32(r->rec,0x28), fb=rd32(r->rec,0x30), total=fa+fb;
    if(fb && fa%64) return op_fail("this Sample's body does not start on a 64-frame block, so its data cannot be re-cut");
    if(intro+body!=total) return op_fail("the intro and the body must add up to the sample's %u frames",total);
    if(body && intro%64) return op_fail("an Xbox IMA loop starts on a 64-frame block: %u or %u, not %u",intro/64*64,(intro/64+1)*64,intro);
    uint32_t ib=(intro+63)/64*36*ch, bb=(body+63)/64*36*ch;
    if(ib+bb!=size) return op_fail("%u + %u frames do not divide the sample's %u bytes",intro,body,size);
    STEP("Loop point"); dp_touch(p,b);
    wr32(r->rec,0x28,intro); wr32(r->rec,0x2C,ib); wr32(r->rec,0x30,body); wr32(r->rec,0x34,bb);
    { uint32_t f=rd32(r->rec,0x20); f= body? (f|0x400u) : (f&~0x400u); wr32(r->rec,0x20,f); }
    DONE();
}

/* where a CT (ct 1) or DA (ct 2) record keeps what the writer owns */
static int ow_nameoff(const DmBank *B){ return B->ct==2? 0x4C : 0x54; }
static int ow_owner(const DmBank *B, uint32_t t){ return t==2||t==3||t==4||t==5||t==7||(B->ct==2 && t==6); }
static int ow_count(const DmBank *B, uint32_t t){
    if(t==6) return -1;
    if(B->ct==2) return (t==2||t==5)? 0x2C : 0x1C;
    return (t==2||t==5)? 0x28 : 0x18; }
const char* op_ct_word_locked(const DmBank *B, int ev, const uint8_t *rec, int off){
    uint32_t t=rd32(rec,4);
    if(off<0 || (off&3) || off+4>(int)(ev? dm_ev_size(B) : dm_res_size(B))) return "not a word of the record";
    if(off==0) return "the record's Id (events are found by it)";
    if(off==4) return "the record's type";
    if(ev){
        if(off==8 && (t==1||t==2||t==4||t==5||(B->ct==2 && t==10))) return "a reference: the writer sets it from what the event acts on";
        if(off==0x0C && t==4) return "a reference: the event a StopGo starts";
        return NULL;
    }
    if(off==0x08) return "the data's byte size (inline bodies are laid out by it)";
    if(off==0x10) return "the data's offset in its file";
    if(off==ow_nameoff(B) && (B->ct!=2 || t==1 || t==6)) return "the §3 offset of the file name: the writer sets it";
    if(ow_owner(B,t)){
        if(off==0x0C) return "the §3 offset of the elements: the writer sets it";
        if(off==ow_count(B,t)) return "the element count";
    }
    return NULL;
}
const char* op_ct_word_name(const DmBank *B, int ev, const uint8_t *rec, int off){
    uint32_t t=rd32(rec,4);
    switch(off){ case 0: return "Id"; case 4: return "type"; }
    if(ev){
        if(off==8) return t==1||t==5? "resource" : t==2||t==4? "stops" : (B->ct==2 && t==10)? "MultiTrack" : "";
        if(off==0x0C) return t==4? "starts" : "";
        if(off==0x10 && t==1) return "1.0 on every Play (pitch?)";
        if(B->ct==1 && (off==0x2C || off==0x48)) return "a stale runtime pointer";
        return "";
    }
    if(off==0x08) return "size";
    if(off==0x10) return t==1? "file offset" : "";
    if(off==0x14) return "volume (16.16 dB)";
    if(off==ow_nameoff(B) && (B->ct!=2 || t==1 || t==6)) return "file name (§3)";
    if(off==0x0C && ow_owner(B,t)) return "elements (§3)";
    if(ow_owner(B,t) && off==ow_count(B,t)) return "element count";
    if(B->ct==2){
        if(t==8 && off==0x1C) return "length (float s)";
        if(t!=1) return "";
        switch(off){ case 0x28: return "frames A"; case 0x2C: return "bytes A"; case 0x30: return "frames B"; case 0x34: return "bytes B";
                     case 0x38: return "byte rate"; case 0x3C: return "rate"; case 0x40: return "bits"; case 0x44: return "channels"; case 0x48: return "codec"; }
        return "";
    }
    switch(off){
    case 0x28: return t==1? "loop" : "";
    case 0x30: return t==1? "intro frames" : ""; case 0x38: return t==1? "loop frames" : "";
    case 0x34: return t==1? "intro bytes" : "";
    case 0x3C: return t==1? "loop bytes" : "";
    case 0x40: return t==1? "byte rate" : ""; case 0x44: return t==1? "rate" : "";
    case 0x48: return t==1? "bits" : ""; case 0x4C: return t==1? "channels" : "";
    case 0x50: return t==1? "codec" : "";
    }
    if(off==0x18 && t==8) return "length (16.16 s)";
    if((off==0x24||off==0x2C) && t==1) return "external";
    return "";
}
int op_ct_set_word(DareProj *p, int b, int ev, uint32_t uid, int off, uint32_t value){
    DmBank *B; if(op_bank_any(p,b,&B)) return 1;
    if(dp_model(p)->dialect==DM_SC1) return op_fail("raw words are for Chaos Theory and Double Agent; an SC1 record is edited through its own fields");
    uint8_t *rec=NULL;
    if(ev){ int i=dm_ev_index(B,uid); if(i<0) return op_fail("that event is not in sound map %s",B->name); rec=B->ev[i].rec; }
    else  { int i=dm_res_index(B,uid); if(i<0) return op_fail("that resource is not in sound map %s",B->name); rec=B->rs[i].rec; }
    const char *why=op_ct_word_locked(B,ev,rec,off);
    if(why) return op_fail("+0x%02X cannot be set: %s",(unsigned)off,why);
    if(rd32(rec,(size_t)off)==value) return 0;
    char label[64]; snprintf(label,sizeof label,"%s word +0x%02X",ev?"Event":"Resource",(unsigned)off);
    STEP(label); dp_touch(p,b);
    if(ev){ int i=dm_ev_index(B,uid); wr32(B->ev[i].rec,(size_t)off,value); }
    else  { int i=dm_res_index(B,uid); wr32(B->rs[i].rec,(size_t)off,value); }
    DONE();
}

int op_set_event_word(DareProj *p, int b, uint32_t ev, int off, uint32_t value){
    DmBank *B; DmEvent *e; if(op_ev(p,b,ev,&B,&e)) return 1;
    if(off!=0x0C && off!=0x10 && off!=0x14 && off!=0x18) return op_fail("an event's editable words are +0x0C..+0x18");
    if(off==0x0C && rd32(e->rec,4)==4) return op_fail("a StopGo's +0x0C is the event it starts");
    STEP("Event word"); dp_touch(p,b); wr32(e->rec,(size_t)off,value);
    if(off==0x0C) e->b.raw=value;
    DONE();
}

/* Chaos Theory's numbering: 2 Sequence, 3 Switch, 4 Random, 5 Theme. The unnamed element words are zero in a
 * new element: CT's are (nearly) always 0, DA's read as leftover memory */
static int ct_pool(DareProj *p, int b, uint32_t res, DmBank **B, DmRes **r, int *n){
    if(op_res_edit(p,b,res,B,r)) return 1;
    uint32_t et=rd32((*r)->rec,4);
    if(et==7) return op_fail("a MultiLayer's layers are fixed");
    if(et<2 || et>5) return op_fail("only a Sequence, Switch, Random or Theme holds elements");
    DmNode *x=dm_node_of(*B,*r);
    uint32_t st=(uint32_t)dm_elem_stride(*B,*r), cnt=rd32((*r)->rec,(*B)->ct==2? ((et==2||et==5)? 0x2C : 0x1C) : ((et==2||et==5)? 0x28 : 0x18));
    if(!x || x->et!=et || (uint64_t)cnt*st>x->n) return op_fail("this resource's elements are not where its record says");
    *n=(int)cnt; return 0;
}
static int ct_is(DareProj *p){ DmModel *m=dp_model(p); return m && m->dialect!=DM_SC1; }
static int ct_elem_value(DareProj *p, int b, uint32_t res, int k, uint32_t value){
    DmBank *B; DmRes *r; int n; if(ct_pool(p,b,res,&B,&r,&n)) return 1;
    uint32_t et=rd32(r->rec,4);
    if(et==2) return op_fail("a Sequence's steps are its order");
    if(k<0||k>=n) return op_fail("no element %d",k);
    if(et==4 && (int32_t)value<0) return op_fail("a weight is 0 or more");
    if(et==5 && ((int32_t)value<=0 || value>(3600u<<16))) return op_fail("a Theme part lasts 0..3600 s");
    STEP("Element value"); dp_touch(p,b); dm_elem_set_value(B,r,k,value); DONE();
}
static int ct_elem_move(DareProj *p, int b, uint32_t res, int k, int to){
    DmBank *B; DmRes *r; int n; if(ct_pool(p,b,res,&B,&r,&n)) return 1;
    if(k<0||k>=n||to<0||to>=n) return op_fail("no element %d",k<0||k>=n? k : to);
    if(k==to) return 0;
    int st=dm_elem_stride(B,r); DmNode *x=dm_node_of(B,r);
    uint8_t el[64]; memcpy(el,x->bytes+(size_t)k*(size_t)st,(size_t)st);
    int fix=0; uint32_t t=dm_elem_target(B,r,k,&fix);
    if(!t) return op_fail("element %d names nothing this project can follow",k);
    STEP("Move element"); dp_touch(p,b);
    dm_elem_remove(B,r,k); dm_ct_elem_insert(B,r,to,el,t,fix);
    DONE();
}
static int ct_elem_remove_op(DareProj *p, int b, uint32_t res, int k){
    DmBank *B; DmRes *r; int n; if(ct_pool(p,b,res,&B,&r,&n)) return 1;
    if(k<0||k>=n) return op_fail("no element %d",k);
    if(n<=1) return op_fail("a resource needs at least one element; remove the resource instead");
    STEP("Remove element"); dp_touch(p,b); dm_elem_remove(B,r,k); DONE();
}
/* value 0 picks one: a Random's mean weight (1.0 when empty), a Switch's next free case, a Theme part the
 * duration of a part playing the same Sample, else that Sample's length */
static int ct_elem_add(DareProj *p, int b, uint32_t res, uint32_t member, uint32_t value){
    DmBank *B; DmRes *r; int n; if(ct_pool(p,b,res,&B,&r,&n)) return 1;
    uint32_t et=rd32(r->rec,4);
    if(n>=64) return op_fail("a resource holds at most 64 elements");
    int mi=dm_res_index(B,member); if(mi<0) return op_fail("that resource is not in this sound map");
    if(member==res) return op_fail("a resource cannot hold itself");
    uint32_t mt=rd32(B->rs[mi].rec,4);
    if(et==5 && mt!=1) return op_fail("a Theme part plays a Sample (every part in the retail containers does)");
    /* a member that (through its own elements) reaches this resource would make a cycle */
    { uint8_t *mark=(uint8_t*)calloc((size_t)B->nrs+1,1); int ri=dm_res_index(B,res);
      if(mark){ op_closure(B,mi,mark); int cyc= ri>=0 && mark[ri]; free(mark); if(cyc) return op_fail("that resource already plays this one: adding it would loop"); } }
    int st=dm_elem_stride(B,r); DmNode *x=dm_node_of(B,r);
    uint32_t vo= et==3||et==4? 4u : et==5? (B->ct==2? 12u : 16u) : 0u;
    if(!value && et==4){ uint64_t sum=0; for(int i=0;i<n;i++) sum+=rd32(x->bytes,(size_t)i*(size_t)st+4); value= n? (uint32_t)(sum/(uint64_t)n) : 0x10000u; if(!value) value=0x10000u; }
    if(!value && et==3){ uint32_t mx=0; int any=0; for(int i=0;i<n;i++){ uint32_t c=rd32(x->bytes,(size_t)i*(size_t)st+4); if(!any||c>mx){ mx=c; any=1; } } value= any? mx+1 : 0; }
    if(!value && et==5){
        uint32_t vals[64]; int nm=dm_members(B,r,NULL,vals,64);
        for(int i=0;i<n && i<nm && !value;i++) if(dm_elem_target(B,r,i,NULL)==member) value=vals[i];
        if(!value){ const uint8_t *s=B->rs[mi].rec;
            uint32_t fr= B->ct==2? rd32(s,0x28)+rd32(s,0x30) : rd32(s,0x30)+rd32(s,0x38), hz= B->ct==2? rd32(s,0x3C) : rd32(s,0x44);
            if(hz) value=(uint32_t)(((uint64_t)fr<<16)/hz); }
        if(!value) value=30u<<16;
    }
    uint8_t el[64]; memset(el,0,sizeof el);
    STEP("Add element"); dp_touch(p,b);
    dm_elem_insert(B,r,n,el,member);
    if(vo){ if(et==5) dm_elem_set_value(B,r,n,value); else wr32(dm_node_of(B,r)->bytes,(size_t)n*(size_t)st+vo,value); }
    DONE();
}
/* a Random's weights scaled to total 1.0 (16.16), the share of each kept */
static int ct_rebalance(DareProj *p, int b, uint32_t res){
    DmBank *B; DmRes *r; int n; if(ct_pool(p,b,res,&B,&r,&n)) return 1;
    if(rd32(r->rec,4)!=4) return op_fail("only a Random has weights");
    if(!n) return 0;
    int st=dm_elem_stride(B,r); DmNode *x=dm_node_of(B,r);
    uint64_t sum=0; for(int i=0;i<n;i++){ int32_t v=(int32_t)rd32(x->bytes,(size_t)i*(size_t)st+4); if(v>0) sum+=(uint32_t)v; }
    STEP("Rebalance"); dp_touch(p,b);
    uint32_t acc=0;
    for(int i=0;i<n;i++){ int32_t v=(int32_t)rd32(x->bytes,(size_t)i*(size_t)st+4); uint32_t w= sum? (uint32_t)(((uint64_t)(v>0?v:0)*65536u)/sum) : 65536u/(uint32_t)n;
        if(i==n-1) w=65536u-acc; acc+=w; wr32(x->bytes,(size_t)i*(size_t)st+4,w); }
    DONE();
}

static int pool_of(DareProj *p, int b, uint32_t res, DmBank **B, DmRes **r, DmNode **x){
    if(op_res(p,b,res,B,r)) return 1;
    uint32_t et=rd32((*r)->rec,4);
    if(et==14) return op_fail("a MultiLayer's layers are fixed");
    if(et!=4 && et!=8 && et!=10 && et!=12) return op_fail("only a Random, Switch, Sequence or Theme holds elements");
    *x=dm_node_of(*B,*r); if(!*x || !(*x)->stride) return op_fail("this resource's elements are not where its record says");
    return 0;
}
int op_elem_set_value(DareProj *p, int b, uint32_t res, int k, uint32_t value){
    if(ct_is(p)) return ct_elem_value(p,b,res,k,value);
    DmBank *B; DmRes *r; DmNode *x; if(pool_of(p,b,res,&B,&r,&x)) return 1;
    if(x->et==4) return op_fail("a Sequence's steps are its order");
    if(k<0 || (uint32_t)k>=x->n/x->stride) return op_fail("no element %d",k);
    STEP("Element value"); dp_touch(p,b); dm_elem_set_value(B,r,k,value); DONE();
}
static uint32_t elem_target(const DmNode *x, int k){ uint32_t at=(uint32_t)k*x->stride; for(int w=0;w<x->nw;w++) if(x->w[w].off==at && x->w[w].kind==DM_W_RES) return x->w[w].v; return 0; }
int op_elem_move(DareProj *p, int b, uint32_t res, int k, int to){
    if(ct_is(p)) return ct_elem_move(p,b,res,k,to);
    DmBank *B; DmRes *r; DmNode *x; if(pool_of(p,b,res,&B,&r,&x)) return 1;
    int n=(int)(x->n/x->stride);
    if(k<0||k>=n||to<0||to>=n) return op_fail("no element %d",k<0||k>=n? k : to);
    if(k==to) return 0;
    STEP("Move element"); dp_touch(p,b);
    uint8_t el[64]; memcpy(el,x->bytes+(size_t)k*x->stride,x->stride); uint32_t t=elem_target(x,k);
    dm_elem_remove(B,r,k); dm_elem_insert(B,r,to,el,t);
    DONE();
}
int op_elem_remove(DareProj *p, int b, uint32_t res, int k){
    if(ct_is(p)) return ct_elem_remove_op(p,b,res,k);
    DmBank *B; DmRes *r; DmNode *x; if(pool_of(p,b,res,&B,&r,&x)) return 1;
    int n=(int)(x->n/x->stride);
    if(k<0||k>=n) return op_fail("no element %d",k);
    if(n<=1) return op_fail("a resource needs at least one element; remove the resource instead");
    STEP("Remove element"); dp_touch(p,b); dm_elem_remove(B,r,k); DONE();
}
int op_elem_add(DareProj *p, int b, uint32_t res, uint32_t member, uint32_t value){
    if(ct_is(p)) return ct_elem_add(p,b,res,member,value);
    DmBank *B; DmRes *r; DmNode *x; if(pool_of(p,b,res,&B,&r,&x)) return 1;
    int n=(int)(x->n/x->stride);
    if(n>=64) return op_fail("a resource holds at most 64 elements");
    int mi=dm_res_index(B,member); if(mi<0) return op_fail("that resource is not in this sound map");
    if(member==res) return op_fail("a resource cannot hold itself");
    uint8_t el[64]; memset(el,0,sizeof el);
    if(x->et==12){
        /* a Theme part streams one MultiTrack for its duration (16.16 s): a part of the same
         * segment repeats its duration, else the segment's own length */
        if(rd32(B->rs[mi].rec,4)!=13) return op_fail("a Theme part plays a MultiTrack");
        if(n) memcpy(el,x->bytes,52);
        if(!value) for(int i=0;i<n && !value;i++) if(elem_target(x,i)==member) value=rd32(x->bytes,(size_t)i*52+28);
        if(!value){ DmNode *d=dm_node_of(B,&B->rs[mi]);
            if(d && d->n>=24){ uint32_t f=rd32(d->bytes,0), fr=rd32(d->bytes,20); if(f) value=(uint32_t)(((uint64_t)fr<<16)/f); } }
        if(!value && n) value=rd32(x->bytes,28);
        if(!value) value=30u<<16;
    }
    STEP("Add element"); dp_touch(p,b);
    dm_elem_insert(B,r,n,el,member);
    if(x->et!=4) dm_elem_set_value(B,r,n,value);
    DONE();
}
int op_rebalance(DareProj *p, int b, uint32_t res){
    if(ct_is(p)) return ct_rebalance(p,b,res);
    DmBank *B; DmRes *r; DmNode *x; if(pool_of(p,b,res,&B,&r,&x)) return 1;
    if(x->et!=10) return op_fail("only a Random has probabilities");
    int n=(int)(x->n/12); if(!n) return 0;
    uint64_t sum=0; for(int i=0;i<n;i++){ int32_t v=(int32_t)rd32(x->bytes,(size_t)i*12+4); if(v>0) sum+=(uint32_t)v; }
    STEP("Rebalance"); dp_touch(p,b);
    uint32_t acc=0;
    for(int i=0;i<n;i++){ int32_t v=(int32_t)rd32(x->bytes,(size_t)i*12+4); uint32_t w= sum? (uint32_t)(((uint64_t)(v>0?v:0)*65536u)/sum) : 65536u/(uint32_t)n;
        if(i==n-1) w=65536u-acc; acc+=w; wr32(x->bytes,(size_t)i*12+4,w); }
    DONE();
}

/* record templates for banks with nothing to clone */
#define T_VOL_EVT  "020023000a000000000000000000a0ff00000000000000000000000000000000fefffffffefffffffefffffffeffffff00000000010000000100000000000000010000000100000000000000010000000000000000000000"
#define T_PLAY_EVT "b003c800010000006d00000000000000000001000000000000000000fffffffffefffffffefffffffefffffffeffffff00000000010000000100000001000000010000000100000000000000010000000000000000000000"
/* over an external resource the shape differs: +0x30 = 100 and +0x3c = 0 */
#define T_PLAY_EXT "2a003c00010000000c00004000000000000001000000000000000000fffffffffefffffffefffffffefffffffeffffff64000000010000000100000000000000010000000100000020b14c00010000000000000000000000"
#define T_STOP_EVT "3900010002000000000000000080000000000000000000000000ffff00000000010000000100000000000000010000000100000000000000010000000100000001000000010000000100000000000000010000000000000000000000"
#define T_PCM_RES  "4a00c8000100000001000000384a000000000000000000000000000001000000010000000100000000000000000000001c250000384a0000000000000000000044ac0000225600001000010001000000534e534f46545f312e7761760000000000000000000000000000000000000000000000000000000001000000ffffffff"
#define T_RANDOM   "20000a000a0000000100000080370000ffffffff00000000000000000300000000000000000000000000000000000000c01b00008037000000000000000000008858010044ac000010000100010000000000000000000000000000000000000000000000000000000000000000000000000000000000000001000000ffffffff"
#define T_SWITCH   "360006000800000001000000f6a10000ffffffff00000000000000000300000002000000010000000000000000000000fb500000f6a10000000000000000000044ac00002256000010000100010000000000000000000000000000000000000000000000000000000000000000000000000000000000000001000000ffffffff"
#define T_SILENCE  "410009000f000000010000003c0c00000000000000000000000000003333000000000000010000000000000000000000bc1500003c0c0000000000000000000044ac000022560000100001000100000073696c656e636500000000000000000000000000000000000000000000000000000000000000000000000000ffffffff"
#define T_SEQUENCE "17001d00040000000100000000000000ffffffff000000000000000001000000000000000100000000000000020000000000feff00000000000000000000000044ac00002256000010000100010000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000ffffffff"

uint32_t op_mint_res_id(DareProj *p, int b, uint32_t pkg){
    DmBank *B; if(op_bank(p,b,&B)) return 0;
    for(uint32_t n=0x8000;n<0xFFFF;n++){ uint32_t id=(pkg<<16)|n; if(op_res_by_id(B,id)<0) return id; }
    return (pkg<<16)|0xFFFF;
}

int op_add_silence_in(DareProj *p, int b, uint32_t pkg, uint32_t s16, uint32_t *out){
    if(dia_ct(p)) return ct_add_silence_in(p,b,pkg,s16,out);
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(s16==0 || s16>(600u<<16)) return op_fail("a Silence is 0..600 s");
    uint32_t id=op_mint_res_id(p,b,pkg);
    dp_touch(p,b);
    DmRes *r=dm_new_res(dp_model(p),B,-1); op_unhex(T_SILENCE,r->rec,DM_S2);
    wr32(r->rec,0,id); wr32(r->rec,0x1C,s16);
    if(out) *out=r->uid;
    return 0;
}
int op_add_silence(DareProj *p, int b, uint32_t pkg, uint32_t s16, uint32_t *out){
    STEP("New Silence"); if(op_add_silence_in(p,b,pkg,s16,out)){ dp_cancel(p); return 1; } DONE();
}

int op_add_pool_in(DareProj *p, int b, uint32_t et, uint32_t pkg, const char *nick, const uint32_t *mem, int n, uint32_t *out){
    if(dia_ct(p)) return ct_add_pool_in(p,b,et,pkg,mem,n,out);
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(et!=10 && et!=8 && et!=4) return op_fail("a Random (10), Switch (8) or Sequence (4) can be made; type %u cannot",et);
    if(n<1) return op_fail("a resource needs at least one element");
    if(n>64) return op_fail("a resource holds at most 64 elements");
    for(int k=0;k<n;k++) if(dm_res_index(B,mem[k])<0) return op_fail("an element is not in this sound map");
    uint32_t id=op_mint_res_id(p,b,pkg);
    dp_touch(p,b);
    DmModel *m=dp_model(p);
    DmNode *x=dm_new_node(m,B,-1); uint32_t nu=x->uid;
    x->et=et; x->stride= et==10? 12 : et==8? 8 : 4;
    DmRes *r=dm_new_res(m,B,-1); op_unhex(et==10? T_RANDOM : et==8? T_SWITCH : T_SEQUENCE,r->rec,DM_S2);
    wr32(r->rec,0,id); r->node=nu;
    { char nm[64]; snprintf(nm,sizeof nm,"%s",nick&&*nick? nick : "pool"); op_set_res_name(r,nm); }
    if(et==4) wr32(r->rec,0x24,(uint32_t)(n-1));
    uint32_t w= 65536u/(uint32_t)n;
    for(int k=0;k<n;k++){
        uint8_t el[12]={0};
        dm_elem_insert(B,r,k,el,mem[k]);
        if(et==10) dm_elem_set_value(B,r,k, k+1<n? w : 65536u-w*(uint32_t)(n-1));
        else if(et==8) dm_elem_set_value(B,r,k,(uint32_t)k);
    }
    if(out) *out=r->uid;
    return 0;
}
int op_add_pool(DareProj *p, int b, uint32_t et, uint32_t pkg, const char *nick, const uint32_t *mem, int n, uint32_t *out){
    STEP(et==10? "New Random" : et==8? "New Switch" : "New Sequence");
    if(op_add_pool_in(p,b,et,pkg,nick,mem,n,out)){ dp_cancel(p); return 1; } DONE();
}

int op_pool_set(DareProj *p, int b, uint32_t et, uint32_t pkg, uint32_t pool, uint32_t play, const char *new_play,
                const char *name, const DarePoolItem *it, int n, uint32_t *out){
    op_clear_error();
    if(op_ct_refuse(p)) return 1;
    if(et!=10 && et!=8 && et!=4) return op_fail("a Random (10), Switch (8) or Sequence (4) can be set; type %u cannot",et);
    const char *kind= et==10? "Random" : et==8? "Switch" : "Sequence";
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(n<1) return op_fail("a %s needs at least one sound",kind);
    if(n>64) return op_fail("a %s holds at most 64 sounds",kind);
    uint32_t old_n=0; int step_word=1;
    if(pool){ DmRes *r; if(op_res(p,b,pool,&B,&r)) return 1; if(rd32(r->rec,4)!=et) return op_fail("that resource is not a %s",kind);
              old_n=(uint32_t)dm_elem_count(B,r); step_word= et!=4 || rd32(r->rec,0x24)==old_n-1; }
    if(play){ int i=dm_ev_index(B,play); if(i<0) return op_fail("that event is not in sound map %s",B->name);
              if(rd32(B->ev[i].rec,4)!=1) return op_fail("only a Play plays a %s",kind); }
    /* new_play: a Play of that name in the package plays the pool -- its name is minted first, as an
     * import's are; a name that already plays something here is refused */
    uint32_t pid=0;
    if(!play && new_play && *new_play){
        for(const char *c=new_play;*c;c++)
            if(!((*c>='a'&&*c<='z')||(*c>='A'&&*c<='Z')||(*c>='0'&&*c<='9')||*c=='_')) return op_fail("%s: an event name takes letters, digits and _ only",new_play);
        const char *pn=dp_package_name(p,pkg,B->name); if(!pn) return op_fail("no UAX package is known for package 0x%04x",pkg);
        char full[200]; snprintf(full,sizeof full,"%s.%s",pn,new_play);
        for(int k=0;k<dp_nsym(p) && !pid;k++){ uint32_t s; const char *nm=dp_sym_at(p,k,&s); if(s && nm && !strcasecmp(nm,full)) pid=s; }
        if(pid && op_ev_by_id(B,pid)>=0) return op_fail("%s already plays a sound",full);
        if(!pid && op_ct_mint_event(p,pkg,B->name,new_play,&pid,NULL,0)) return 1;
        op_bank(p,b,&B);
    }
    uint32_t mem[64]; uint64_t sum=0;
    for(int k=0;k<n;k++) sum+=it[k].value;
    char lbl[32]; snprintf(lbl,sizeof lbl,"%s %s",pool? "Edit" : "New",kind); STEP(lbl);
    for(int k=0;k<n;k++){
        if(it[k].res){ if(dm_res_index(B,it[k].res)<0){ dp_cancel(p); return op_fail("a sound is not in this sound map"); } mem[k]=it[k].res; }
        else if(et!=10){ dp_cancel(p); return op_fail("only a Random makes its own Silence"); }
        else if(op_add_silence_in(p,b,pkg,1u<<16,&mem[k])){ char e[600]; snprintf(e,sizeof e,"%s",op_error()); dp_cancel(p); return op_fail("%s",e); }
    }
    if(!pool && op_add_pool_in(p,b,et,pkg,name,mem,n,&pool)){ char e[600]; snprintf(e,sizeof e,"%s",op_error()); dp_cancel(p); return op_fail("%s",e); }
    /* a new resource can move the bank's arrays: looked up again after them */
    op_bank(p,b,&B); dp_touch(p,b);
    DmRes *r=&B->rs[dm_res_index(B,pool)];
    /* a kept element keeps its own bytes (a Random's +8 word is 1 on some retail elements) */
    DmNode *x=dm_node_of(B,r); const uint32_t st= x? x->stride : 0;
    uint8_t keep[64][12]; uint32_t kuid[64]; int nk=0;
    for(int k=0;x && st<=12 && k<(int)old_n && nk<64;k++){ kuid[nk]=dm_elem_target(B,r,k,NULL); memcpy(keep[nk++],x->bytes+(size_t)k*st,st); }
    while(dm_elem_count(B,r)>0) dm_elem_remove(B,r,0);
    uint32_t acc=0;
    for(int k=0;k<n;k++){
        if(mem[k]==pool){ dp_cancel(p); return op_fail("a %s cannot hold itself",kind); }
        uint8_t el[12]={0};
        for(int q=0;q<nk;q++) if(kuid[q]==mem[k]){ memcpy(el,keep[q],st); kuid[q]=0; break; }
        dm_elem_insert(B,r,k,el,mem[k]);
        if(et==10){ uint32_t w= sum? (uint32_t)(((uint64_t)it[k].value*65536u)/sum) : 65536u/(uint32_t)n;
                    if(k==n-1) w=65536u-acc; acc+=w; dm_elem_set_value(B,r,k,w); }
        else if(et==8) dm_elem_set_value(B,r,k,it[k].value);
    }
    /* +0x24 is steps - 1 on most retail Sequences; one that held something else keeps it */
    if(et==4 && step_word) wr32(r->rec,0x24,(uint32_t)(n-1));
    if(name && *name) op_set_res_name(r,name);
    if(play){ DmEvent *e=&B->ev[dm_ev_index(B,play)]; e->a.kind=DM_REF_RES; e->a.uid=pool; }
    else if(pid && op_add_play_in(p,b,pid,pool,NULL)){ char e[600]; snprintf(e,sizeof e,"%s",op_error()); dp_cancel(p); return op_fail("%s",e); }
    if(out) *out=pool;
    DONE();
}

/* the stored rate is the WAV's taken back through the package's pitch: the engine plays the record at
 * freq x pitch, and the WAV is authored as it should sound */
int op_add_sample_in(DareProj *p, int b, uint32_t pkg, const char *wav, const char *nickname, uint32_t *out){
    if(dia_ct(p)) return ct_add_sample_in(p,b,pkg,wav,out);
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    long fr; int ch, rate; int16_t *pcm=op_read_wav(wav,&fr,&ch,&rate);
    if(!pcm) return op_fail("%s is not a 16-bit PCM WAV",wav);
    if(ch!=1){ free(pcm); return op_fail("%s: %d channels; an inline sample is mono",wav,ch); }
    if(fr<=0){ free(pcm); return op_fail("%s holds no samples",wav); }
    {   int ima=0, pc=0;
        for(int i=0;i<B->nrs;i++) if(B->rs[i].inl){ uint32_t c=rd32(B->rs[i].rec,0x4C); if(c==4) ima++; else if(c==1) pc++; }
        if(ima && !pc){ free(pcm); return op_fail("this sound map's inline samples are type-3 IMA (a voice map); a PCM sample is for an SM0 sound map"); } }
    int tpl=-1; for(int i=0;i<B->nrs && tpl<0;i++) if(B->rs[i].inl && rd32(B->rs[i].rec,0x4C)==1) tpl=i;
    uint8_t rec[DM_S2]; if(tpl>=0) memcpy(rec,B->rs[tpl].rec,DM_S2); else op_unhex(T_PCM_RES,rec,DM_S2);
    uint32_t id=op_mint_res_id(p,b,pkg);
    char nick[64]; snprintf(nick,sizeof nick,"%s",nickname&&*nickname? nickname : "newsound");
    for(char *c=nick;*c;c++) if(*c=='"'||*c=='\\'||*c=='/'||*c==' ') *c='_';
    uint32_t pit=op_pkg_pitch(B,pkg);
    uint32_t nfreq=(uint32_t)(((uint64_t)(uint32_t)rate*65536u+pit/2)/pit);
    uint32_t bytes=(uint32_t)fr*2;
    dp_touch(p,b);
    DmModel *m=dp_model(p);
    uint32_t blob=dm_blob_add(m,(const uint8_t*)pcm,bytes); free(pcm);
    B=&m->b[b];
    DmRes *r=dm_new_res(m,B,-1); memcpy(r->rec,rec,DM_S2);
    wr32(r->rec,0,id); wr32(r->rec,4,1);
    { char nm[80]; snprintf(nm,sizeof nm,"%s.wav",nick); op_set_res_name(r,nm); }
    wr32(r->rec,0x0C,bytes); wr32(r->rec,0x18,0); wr32(r->rec,0x2C,0);
    wr32(r->rec,0x30,(uint32_t)fr); wr32(r->rec,0x34,bytes); wr32(r->rec,0x38,0); wr32(r->rec,0x3C,0);
    wr32(r->rec,0x40,nfreq*2); wr32(r->rec,0x44,nfreq); wr32(r->rec,0x48,(1u<<16)|16u); wr32(r->rec,0x4C,1);
    r->inl=1; r->body.blob=blob; r->body.off=0; r->body.n=bytes; r->padn=(uint8_t)(((bytes+3u)&~3u)-bytes); memset(r->pad,0,3);
    r->node=0;
    if(out) *out=r->uid;
    return 0;
}
int op_add_sample(DareProj *p, int b, uint32_t pkg, const char *wav, const char *nickname, uint32_t *out){
    STEP("New Sample"); if(op_add_sample_in(p,b,pkg,wav,nickname,out)){ dp_cancel(p); return 1; } DONE();
}
/* an inline PCM Sample's audio from a 16-bit mono WAV, as an import writes it. The record keeps its
 * id, name, level and playback mode, so what plays it is unchanged; a looping one loops all of it. */
int op_replace_sample_wav(DareProj *p, int b, uint32_t res, const char *wav){
    op_clear_error();
    if(op_ct_refuse(p)) return 1;
    DmBank *B; DmRes *r; if(op_res(p,b,res,&B,&r)) return 1;
    if(rd32(r->rec,4)!=1 || !r->inl || rd32(r->rec,0x4C)!=1) return op_fail("only an inline PCM Sample takes a WAV here");
    long fr; int ch, rate; int16_t *pcm=op_read_wav(wav,&fr,&ch,&rate);
    if(!pcm) return op_fail("%s is not a 16-bit PCM WAV",wav);
    if(ch!=1){ free(pcm); return op_fail("%s: %d channels; an inline sample is mono",wav,ch); }
    if(fr<=0){ free(pcm); return op_fail("%s holds no samples",wav); }
    const uint32_t pit=op_pkg_pitch(B,rd32(r->rec,0)>>16);
    const uint32_t nfreq=(uint32_t)(((uint64_t)(uint32_t)rate*65536u+pit/2)/pit), bytes=(uint32_t)fr*2;
    const int loops= rd32(r->rec,0x38)!=0;
    STEP("Replace audio"); dp_touch(p,b);
    DmModel *m=dp_model(p);
    uint32_t blob=dm_blob_add(m,(const uint8_t*)pcm,bytes); free(pcm);
    /* the blob add can move the banks: the record is found again */
    op_res(p,b,res,&B,&r);
    wr32(r->rec,0x0C,bytes);
    wr32(r->rec,0x30,loops? 0 : (uint32_t)fr); wr32(r->rec,0x34,bytes); wr32(r->rec,0x38,loops? (uint32_t)fr : 0); wr32(r->rec,0x3C,0);
    wr32(r->rec,0x40,nfreq*2); wr32(r->rec,0x44,nfreq);
    r->body.blob=blob; r->body.off=0; r->body.n=bytes; r->padn=(uint8_t)(((bytes+3u)&~3u)-bytes); memset(r->pad,0,3);
    DONE();
}

/* a new event's record: the bank's own first event of that kind (a Play over the same storage)
 * else the template; the words this op sets are written over it */
static void event_template(const DmBank *B, uint32_t type, int ext, uint8_t *rec){
    for(int i=0;i<B->nev;i++){ const DmEvent *e=&B->ev[i]; if(rd32(e->rec,4)!=type) continue;
        if(type==1){ if(e->a.kind!=DM_REF_RES) continue; int t=dm_res_index(B,e->a.uid); if(t<0 || op_is_external(&B->rs[t])!=ext) continue; }
        memcpy(rec,e->rec,DM_S1); return; }
    op_unhex(type==1? (ext? T_PLAY_EXT : T_PLAY_EVT) : type==2? T_STOP_EVT : T_VOL_EVT, rec, DM_S1);
}
int op_add_play_in(DareProj *p, int b, uint32_t id, uint32_t res, uint32_t *out){
    if(dia_ct(p)) return ct_add_play_in(p,b,id,res,out);
    DmBank *B; DmRes *r; if(op_res(p,b,res,&B,&r)) return 1;
    if(op_ev_by_id(B,id)>=0) return op_fail("event 0x%08x is already in this sound map",id);
    uint8_t rec[DM_S1]; event_template(B,1,op_is_external(r),rec);
    dp_touch(p,b);
    DmEvent *e=dm_new_event(dp_model(p),B,-1); memcpy(e->rec,rec,DM_S1);
    wr32(e->rec,0,id); wr32(e->rec,4,1); wr32(e->rec,0x0C,0); wr32(e->rec,0x10,65536); wr32(e->rec,0x14,0); wr32(e->rec,0x18,0);
    e->a.kind=DM_REF_RES; e->a.uid=res; e->a.raw=0; e->b.kind=DM_REF_RAW; e->b.raw=rd32(e->rec,12);
    if(out) *out=e->uid;
    return 0;
}
int op_add_play(DareProj *p, int b, uint32_t id, uint32_t res, uint32_t *out){
    STEP("New Play event"); if(op_add_play_in(p,b,id,res,out)){ dp_cancel(p); return 1; } DONE();
}
/* a Stop (type 2) ending a Play of this bank; fade16 is tdstEvtStop.rFadeDuration and fade_type
 * its eFadeType; +0x14 / +0x18 have no established meaning */
int op_add_stop_in(DareProj *p, int b, uint32_t id, uint32_t target, uint32_t fade16, uint32_t ftype, uint32_t w14, uint32_t mode, uint32_t *out){
    if(dia_ct(p)) return ct_add_stop_in(p,b,id,target,out);
    DmBank *B; DmEvent *t; if(op_ev(p,b,target,&B,&t)) return 1;
    if(op_ev_by_id(B,id)>=0) return op_fail("event 0x%08x is already in this sound map",id);
    if(rd32(t->rec,4)!=1) return op_fail("a Stop ends a Play; 0x%08x is a type-%u event",rd32(t->rec,0),rd32(t->rec,4));
    if(rd32(t->rec,0)==id) return op_fail("a Stop cannot target itself");
    uint8_t rec[DM_S1]; event_template(B,2,0,rec);
    dp_touch(p,b);
    DmEvent *e=dm_new_event(dp_model(p),B,-1); memcpy(e->rec,rec,DM_S1);
    wr32(e->rec,0,id); wr32(e->rec,4,2); wr32(e->rec,0x0C,fade16); wr32(e->rec,0x10,ftype); wr32(e->rec,0x14,w14); wr32(e->rec,0x18,mode);
    e->a.kind=DM_REF_EV; e->a.uid=target; e->a.raw=0; e->b.kind=DM_REF_RAW; e->b.raw=fade16;
    if(out) *out=e->uid;
    return 0;
}
int op_add_stop(DareProj *p, int b, uint32_t id, uint32_t target, uint32_t fade16, uint32_t ftype, uint32_t w14, uint32_t mode, uint32_t *out){
    STEP("New Stop event"); if(op_add_stop_in(p,b,id,target,fade16,ftype,w14,mode,out)){ dp_cancel(p); return 1; } DONE();
}
/* a volume cue (type 10): +0x0C the target (signed 16.16 dB), +0x10 the fade (16.16 s), +0x14 the
 * curve, +0x18 the stream layer it drives; +0x08 is 0 on every retail cue */
int op_add_cue(DareProj *p, int b, uint32_t id, int32_t t16, uint32_t f16, uint32_t curve, uint32_t track, uint32_t *out){
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(op_ev_by_id(B,id)>=0) return op_fail("event 0x%08x is already in this sound map",id);
    if(track>2) return op_fail("a cue drives track 0, 1 or 2, not %u",track);
    uint8_t rec[DM_S1]; event_template(B,10,0,rec);
    STEP("New volume cue"); dp_touch(p,b);
    DmEvent *e=dm_new_event(dp_model(p),B,-1); memcpy(e->rec,rec,DM_S1);
    wr32(e->rec,0,id); wr32(e->rec,4,10); wr32(e->rec,8,0); wr32(e->rec,0x0C,(uint32_t)t16); wr32(e->rec,0x10,f16); wr32(e->rec,0x14,curve); wr32(e->rec,0x18,track);
    e->a.kind=DM_REF_RAW; e->a.raw=0; e->b.kind=DM_REF_RAW; e->b.raw=(uint32_t)t16;
    if(out) *out=e->uid;
    DONE();
}

/* retail's cue shape: Init parks a layer at -96 dB at once, VolIn raises it, VolOut lowers it; a numbered
 * cue (VolOut2, VolIn2 ...) is a partial duck to -6 dB with its family's timing */
static int cue_numbered(const char *pf){ size_t L=strlen(pf); return L>1 && pf[L-1]>='2' && pf[L-1]<='9'; }
static void cue_defaults(const char *prefix, int track, int32_t *t16, uint32_t *f16, uint32_t *curve){
    char fam[32]; size_t L=strlen(prefix); while(L>1 && prefix[L-1]>='2' && prefix[L-1]<='9') L--; if(L>=sizeof fam) L=sizeof fam-1; memcpy(fam,prefix,L); fam[L]=0;
    if(!strcmp(fam,"Init")){ *t16=(int32_t)0xFFA00000; *f16=0; *curve=0; return; }
    if(!strcmp(fam,"VolIn")){ *t16=0; *f16= track==0? 6u<<16 : 3u<<15; *curve= track==0; }
    else { *t16=(int32_t)0xFFA00000; *f16= track==0? 10u<<16 : 3u<<16; *curve= track==0; }
    if(cue_numbered(prefix)) *t16=(int32_t)(-6*65536);
}
void op_cue_defaults(const char *prefix, int track, long *t, long *f, long *c){
    int32_t a=0; uint32_t bb=0, cc=0; cue_defaults(prefix? prefix : "VolOut",track,&a,&bb,&cc);
    if(t) *t=(long)a; if(f) *f=(long)bb; if(c) *c=(long)cc;
}
static int cue_shape(const char *event, const char *stem, char *prefix, size_t pcap, int *track){
    const char *us=strchr(event,'_'); if(!us) return 0;
    size_t pl=(size_t)(us-event); if(!pl || pl>=pcap) return 0;
    memcpy(prefix,event,pl); prefix[pl]=0;
    if(!strcmp(prefix,"Play")||!strcmp(prefix,"Stop")||!strcmp(prefix,"StopGo")) return 0;
    size_t sl=strlen(stem); if(strncmp(us+1,stem,sl)) return 0;
    const char *tr=us+1+sl; if(strncmp(tr,"Track",5)) return 0;
    if(tr[5]<'0'||tr[5]>'9'||tr[6]) return 0;
    *track=tr[5]-'0'; return 1;
}
int op_add_theme_cues_in(DareProj *p, int b, uint32_t theme_id, DmModel *donor, int db, uint32_t donor_theme_id){
    DmBank *B; if(op_bank(p,b,&B)) return -1;
    if(dp_nsym(p)<=0){ op_fail("the project has no UAX names"); return -1; }
    const char *tn=dp_event_name_hint(p,theme_id,B->name);
    if(!tn || !strchr(tn,'.') || strncmp(strchr(tn,'.')+1,"Play_",5)){ op_fail("0x%08x is not a Play_ export of the UAX",theme_id); return -1; }
    char pkg[64], stem[96]; snprintf(pkg,sizeof pkg,"%.*s",(int)(strchr(tn,'.')-tn),tn); snprintf(stem,sizeof stem,"%s",strchr(tn,'.')+6);
    char dstem[96]=""; const DmBank *DB= (donor && db>=0 && db<donor->nb)? &donor->b[db] : NULL;
    if(DB && donor_theme_id){ const char *dn=dp_event_name_hint(p,donor_theme_id,DB->name); if(dn && strchr(dn,'.') && !strncmp(strchr(dn,'.')+1,"Play_",5)) snprintf(dstem,sizeof dstem,"%s",strchr(dn,'.')+6); }
    int added=0;
    for(int i=0;i<dp_nsym(p);i++){
        uint32_t id; const char *nm=dp_sym_at(p,i,&id); const char *dot=strchr(nm,'.'); if(!dot) continue;
        if((size_t)(dot-nm)!=strlen(pkg) || strncmp(nm,pkg,strlen(pkg))) continue;
        char prefix[32]; int track; if(!cue_shape(dot+1,stem,prefix,sizeof prefix,&track)) continue;
        B=&dp_model(p)->b[b];
        if(op_ev_by_id(B,id)>=0) continue;
        int32_t t16; uint32_t f16,cv; cue_defaults(prefix,track,&t16,&f16,&cv);
        if(DB && dstem[0]){ char want[160]; snprintf(want,sizeof want,"%s_%sTrack%d",prefix,dstem,track);
            for(int k=0;k<DB->nev;k++){ if(rd32(DB->ev[k].rec,4)!=10) continue; const char *en=dp_event_name_hint(p,rd32(DB->ev[k].rec,0),DB->name);
                if(!en || !strchr(en,'.') || strcmp(strchr(en,'.')+1,want)) continue;
                t16=(int32_t)rd32(DB->ev[k].rec,0x0C); f16=rd32(DB->ev[k].rec,0x10); cv=rd32(DB->ev[k].rec,0x14); break; } }
        dp_touch(p,b);
        DmEvent rec0; event_template(B,10,0,rec0.rec);
        DmEvent *e=dm_new_event(dp_model(p),B,-1); memcpy(e->rec,rec0.rec,DM_S1);
        wr32(e->rec,0,id); wr32(e->rec,4,10); wr32(e->rec,8,0); wr32(e->rec,0x0C,(uint32_t)t16); wr32(e->rec,0x10,f16); wr32(e->rec,0x14,cv); wr32(e->rec,0x18,(uint32_t)track);
        e->a.kind=DM_REF_RAW; e->a.raw=0; e->b.kind=DM_REF_RAW; e->b.raw=(uint32_t)t16;
        added++;
    }
    return added;
}
int op_add_theme_cues(DareProj *p, int b, uint32_t theme_id, DmModel *donor, int db, uint32_t donor_theme_id){
    STEP("Theme volume cues");
    int n=op_add_theme_cues_in(p,b,theme_id,donor,db,donor_theme_id);
    if(n<0){ dp_cancel(p); return -1; }
    dp_commit(p); return n;
}
int op_set_event_resource(DareProj *p, int b, uint32_t ev, uint32_t res){
    DmBank *B; DmEvent *e;
    if(op_bank_any(p,b,&B)) return 1;
    { int i=dm_ev_index(B,ev); if(i<0) return op_fail("that event is not in sound map %s",B->name); e=&B->ev[i]; }
    if(rd32(e->rec,4)!=1) return op_fail("only a Play plays a resource");
    if(dm_res_index(B,res)<0) return op_fail("that resource is not in this sound map");
    STEP("Event plays another resource"); dp_touch(p,b);
    e->a.kind=DM_REF_RES; e->a.uid=res; DONE();
}
/* two names for one id would fire the same event, so a new name's id is free in every bank of the
 * project and among every UAX name it reads, whichever package holds them (packages share bands) */
uint32_t op_free_event_id(DareProj *p, uint32_t id){
    DmModel *m=dp_model(p); const uint32_t band=id>>16;
    for(; id && (id>>16)==band; id++){
        int used=0;
        for(int bi=0;bi<m->nb && !used;bi++) used= op_ev_by_id(&m->b[bi],id)>=0;
        for(int i=0;i<dp_nsym(p) && !used;i++){ uint32_t s=0; dp_sym_at(p,i,&s); used= s==id; }
        if(!used) return id; }
    return 0;
}
/* a package is grouped by its band, so one that names no id yet takes a band of its own: the lowest above
 * retail's last (0x0094) that no UAX name and no event of the project uses */
static uint32_t op_free_band(DareProj *p){
    DmModel *m=dp_model(p);
    for(uint32_t b=0x95;b<0xFFFF;b++){
        int used=0;
        for(int i=0;i<dp_nsym(p) && !used;i++){ uint32_t s=0; dp_sym_at(p,i,&s); used= s && (s>>16)==b; }
        for(int bi=0;bi<m->nb && !used;bi++) for(int k=0;k<m->b[bi].nev && !used;k++) used= (rd32(m->b[bi].ev[k].rec,0)>>16)==b;
        if(!used) return b; }
    return 0;
}
uint32_t op_next_name_id(DareProj *p, const DareUaxPkg *u){
    int any=0;
    for(int i=0;i<dare_uaxpkg_count(u) && !any;i++){ uint32_t v=0; dare_uaxpkg_get(u,i,NULL,0,&v,NULL,0); any= v!=0; }
    uint32_t band= any? 0 : op_free_band(p);
    uint32_t id= any? dare_uaxpkg_next_free(u) : band? (band<<16)|1u : 0;
    return id? op_free_event_id(p,id) : 0;
}
/* the names UnrealEd made (id 0) that have no id yet; Special's band-0 names are ids, not stubs */
int op_unbound_names(DareProj *p, char (*names)[128], int cap){
    int n=0;
    for(int i=0;i<dp_nsym(p) && n<cap;i++){
        uint32_t id=0; const char *nm=dp_sym_at(p,i,&id), *dot= nm? strchr(nm,'.') : NULL;
        if(id || !dot) continue;
        int band0=0;
        for(int j=0;j<dp_nsym(p) && !band0;j++){ uint32_t v=0; const char *o=dp_sym_at(p,j,&v);
            band0= v && !(v>>16) && o && !strncmp(o,nm,(size_t)(dot-nm)+1); }
        if(!band0) snprintf(names[n++],128,"%s",nm);
    }
    return n;
}
int op_bind_name(DareProj *p, const char *full, uint32_t *out_id){
    op_clear_error();
    if(op_editable(p)) return 1;
    const char *dot= full? strchr(full,'.') : NULL;
    if(!dot) return op_fail("%s is not a Package.Name",full? full : "");
    char dir[1400]; snprintf(dir,sizeof dir,"%s",dp_uax_dir(p)? dp_uax_dir(p) : "");   /* a copy: the reload below rewrites the project's */
    if(!dir[0]) return op_fail("the project has no UAX folder");
    char path[1600]; snprintf(path,sizeof path,"%s/%.*s.uax",dir,(int)(dot-full),full);
    DareUaxPkg *u=dare_uaxpkg_open(path); if(!u) return op_fail("%s",dare_uaxpkg_error());
    uint32_t id=op_next_name_id(p,u);
    if(!id){ dare_uaxpkg_close(u); return op_fail("no free id left for %s",full); }
    char bak[1600];
    if(dare_uaxpkg_set_id(u,dot+1,id) || dare_uaxpkg_save(u,path,bak,sizeof bak)){ op_fail("%s",dare_uaxpkg_error()); dare_uaxpkg_close(u); return 1; }
    dare_uaxpkg_close(u);
    if(dp_reload_symbols(p,dir)) return op_fail("%s",dp_error(p));
    if(out_id) *out_id=id;
    return 0;
}
int op_new_package(DareProj *p, const char *pkgname, const char *first, uint32_t *out_id){
    op_clear_error();
    if(op_editable(p)) return 1;
    DmModel *m=dp_model(p);
    if(!m || m->dialect==DM_SCDA2X) return op_fail("new packages are made for SC1, Pandora Tomorrow and Chaos Theory projects");
    if(!pkgname || !*pkgname) return op_fail("a new package needs a name");
    char dir[1400]; snprintf(dir,sizeof dir,"%s",dp_uax_dir(p)? dp_uax_dir(p) : "");
    if(!dir[0]) return op_fail("the project has no UAX folder");
    char path[1600]; snprintf(path,sizeof path,"%s/%s.uax",dir,pkgname);
    { FILE *f=fopen(path,"rb"); if(f){ fclose(f); return op_fail("%s.uax already exists",pkgname); } }
    uint32_t b=op_free_band(p), id= b? op_free_event_id(p,(b<<16)|1u) : 0;
    if(!id) return op_fail("no free band left for a new package");
    char why[300]="the UAX folder holds no package to make one from", tried[96]="";
    int rc=1;
    for(int i=0;i<dp_nsym(p) && rc;i++){
        const char *full=dp_sym_at(p,i,NULL), *dot= full? strchr(full,'.') : NULL;
        if(!dot) continue;
        char stem[96]; snprintf(stem,sizeof stem,"%.*s",(int)(dot-full),full);
        if(!strcmp(stem,tried)) continue;
        snprintf(tried,sizeof tried,"%s",stem);
        char tp[1600]; snprintf(tp,sizeof tp,"%s/%s.uax",dir,stem);
        DareUaxPkg *u=dare_uaxpkg_open(tp); if(!u) continue;
        if(dare_uaxpkg_reset(u,pkgname,first,id) || dare_uaxpkg_save(u,path,NULL,0)) snprintf(why,sizeof why,"%s",dare_uaxpkg_error());
        else rc=0;
        dare_uaxpkg_close(u);
        if(rc && why[0]=='\'') break;   /* a refused name fails the same way on every template */
    }
    if(rc) return op_fail("%s.uax: %s",pkgname,why);
    if(dp_reload_symbols(p,dir)) return op_fail("%s",dp_error(p));
    if(out_id) *out_id=id;
    return 0;
}
int op_unused_names(DareProj *p, int b, uint32_t pkg, char (*names)[128], int cap, int do_it){
    op_clear_error();
    if(op_editable(p)) return -1;
    DmBank *B; if(op_bank(p,b,&B)) return -1;
    const char *stem=dp_package_name(p,pkg,B->name);
    if(!stem){ op_fail("no UAX package is known for package 0x%04x",pkg); return -1; }
    char dir[1400]; snprintf(dir,sizeof dir,"%s",dp_uax_dir(p)? dp_uax_dir(p) : "");   /* a copy: the reload rewrites the project's */
    if(!dir[0]){ op_fail("the project has no UAX folder"); return -1; }
    char path[1600]; snprintf(path,sizeof path,"%s/%s.uax",dir,stem);
    DareUaxPkg *u=dare_uaxpkg_open(path); if(!u){ op_fail("%s",dare_uaxpkg_error()); return -1; }
    DmModel *m=dp_model(p); int n=0, rc=0;
    for(int i=0;i<dare_uaxpkg_count(u) && n<cap;i++){ char nm[128], cls[64]; uint32_t id=0;
        dare_uaxpkg_get(u,i,nm,sizeof nm,&id,cls,sizeof cls);
        if(!id || strcmp(cls,"Sound")) continue;
        int used=0; for(int bi=0;bi<m->nb && !used;bi++) used= op_ev_by_id(&m->b[bi],id)>=0;
        if(!used) snprintf(names[n++],128,"%s",nm); }
    if(do_it && n){
        char bak[1700]="";
        for(int k=0;k<n && !rc;k++) if(dare_uaxpkg_remove(u,names[k])) rc=op_fail("%s",dare_uaxpkg_error());
        if(!rc && dare_uaxpkg_save(u,path,bak,sizeof bak)) rc=op_fail("%s",dare_uaxpkg_error());
        dare_uaxpkg_close(u);
        if(rc) return -1;
        if(bak[0]) dare_log(DARE_LOG_INFO,"uax: kept the previous package as %s\n",bak);
        if(dp_reload_symbols(p,dir)){ op_fail("%s",dp_error(p)); return -1; }
        return n;
    }
    dare_uaxpkg_close(u);
    return n;
}
int op_events_unused(DareProj *p, int b, uint32_t pkg, uint32_t *ids, char (*names)[128], int cap){
    DmBank *B; if(op_bank_any(p,b,&B)) return 0;
    int n=0;
    for(int i=0;i<dp_nsym(p) && n<cap;i++){ uint32_t id; const char *nm=dp_sym_at(p,i,&id);
        if(!id || (id>>16)!=pkg || op_ev_by_id(B,id)>=0) continue;
        int dup=0; for(int k=0;k<n;k++) if(ids[k]==id) dup=1; if(dup) continue;
        ids[n]=id; snprintf(names[n],128,"%s",dp_event_name_hint(p,id,B->name)? dp_event_name_hint(p,id,B->name) : nm); n++; }
    return n;
}
/* a package exists in the data only through the ids of what it holds, so an empty one is the
 * project's own note; nothing of it reaches the container until it holds an event */
int op_declare_package(DareProj *p, int b, uint32_t pkg, int declare){
    DmBank *B; if(op_bank_any(p,b,&B)) return 1;
    uint32_t have[256]; int n=0; uint32_t L; const uint8_t *kv=dm_kv_get(&B->kv,"packages",&L);
    for(uint32_t o=0;kv && o+4<=L && n<256;o+=4) have[n++]=rd32(kv,o);
    int at=-1; for(int i=0;i<n;i++) if(have[i]==pkg) at=i;
    if(declare){ if(at>=0) return 0; if(n<256) have[n++]=pkg; } else { if(at<0) return 0; have[at]=have[--n]; }
    STEP(declare? "Declare package" : "Undeclare package"); dp_touch(p,b);
    uint8_t buf[1024]; for(int i=0;i<n;i++) wr32(buf,(size_t)i*4,have[i]);
    dm_kv_set(&B->kv,"packages",n? buf : NULL,(uint32_t)n*4);
    DONE();
}

/* a WAV's file name as a sound name: what is not a letter, digit or underscore becomes '_' */
static void import_stem(const char *path, char *out, size_t cap){
    const char *s=strrchr(path,'\\'), *s2=strrchr(path,'/'); if(s2>s) s=s2; s= s? s+1 : path;
    const char *dot=strrchr(s,'.'); size_t L= dot? (size_t)(dot-s) : strlen(s);
    size_t k=0;
    for(;k<L && k+1<cap;k++){ char c=s[k]; out[k]= ((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_')? c : '_'; }
    out[k]=0;
}
int op_import_sounds(DareProj *p, int b, const char *pkgname, const char *const *wavs, const char *const *names, int n,
                     int stops, uint32_t stop_fade16, int *out_added, int *out_skipped){
    op_clear_error();
    if(out_added) *out_added=0;
    if(out_skipped) *out_skipped=0;
    if(op_ct_refuse(p)) return 1;
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(!pkgname || !*pkgname) return op_fail("a package needs a name");
    if(!wavs || n<1) return op_fail("no WAV to import");
    /* every WAV is read before anything is written, so a bad one changes nothing */
    for(int i=0;i<n;i++){
        long fr; int ch, rate; int16_t *pcm=op_read_wav(wavs[i],&fr,&ch,&rate);
        if(!pcm) return op_fail("%s is not a 16-bit PCM WAV",wavs[i]);
        free(pcm);
        if(ch!=1) return op_fail("%s has %d channels; a sound is mono",wavs[i],ch);
    }
    char (*stem)[64]=(char(*)[64])calloc((size_t)n,64), (*name)[80]=(char(*)[80])calloc((size_t)n,80);
    uint32_t *id=(uint32_t*)calloc((size_t)n*2,sizeof(uint32_t)), *sid=id? id+n : NULL;
    if(!stem || !name || !id){ free(stem); free(name); free(id); return op_fail("out of memory"); }
    for(int i=0;i<n;i++){
        import_stem(wavs[i],stem[i],sizeof stem[i]);
        if(names && names[i] && *names[i]) snprintf(name[i],sizeof name[i],"%s",names[i]);
        else snprintf(name[i],sizeof name[i],"Play_%s",stem[i]);
        for(const char *c=name[i];*c;c++)
            if(!((*c>='a'&&*c<='z')||(*c>='A'&&*c<='Z')||(*c>='0'&&*c<='9')||*c=='_')){
                char bad[96]; snprintf(bad,sizeof bad,"%s",name[i]); free(stem); free(name); free(id);
                return op_fail("%s: a sound name takes letters, digits and _ only",bad); }
    }
    uint32_t pkg=0; const size_t L=strlen(pkgname);
    for(int i=0;i<dp_nsym(p) && !pkg;i++){ uint32_t sid; const char *nm=dp_sym_at(p,i,&sid);
        if(sid && nm && !strncasecmp(nm,pkgname,L) && nm[L]=='.') pkg=sid>>16; }
    int rc=0, skipped=0;
    if(!pkg){ if(op_new_package(p,pkgname,name[0],&id[0])) rc=1; else pkg=id[0]>>16; }
    /* a name already playing something here is skipped; one with no event yet is used */
    for(int i=0;i<n && !rc;i++){
        if(id[i]) continue;
        int dup=0; for(int k=0;k<i && !dup;k++) dup= !strcasecmp(name[k],name[i]);
        char full[200]; snprintf(full,sizeof full,"%s.%s",pkgname,name[i]);
        uint32_t have=0;
        for(int k=0;!dup && k<dp_nsym(p) && !have;k++){ uint32_t sid; const char *nm=dp_sym_at(p,k,&sid); if(sid && nm && !strcasecmp(nm,full)) have=sid; }
        if(dup || (have && op_ev_by_id(B,have)>=0)){ stem[i][0]=0; skipped++; continue; }
        if(have) id[i]=have;
        else if(op_ct_mint_event(p,pkg,B->name,name[i],&id[i],NULL,0)) rc=1;
    }
    /* a Stop_X already stopping something here is left alone */
    for(int i=0;stops && i<n && !rc;i++){
        if(!stem[i][0]) continue;
        char sn[96], full[200]; snprintf(sn,sizeof sn,"Stop_%s",!strncasecmp(name[i],"Play_",5)? name[i]+5 : name[i]);
        snprintf(full,sizeof full,"%s.%s",pkgname,sn);
        uint32_t have=0;
        for(int k=0;k<dp_nsym(p) && !have;k++){ uint32_t s; const char *nm=dp_sym_at(p,k,&s); if(s && nm && !strcasecmp(nm,full)) have=s; }
        if(have && op_ev_by_id(B,have)>=0) continue;
        if(have) sid[i]=have;
        else if(op_ct_mint_event(p,pkg,B->name,sn,&sid[i],NULL,0)) rc=1;
    }
    if(!rc){
        dp_step(p,"Import Sounds");
        int added=0;
        for(int i=0;i<n && !rc;i++){
            if(!stem[i][0]) continue;
            uint32_t res=0, play=0;
            if(op_add_sample_in(p,b,pkg,wavs[i],stem[i],&res) || op_add_play_in(p,b,id[i],res,&play) ||
               (sid[i] && op_add_stop_in(p,b,sid[i],play,stop_fade16,0,0,0,NULL))) rc=1;
            else added++;
        }
        if(rc){ char e[600]; snprintf(e,sizeof e,"%s",op_error()); dp_cancel(p); op_fail("%s",e); }
        else {
            dp_commit(p);
            op_declare_package(p,b,pkg,0);   /* a package made empty by Create > Package holds events now */
            if(out_added) *out_added=added;
        }
    }
    if(out_skipped) *out_skipped=skipped;
    free(stem); free(name); free(id);
    return rc;
}

/* Chaos Theory / Double Agent: a map bank's Play or element can name a fix-bank resource
 * (DM_REF_FIXRES / DM_W_FIXRES); those count as keeping it. Marks them in the fix bank b. */
static int fix_referrers(DmModel *m, int b, uint8_t *keep, uint32_t only){
    if(m->dialect==DM_SC1 || m->b[b].type!=1) return 0;
    const DmBank *F=&m->b[b]; int n=0;
    for(int ob=0;ob<m->nb;ob++){ if(ob==b) continue; const DmBank *O=&m->b[ob];
        for(int i=0;i<O->nev;i++){ const DmRef *rf[2]={&O->ev[i].a,&O->ev[i].b};
            for(int w=0;w<2;w++) if(rf[w]->kind==DM_REF_FIXRES && (!only || rf[w]->uid==only)){ n++; if(keep) op_closure(F,dm_res_index(F,rf[w]->uid),keep); } }
        for(int k=0;k<O->nnd;k++) for(int w=0;w<O->nd[k].nw;w++){ const DmWord *q=&O->nd[k].w[w];
            if(q->kind==DM_W_FIXRES && (!only || q->v==only)){ n++; if(keep) op_closure(F,dm_res_index(F,q->v),keep); } } }
    return n;
}
int op_delete_resource(DareProj *p, int b, uint32_t res){
    DmBank *B; DmRes *r; if(op_res_edit(p,b,res,&B,&r)) return 1;
    if(fix_referrers(dp_model(p),b,NULL,res)) return op_fail("a level's sound map still plays it from the Map Fix");
    char who[96]; int n=op_referrers(B,res,who,sizeof who);
    if(n) return op_fail(n>1? "still played by %s and others" : "still played by %s",who);
    STEP("Remove resource"); dp_touch(p,b); dm_del_res(B,dm_res_index(B,res)); DONE();
}

static int u32_in(const uint32_t *v, int n, uint32_t x){ for(int i=0;i<n;i++) if(v[i]==x) return 1; return 0; }
/* events, the Stops aimed at them (in this bank, and in the others when this is the fix bank),
 * and with with_res whatever only they reached. A resource another kept one holds stays. */
int op_remove_events_in(DareProj *p, int b, const uint32_t *evs, int nin, int with_res, int *out_nev, int *out_nres){
    DmModel *m=dp_model(p); DmBank *B=&m->b[b];
    int cap=nin+B->nev+8; uint32_t *rm=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)cap); int nrm=0;
    for(int i=0;i<nin;i++){ int dup=0; for(int k=0;k<nrm;k++) if(rm[k]==evs[i]) dup=1; if(!dup && dm_ev_index(B,evs[i])>=0) rm[nrm++]=evs[i]; }
    #define IN_RM(u) u32_in(rm,nrm,(u))
    for(int more=1;more;){ more=0;
        for(int i=0;i<B->nev;i++){ const DmEvent *e=&B->ev[i]; if(IN_RM(e->uid)) continue;
            if((e->a.kind==DM_REF_EV && IN_RM(e->a.uid)) || (e->b.kind==DM_REF_EV && IN_RM(e->b.uid))){ rm[nrm++]=e->uid; more=1; } } }
    uint8_t *gone=(uint8_t*)calloc((size_t)B->nrs+1,1), *kept=(uint8_t*)calloc((size_t)B->nrs+1,1);
    for(int i=0;i<B->nev;i++){ const DmEvent *e=&B->ev[i]; if(e->a.kind!=DM_REF_RES) continue;
        op_closure(B,dm_res_index(B,e->a.uid), IN_RM(e->uid)? gone : kept); }
    for(int i=0;i<B->nrs;i++) if(!gone[i]) op_closure(B,i,kept);
    fix_referrers(m,b,kept,0);
    dp_touch(p,b);
    int nev=0, nres=0;
    for(int i=B->nev-1;i>=0;i--) if(IN_RM(B->ev[i].uid)){ dm_del_event(B,i); nev++; }
    if(with_res){
        uint32_t *ru=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(B->nrs+1)); int nru=0;
        for(int i=0;i<B->nrs;i++) if(gone[i] && !kept[i]) ru[nru++]=B->rs[i].uid;
        for(int k=0;k<nru;k++){ dm_del_res(B,dm_res_index(B,ru[k])); nres++; }
        free(ru);
    }
    /* a Stop of another bank aimed into this one (this is fix) goes too */
    if(B->type==1) for(int ob=0;ob<m->nb;ob++){ if(ob==b) continue; DmBank *O=&m->b[ob];
        uint32_t xs[512]; int nx=0;
        for(int i=0;i<O->nev && nx<512;i++){ const DmEvent *e=&O->ev[i];
            if((e->a.kind==DM_REF_FIXEV && IN_RM(e->a.uid)) || (e->b.kind==DM_REF_FIXEV && IN_RM(e->b.uid))) xs[nx++]=e->uid; }
        if(nx){ dp_touch(p,ob); for(int k=0;k<nx;k++){ dm_del_event(O,dm_ev_index(O,xs[k])); nev++; }
            dare_log(DARE_LOG_INFO,"remove: %d Stop(s) of sound map %s aimed at the removed Map Fix event(s) went with them\n",nx,O->name); } }
    #undef IN_RM
    free(gone); free(kept); free(rm);
    if(out_nev) *out_nev=nev; if(out_nres) *out_nres=nres;
    return 0;
}
int op_remove_events(DareProj *p, int b, const uint32_t *evs, int n, int with_res, int *out_nev, int *out_nres){
    if(out_nev) *out_nev=0; if(out_nres) *out_nres=0;
    DmBank *B; if(op_bank_any(p,b,&B)) return 1;
    if(n<=0) return 0;
    STEP(with_res? "Remove event and what only it plays" : "Remove event");
    op_remove_events_in(p,b,evs,n,with_res,out_nev,out_nres);
    DONE();
}
int op_remove_events_by_id(DareProj *p, int b, const uint32_t *ids, int n, int with_res, int *out_nev, int *out_nres){
    DmBank *B; if(op_bank_any(p,b,&B)) return 1;
    uint32_t *u=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(n+1)); int k=0;
    for(int i=0;i<n;i++){ int e=op_ev_by_id(B,ids[i]); if(e>=0) u[k++]=B->ev[e].uid; }
    int rc=op_remove_events(p,b,u,k,with_res,out_nev,out_nres); free(u); return rc;
}
/* a package: its events with what only they play, then whatever of its resources nothing kept
 * reaches -- the unreached ones included. One another package's event reaches stays (*out_kept). */
int op_remove_package(DareProj *p, int b, uint32_t pkg, int *out_nev, int *out_nres, int *out_kept){
    if(out_nev) *out_nev=0; if(out_nres) *out_nres=0; if(out_kept) *out_kept=0;
    DmBank *B; if(op_bank_any(p,b,&B)) return 1;
    STEP("Remove package");
    uint32_t *u=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(B->nev+1)); int n=0;
    for(int i=0;i<B->nev;i++) if((rd32(B->ev[i].rec,0)>>16)==pkg) u[n++]=B->ev[i].uid;
    int nev=0, nres=0;
    if(n) op_remove_events_in(p,b,u,n,1,&nev,&nres);
    free(u);
    dp_touch(p,b); B=&dp_model(p)->b[b];
    uint8_t *kept=(uint8_t*)calloc((size_t)B->nrs+1,1);
    for(int i=0;i<B->nev;i++) if(B->ev[i].a.kind==DM_REF_RES) op_closure(B,dm_res_index(B,B->ev[i].a.uid),kept);
    for(int i=0;i<B->nrs;i++) if((rd32(B->rs[i].rec,0)>>16)!=pkg) op_closure(B,i,kept);
    fix_referrers(dp_model(p),b,kept,0);
    uint32_t *ru=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(B->nrs+1)); int nru=0, keptn=0;
    for(int i=0;i<B->nrs;i++){ if((rd32(B->rs[i].rec,0)>>16)!=pkg) continue; if(kept[i]){ keptn++; continue; } ru[nru++]=B->rs[i].uid; }
    for(int k=0;k<nru;k++){ dm_del_res(B,dm_res_index(B,ru[k])); nres++; }
    free(ru); free(kept);
    {   uint32_t L; const uint8_t *kv=dm_kv_get(&B->kv,"packages",&L); uint32_t have[256]; int nh=0;
        for(uint32_t o=0;kv && o+4<=L && nh<256;o+=4) if(rd32(kv,o)!=pkg) have[nh++]=rd32(kv,o);
        if(kv){ uint8_t buf[1024]; for(int i=0;i<nh;i++) wr32(buf,(size_t)i*4,have[i]); dm_kv_set(&B->kv,"packages",nh? buf : NULL,(uint32_t)nh*4); } }
    if(out_nev) *out_nev=nev; if(out_nres) *out_nres=nres; if(out_kept) *out_kept=keptn;
    DONE();
}
int op_shared_events(DareProj *p, int b, const DmModel *donor, int db, uint32_t *ids, int cap){
    DmBank *B; if(op_bank_any(p,b,&B) || op_donor_fit(p,donor)) return 0;
    if(!donor || db<0 || db>=donor->nb) return 0;
    int n=0;
    for(int i=0;i<B->nev && n<cap;i++){ uint32_t id=rd32(B->ev[i].rec,0); if(op_ev_by_id(&donor->b[db],id)>=0) ids[n++]=id; }
    return n;
}

/* the name a bank may carry: the descriptor's 32-byte span, and token-safe so it can name a file */
int dare_mint_name_ok(const char *map, char *err, int errcap){
    if(err&&errcap) err[0]=0;
    size_t ml=map?strlen(map):0;
    if(ml==0 || ml>0x1F){ if(err&&errcap) snprintf(err,(size_t)errcap,"the name must be 1..31 characters"); return 0; }
    for(size_t i=0;i<ml;i++){ char c=map[i];
        if(!((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_'||c=='-')){
            if(err&&errcap) snprintf(err,(size_t)errcap,"the name may use letters, digits, '_' and '-' only"); return 0; } }
    return 1;
}
int op_rename_bank(DareProj *p, int b, const char *name){
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(!name || !*name) return op_fail("a sound map needs a name");
    if(strlen(name)>0x1F) return op_fail("'%s' is longer than the 31 characters a sound map name holds",name);
    DmModel *m=dp_model(p);
    for(int i=0;i<m->nb;i++) if(i!=b && !strcasecmp(m->b[i].name,name)) return op_fail("the project already has a sound map named %s",name);
    STEP("Rename sound map"); dp_touch(p,b);
    memset(B->name32,0,32); memcpy(B->name32,name,strlen(name)); snprintf(B->name,sizeof B->name,"%s",name);
    DONE();
}

/* a bank's objects copied into another model under fresh uids: bodies into one new blob, refs
 * into the copy, an event ref into the source's fix bank onto the target's fix event of that id */
/* a donor's fix-bank resource as this project's: the fix-bank resource with its Id, 0 when there is none */
uint32_t op_fix_res_map(const DmModel *src, const DmModel *dst, uint32_t uid){
    int sf=dm_fix_bank(src), tf=dm_fix_bank(dst); if(sf<0 || tf<0) return 0;
    int si=dm_res_index(&src->b[sf],uid); if(si<0) return 0;
    int ti=op_res_by_id(&dst->b[tf],rd32(src->b[sf].rs[si].rec,0)); return ti<0? 0 : dst->b[tf].rs[ti].uid;
}
static int copy_bank(DmModel *dst, DmBank *T, const DmModel *src, int sb){
    const DmBank *S=&src->b[sb];
    *T=*S; T->ev=NULL; T->rs=NULL; T->nd=NULL; T->nev=T->nrs=T->nnd=0; T->evcap=T->rscap=T->ndcap=0; T->kv.e=NULL; T->kv.n=T->kv.cap=0; T->dirty=1;
    OpMap *map=(OpMap*)malloc(sizeof(OpMap)*(size_t)(S->nev+S->nrs+S->nnd+1)); int nm=0;
    uint64_t tot=0; for(int i=0;i<S->nrs;i++) if(S->rs[i].inl) tot+=S->rs[i].body.n;
    uint8_t *all=(uint8_t*)malloc((size_t)tot+1); uint32_t at=0;
    for(int i=0;i<S->nrs;i++) if(S->rs[i].inl){ const uint8_t *bd=dm_body(src,&S->rs[i].body); if(bd) memcpy(all+at,bd,S->rs[i].body.n); else memset(all+at,0,S->rs[i].body.n); at+=S->rs[i].body.n; }
    uint32_t blob= tot? dm_blob_add(dst,all,(uint32_t)tot) : 0; free(all); at=0;
    for(int i=0;i<S->nnd;i++){ DmNode *x=dm_new_node(dst,T,-1); uint32_t nu=x->uid; *x=S->nd[i]; x->uid=nu;
        x->bytes=(uint8_t*)malloc(x->n?x->n:1); memcpy(x->bytes,S->nd[i].bytes,x->n);
        x->w=(DmWord*)malloc(sizeof(DmWord)*(size_t)(x->nw+1)); memcpy(x->w,S->nd[i].w,sizeof(DmWord)*(size_t)x->nw); x->wcap=x->nw+1;
        map[nm].from=S->nd[i].uid; map[nm].to=nu; nm++; }
    for(int i=0;i<S->nrs;i++){ DmRes *r=dm_new_res(dst,T,-1); uint32_t nu=r->uid; *r=S->rs[i]; r->uid=nu;
        if(r->inl){ r->body.blob=blob; r->body.off=at; at+=r->body.n; }
        map[nm].from=S->rs[i].uid; map[nm].to=nu; nm++; }
    for(int i=0;i<S->nev;i++){ DmEvent *e=dm_new_event(dst,T,-1); uint32_t nu=e->uid; *e=S->ev[i]; e->uid=nu; map[nm].from=S->ev[i].uid; map[nm].to=nu; nm++; }
    int sfx=dm_fix_bank(src), tfx=dm_fix_bank(dst);
    for(int i=0;i<T->nrs;i++){ if(T->rs[i].node) T->rs[i].node=op_map_get(map,nm,T->rs[i].node);
        if(T->rs[i].snode) T->rs[i].snode=op_map_get(map,nm,T->rs[i].snode); }
    /* a Chaos Theory / Double Agent element can name a fix-bank resource: the same Id in this fix bank */
    for(int i=0;i<T->nnd;i++) for(int w=0;w<T->nd[i].nw;w++){ DmWord *q=&T->nd[i].w[w];
        if(q->kind==DM_W_FIXRES) q->v=op_fix_res_map(src,dst,q->v); else q->v=op_map_get(map,nm,q->v); }
    for(int i=0;i<T->nev;i++){ DmRef *rf[2]={&T->ev[i].a,&T->ev[i].b};
        for(int k=0;k<2;k++){ DmRef *r=rf[k];
            if(r->kind==DM_REF_RES || r->kind==DM_REF_EV) r->uid=op_map_get(map,nm,r->uid);
            else if(r->kind==DM_REF_FIXRES){ r->uid=op_fix_res_map(src,dst,r->uid); if(!r->uid) r->kind=DM_REF_RAW; }
            else if(r->kind==DM_REF_FIXEV){
                int si= sfx>=0? dm_ev_index(&src->b[sfx],r->uid) : -1; int ti=-1;
                if(si>=0 && tfx>=0) ti=op_ev_by_id(&dst->b[tfx],rd32(src->b[sfx].ev[si].rec,0));
                if(ti>=0) r->uid=dst->b[tfx].ev[ti].uid; else { r->kind=DM_REF_RAW; r->uid=0; }
            } } }
    for(int i=0;i<S->kv.n;i++) dm_kv_set(&T->kv,S->kv.e[i].key,S->kv.e[i].v,S->kv.e[i].n);
    free(map);
    return 0;
}
static int insert_bank(DareProj *p, int at, const DmModel *src, int sb, const char *name){
    DmModel *m=dp_model(p);
    if(m->nb>=m->bcap){ m->bcap=m->bcap? m->bcap*2 : 8; m->b=(DmBank*)realloc(m->b,sizeof(DmBank)*(size_t)m->bcap); }
    if(at<0||at>m->nb) at=m->nb;
    memmove(m->b+at+1,m->b+at,sizeof(DmBank)*(size_t)(m->nb-at)); memset(&m->b[at],0,sizeof(DmBank)); m->nb++;
    copy_bank(m,&m->b[at],src,sb);
    if(name){ DmBank *B=&m->b[at]; memset(B->name32,0,32); memcpy(B->name32,name,strlen(name)); snprintf(B->name,sizeof B->name,"%s",name); }
    return at;
}
static int before_fix(const DmModel *m){ int fx=dm_fix_bank(m); return fx>=0? fx : m->nb; }
int op_add_bank_from(DareProj *p, const char *container, const char *bank){
    op_clear_error();
    if(op_editable(p)) return 1;
    DmModel *src=op_donor(container); if(!src) return 1;
    if(op_donor_fit(p,src)) return 1;
    int sb=op_donor_bank(src,bank); if(sb<0) return op_fail("%s has no sound map %s",container,bank);
    DmModel *m=dp_model(p);
    for(int i=0;i<m->nb;i++) if(!strcasecmp(m->b[i].name,bank)) return op_fail("the project already has a sound map named %s",bank);
    if(src->lm!=m->lm) return op_fail("an %s sound map cannot go into an %s project: a language (LM) container and a sound (SM) one never share sound maps",src->lm?"LM":"SM",m->lm?"LM":"SM");
    if(src->b[sb].type==1 && dm_fix_bank(m)>=0) return op_fail("the project already has a Map Fix");
    STEP("Add sound map"); dp_touch(p,-1);
    int at= src->b[sb].type==1? m->nb : before_fix(m);
    insert_bank(p,at,src,sb,NULL);
    DONE();
}
static void empty_bank(DmBank *B, const char *name, uint32_t type){
    memset(B,0,sizeof *B);
    snprintf(B->name,sizeof B->name,"%s",name); memcpy(B->name32,name,strlen(name)<32? strlen(name) : 31); B->type=type;
    B->h18=1; B->s4len=20; B->s4h0=0xFFFFFFFFu; B->s4h1=0x14; B->s4h4=0; B->dirty=1;
}
/* Chaos Theory's empty bank is retail int\MAPS.LM0's `menu`: §4 has two empty sub-blocks, tags -1 and 0 */
static void empty_bank_ct(DmBank *B, const char *name){
    empty_bank(B,name,0);
    B->ct=1; B->G=2; B->tag[0]=0xFFFFFFFFu; B->tag[1]=0;
}
int op_new_bank(DareProj *p, const char *name){
    op_clear_error();
    if(op_editable(p)) return 1;
    DmModel *m=dp_model(p);
    if(m->dialect==DM_SCDA2X) return op_ct_refuse(p);
    char why[160]=""; if(!dare_mint_name_ok(name,why,sizeof why)) return op_fail("%s",why[0]? why : "not a sound map name");
    for(int i=0;i<m->nb;i++) if(!strcasecmp(m->b[i].name,name)) return op_fail("the project already has a sound map named %s",name);
    STEP("New sound map"); dp_touch(p,-1);
    int ct= m->dialect==DM_SCCT, at= ct? m->nb : before_fix(m);   /* retail CT keeps Fix first */
    if(m->nb>=m->bcap){ m->bcap=m->bcap? m->bcap*2 : 8; m->b=(DmBank*)realloc(m->b,sizeof(DmBank)*(size_t)m->bcap); }
    memmove(m->b+at+1,m->b+at,sizeof(DmBank)*(size_t)(m->nb-at)); m->nb++;
    if(ct) empty_bank_ct(&m->b[at],name); else empty_bank(&m->b[at],name,0);
    DONE();
}

/* retail's English fix bank is empty (0 events, 0 resources). Chaos Theory's is the map's bank alone:
 * EnhancedSCCT loads only that bank from a map's folder, and its fix refs index the stock fix bank */
int op_mint(const char *name, int lm0, int ct, const char *fix_master, const char *out_path){
    op_clear_error();
    char why[160]=""; if(!dare_mint_name_ok(name,why,sizeof why)) return op_fail("%s",why[0]? why : "not a sound map name");
    uint8_t hdr[12]={7,0,0,0,12,0,0,0,0,0,0,0};
    if(ct){ hdr[0]=0x12; hdr[2]=0x12; }
    DmModel *m=dm_load_mem(hdr,12,lm0,0); if(m->err[0]){ op_fail("%s",m->err); dm_free(m); return 1; }
    free(m->b);
    m->b=(DmBank*)calloc(2,sizeof(DmBank)); m->bcap=2; m->nb= ct? 1 : 2;
    int rc=0;
    if(ct) empty_bank_ct(&m->b[0],name);
    else if(fix_master && *fix_master && !lm0){
        DmModel *src=op_donor(fix_master); int sb= src? dm_fix_bank(src) : -1;
        if(sb<0){ if(src) op_fail("%s has no Map Fix",fix_master); dm_free(m); return 1; }
        copy_bank(m,&m->b[0],src,sb);
    } else empty_bank(&m->b[0],"fix",1);
    if(!ct) empty_bank(&m->b[1],name,0);
    if(dm_write_file(m,out_path)) rc=op_fail("%s",m->err);
    else if(dare_maps_check(out_path,NULL)) rc=op_fail("the new container %s did not pass check",out_path);
    else if(ct) dare_log(DARE_LOG_INFO,"mint: wrote %s (%s, empty, Chaos Theory)\n",out_path,name);
    else dare_log(DARE_LOG_INFO,"mint: wrote %s (fix%s + %s, empty)\n",out_path,fix_master&&*fix_master&&!lm0? " from the install" : "",name);
    dm_free(m);
    return rc;
}
/* the level code is the bank name's first five characters, verbatim: Special.uax's `XBLTe` (an XBLTest
 * level) shows the rule is positional, not a run of digits */
int dare_level_code(const char *bank_name, char *out, size_t cap){
    if(out&&cap) out[0]=0;
    if(!bank_name||!*bank_name||!out||cap<2) return 1;
    size_t n=strlen(bank_name); if(n>5) n=5;
    if(n>=cap) n=cap-1;
    memcpy(out,bank_name,n); out[n]=0;
    return 0;
}

static int copy_file(const char *src, const char *dst){
    FILE *a=fopen(src,"rb"); if(!a) return op_fail("can't read %s",src);
    FILE *b=fopen(dst,"wb"); if(!b){ fclose(a); return op_fail("can't write %s",dst); }
    char buf[65536]; size_t n; int bad=0;
    while((n=fread(buf,1,sizeof buf,a))>0) if(fwrite(buf,1,n,b)!=n){ bad=1; break; }
    fclose(a); if(fclose(b)) bad=1;
    return bad? op_fail("can't write %s",dst) : 0;
}
/* retail's five MAPS.LM0 share banks, event ids and resources and differ only in their recordings, so a
 * copy of English\ (and its .LS0s) is a language's starting point. lang is the game's folder name */
int op_make_language(const char *level_dir, const char *lang){
    op_clear_error();
    if(!level_dir || !lang || !*lang) return op_fail("no language");
    char sep= strchr(level_dir,'\\')? '\\' : '/';
    char eng[1300], dst[1300], a[1500], b[1500];
    snprintf(eng,sizeof eng,"%s%cEnglish",level_dir,sep); snprintf(dst,sizeof dst,"%s%c%s",level_dir,sep,lang);
    snprintf(a,sizeof a,"%s%cMAPS.LM0",eng,sep); snprintf(b,sizeof b,"%s%cMAPS.LM0",dst,sep);
    /* Chaos Theory's English is int\ */
    { FILE *f=fopen(a,"rb");
      if(!f){ snprintf(eng,sizeof eng,"%s%cint",level_dir,sep); snprintf(a,sizeof a,"%s%cMAPS.LM0",eng,sep); f=fopen(a,"rb"); }
      if(!f) return op_fail("this map has no English\\MAPS.LM0 to make %s from",lang); fclose(f); }
    { FILE *f=fopen(b,"rb"); if(f){ fclose(f); return op_fail("%s\\MAPS.LM0 already exists",lang); } }
#ifdef _WIN32
    _mkdir(dst);
#else
    mkdir(dst,0777);
#endif
    if(copy_file(a,b)) return 1;
    char ls[64][64]; const int k=dare_dir_files(eng,".LS0",ls,64);
    for(int i=0;i<k;i++){
        snprintf(a,sizeof a,"%s%c%s",eng,sep,ls[i]); snprintf(b,sizeof b,"%s%c%s",dst,sep,ls[i]);
        if(copy_file(a,b)) return 1;
    }
    return 0;
}

/* where a new map's container goes: the SM0 in the map folder, the LM0 under English\ beside it,
 * and the SM0's fix bank from the install's MAPS.SM0 one folder up -- the layout the game loads.
 * Chaos Theory (ct 1, or -1 when that MAPS.SM0 is one): int\ for the LM0, and no fix */
static int ct_container(const char *path){
    uint8_t w[4]; FILE *f=fopen(path,"rb"); int ct= f && fread(w,1,4,f)==4 && rd32(w,0)==DM_CT_MAGIC; if(f) fclose(f);
    return ct;
}
int op_mint_map(const char *name, int lm0, int fix, int ct, const char *dir, char *out, int cap){
    op_clear_error();
    char sep= strchr(dir,'\\')? '\\' : '/';
    char master[1400]="";
    if(ct<0){ snprintf(master,sizeof master,"%s%c..%cMAPS.SM0",dir,sep,sep); ct=ct_container(master); master[0]=0; }
    if(ct) fix=0;
#ifdef _WIN32
    _mkdir(dir);
#else
    mkdir(dir,0777);
#endif
    if(lm0){ char eng[1300]; snprintf(eng,sizeof eng,"%s%c%s",dir,sep,ct? "int" : "English");
#ifdef _WIN32
        _mkdir(eng);
#else
        mkdir(eng,0777);
#endif
        snprintf(out,(size_t)cap,"%s%cMAPS.LM0",eng,sep); }
    else snprintf(out,(size_t)cap,"%s%cMAPS.SM0",dir,sep);
    { FILE *f=fopen(out,"rb"); if(f){ fclose(f); return op_fail("%s already exists -- the mint does not overwrite a container",out); } }
    { char pj[1400]; snprintf(pj,sizeof pj,"%s.redare",out); FILE *f=fopen(pj,"rb"); if(f){ fclose(f); return op_fail("%s already exists -- open that project and export it to write the container",pj); } }
    if(!lm0 && fix){
        snprintf(master,sizeof master,"%s%c..%cMAPS.SM0",dir,sep,sep);
        FILE *f=fopen(master,"rb"); if(!f) return op_fail("no MAPS.SM0 one folder up to copy the Map Fix from: use <install>\\Sounds\\<Map>, or clear Map Fix");
        fclose(f);
    }
    return op_mint(name,lm0,ct,master[0]? master : NULL,out);
}
/* a project of a container, all of it or the banks named in keep ("a,b"); what was taken out to
 * make it is its starting point, not an edit to undo */
DareProj* op_new_project(const char *container, const char *uax_dir, const char *path, const char *keep, char *err, int errcap){
    op_clear_error();
    DareProj *p=dp_create(container,uax_dir,path,err,errcap);
    if(!p) return NULL;
    if(keep && *keep){
        char k[1100]; snprintf(k,sizeof k,",%s,",keep);
        int kept=0;
        for(int b=dp_model(p)->nb-1;b>=0;b--){
            char nm[64]; snprintf(nm,sizeof nm,",%s,",dp_model(p)->b[b].name);
            int hit=0; for(const char *q=k;*q && !hit;q++) if(!strncasecmp(q,nm,strlen(nm))) hit=1;
            if(hit){ kept++; continue; }
            if(op_remove_bank(p,b)){ snprintf(err,(size_t)errcap,"%s",op_error()); dp_close(p); remove(path); return NULL; }
        }
        if(!kept){ snprintf(err,(size_t)errcap,"%s has no sound map named %s",container,keep); dp_close(p); remove(path); return NULL; }
        dp_clear_history(p);
    }
    /* an Xbox beta bank's inline Samples become the PCM their records describe, once the banks not
     * kept are gone: the project is a PC container from its first state */
    {   int bad=0, n=dp_xbox_to_pcm(p,&bad);
        if(n||bad){ dp_clear_history(p); dare_log(DARE_LOG_INFO,"%d Xbox ADPCM inline Sample(s) decoded to PCM%s\n",n,bad? " (some could not be: they stay as they were)" : ""); } }
    if(dp_save(p)){ snprintf(err,(size_t)errcap,"%s",dp_error(p)); dp_close(p); return NULL; }
    return p;
}
/* 22 retail map banks carry Electronic.Stop_Seq_AlarmFindBody with ref 0x80000000 (fix event 0, no Stop's
 * partner); with no fix bank it is pointed by name at this bank's Pkg.Play_X. Returns how many. */
int op_rebind_fixless(DareProj *p, int b){
    DmModel *m=dp_model(p); if(m->dialect!=DM_SC1 || dm_fix_bank(m)>=0 || b<0 || b>=m->nb) return 0;
    DmBank *B=&m->b[b]; int n=0;
    for(int i=0;i<B->nev;i++){ DmEvent *e=&B->ev[i]; uint32_t t=rd32(e->rec,4); if(t!=2 && t!=4) continue;
        if(e->a.kind!=DM_REF_RAW || !(e->a.raw&0x80000000u) || e->a.raw>=0xFFFFFFFEu) continue;
        const char *nm=dp_event_name(p,rd32(e->rec,0)); if(!nm) continue;
        char want[200]; snprintf(want,sizeof want,"%s",nm); char *dot=strrchr(want,'.'); char *ev= dot? dot+1 : want;
        if(strncmp(ev,"Stop_",5)) continue; memcpy(ev,"Play_",5);
        for(int k=0;k<B->nev;k++){ if(rd32(B->ev[k].rec,4)!=1) continue; const char *pn=dp_event_name(p,rd32(B->ev[k].rec,0));
            if(pn && !strcasecmp(pn,want)){ e->a.kind=DM_REF_EV; e->a.uid=B->ev[k].uid; e->a.raw&=0x40000000u; n++;
                dare_log(DARE_LOG_INFO,"%s pointed into the Map Fix; it now stops this sound map's own %s\n",nm,want); break; } } }
    return n;
}
/* a bank out of the project; an event elsewhere aimed into it (it was fix) keeps its raw word and
 * is reported, since check will fail it */
int op_remove_bank(DareProj *p, int b){
    DmBank *B; if(op_bank_any(p,b,&B)) return 1;
    DmModel *m=dp_model(p);
    if(m->nb<=1) return op_fail("a container needs at least one sound map");
    int stray=0;
    if(B->type==1) for(int ob=0;ob<m->nb;ob++){ if(ob==b) continue;
        for(int i=0;i<m->b[ob].nev;i++){ DmEvent *e=&m->b[ob].ev[i]; if(e->a.kind==DM_REF_FIXEV || e->b.kind==DM_REF_FIXEV || e->a.kind==DM_REF_FIXRES) stray++; } }
    STEP("Remove sound map"); dp_touch(p,-1);
    if(B->type==1) for(int ob=0;ob<m->nb;ob++){ if(ob==b) continue;
        for(int i=0;i<m->b[ob].nev;i++){ DmEvent *e=&m->b[ob].ev[i];
            if(e->a.kind==DM_REF_FIXEV||e->a.kind==DM_REF_FIXRES){ e->a.kind=DM_REF_RAW; e->a.uid=0; }
            if(e->b.kind==DM_REF_FIXEV||e->b.kind==DM_REF_FIXRES){ e->b.kind=DM_REF_RAW; e->b.uid=0; } }
        /* CT: a map bank's element in fix keeps its word as it was */
        for(int k=0;k<m->b[ob].nnd;k++){ DmNode *x=&m->b[ob].nd[k]; int o=0;
            for(int w=0;w<x->nw;w++) if(x->w[w].kind!=DM_W_FIXRES) x->w[o++]=x->w[w]; else stray++;
            x->nw=o; } }
    dm_bank_clear(&m->b[b]); memmove(m->b+b,m->b+b+1,sizeof(DmBank)*(size_t)(m->nb-b-1)); m->nb--;
    if(stray) for(int ob=0;ob<m->nb;ob++) stray-=op_rebind_fixless(p,ob);
    if(stray) dare_log(DARE_LOG_INFO,"remove sound map: %d event(s) of other sound maps still point into the Map Fix -- remove them, or check will fail them (V10)\n",stray);
    DONE();
}
int op_replace_bank(DareProj *p, int b, DmModel *donor, int db){
    DmBank *B; if(op_bank_any(p,b,&B) || op_donor_fit(p,donor)) return 1;
    if(!donor || db<0 || db>=donor->nb) return op_fail("no source map");
    DmModel *m=dp_model(p);
    if(donor->lm!=m->lm) return op_fail("an %s sound map cannot replace an %s sound map",donor->lm?"LM":"SM",m->lm?"LM":"SM");
    char name[40]; snprintf(name,sizeof name,"%s",B->name); uint32_t type=B->type;
    STEP("Replace sound map"); dp_touch(p,-1);
    dm_bank_clear(&m->b[b]); memmove(m->b+b,m->b+b+1,sizeof(DmBank)*(size_t)(m->nb-b-1)); m->nb--;
    int at=insert_bank(p,b,donor,db,name);
    m->b[at].type=type;
    DONE();
}

/* a relabel is a permutation of ids, applied at once (references are uids and follow); each owner
 * keeps the pairs it applied, so writing it again first undoes its last */
static int apply_retag(DmBank *B, const DareRetag2 *rt, int n){
    uint32_t *ne=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(B->nev+1)), *nr=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(B->nrs+1));
    for(int i=0;i<B->nev;i++){ uint32_t id=rd32(B->ev[i].rec,0); ne[i]=id; for(int k=0;k<n;k++) if(!rt[k].resource && rt[k].from==id){ ne[i]=rt[k].to; break; } }
    for(int i=0;i<B->nrs;i++){ uint32_t id=rd32(B->rs[i].rec,0); nr[i]=id; for(int k=0;k<n;k++) if(rt[k].resource && rt[k].from==id){ nr[i]=rt[k].to; break; } }
    int bad=0;
    for(int i=0;i<B->nev && !bad;i++) for(int j=i+1;j<B->nev;j++) if(ne[i]==ne[j] && (ne[i]!=rd32(B->ev[i].rec,0) || ne[j]!=rd32(B->ev[j].rec,0))){ op_fail("the relabel would give two events the id 0x%08x",ne[i]); bad=1; break; }
    for(int i=0;i<B->nrs && !bad;i++) for(int j=i+1;j<B->nrs;j++) if(nr[i]==nr[j] && (nr[i]!=rd32(B->rs[i].rec,0) || nr[j]!=rd32(B->rs[j].rec,0))){ op_fail("the relabel would give two resources the id 0x%08x",nr[i]); bad=1; break; }
    if(!bad){ for(int i=0;i<B->nev;i++) wr32(B->ev[i].rec,0,ne[i]); for(int i=0;i<B->nrs;i++) wr32(B->rs[i].rec,0,nr[i]); }
    free(ne); free(nr); return bad;
}
int op_retag_count(DareProj *p, int b, const char *owner){
    DmBank *B; if(op_bank(p,b,&B)) return 0;
    char key[48]; snprintf(key,sizeof key,"retag.%s",owner); uint32_t L; dm_kv_get(&B->kv,key,&L); return (int)(L/12);
}
int op_retag(DareProj *p, int b, const char *owner, const DareRetag2 *rt, int n){
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    char key[48]; snprintf(key,sizeof key,"retag.%s",owner);
    STEP(!strcmp(owner,"voice")? "Name voice lines" : !strcmp(owner,"surface")? "Route surfaces" : "Relabel"); dp_touch(p,b);
    uint32_t L; const uint8_t *kv=dm_kv_get(&B->kv,key,&L);
    if(kv && L>=12){ int k=(int)(L/12); DareRetag2 *inv=(DareRetag2*)malloc(sizeof(DareRetag2)*(size_t)k);
        for(int i=0;i<k;i++){ inv[i].from=rd32(kv,(size_t)i*12+4); inv[i].to=rd32(kv,(size_t)i*12); inv[i].resource=(int)rd32(kv,(size_t)i*12+8); }
        int bad=apply_retag(B,inv,k); free(inv);
        if(bad){ dp_cancel(p); return 1; } }
    if(n>0 && apply_retag(B,rt,n)){ dp_cancel(p); return 1; }
    if(n>0){ uint8_t *buf=(uint8_t*)malloc((size_t)n*12); for(int i=0;i<n;i++){ wr32(buf,(size_t)i*12,rt[i].from); wr32(buf,(size_t)i*12+4,rt[i].to); wr32(buf,(size_t)i*12+8,(uint32_t)rt[i].resource); }
        dm_kv_set(&B->kv,key,buf,(uint32_t)n*12); free(buf); }
    else dm_kv_set(&B->kv,key,NULL,0);
    DONE();
}
/* the per-level surface families are keyed by the bank's five-character level code: a bank
 * whose families carry another level's ids is relabeled onto its own */
int op_retag_surface(DareProj *p, int b, int *out_n){
    if(out_n) *out_n=0;
    static const char *fam[3]={"Play_Switch_FisherMove","Play_Switch_NpcMaleMove","Play_Switch_BulletHit"};
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    char code[8]; if(dare_level_code(B->name,code,sizeof code) || !code[0]) return op_fail("the sound map name '%s' has no level code",B->name);
    if(dp_nsym(p)<=0) return op_fail("the project has no UAX names");
    /* the routing already applied is undone first, so it is measured against the bank as it was */
    int prior=op_retag_count(p,b,"surface");
    DareRetag2 rt[3]; int n=0, missing=0;
    for(int f=0;f<3;f++){
        /* a code Special does not declare falls back to EnhancedSC's <family>_Custom, as the game does */
        char want[128]; uint32_t wid=0;
        for(int k=0;k<2 && !wid;k++){
            snprintf(want,sizeof want,"Special.%s%s",fam[f],k?"_Custom":code);
            for(int i=0;i<dp_nsym(p);i++){ uint32_t id; const char *nm=dp_sym_at(p,i,&id); if(!strcasecmp(nm,want)){ wid=id; break; } }
        }
        if(!wid){ missing++; continue; }
        uint32_t have=0; int already=0;
        for(int i=0;i<B->nev;i++){ uint32_t id=rd32(B->ev[i].rec,0);
            if(id==wid) already=1;
            else { const char *en=dp_event_name(p,id); if(en && strstr(en,fam[f])) have=id; } }
        if(already || !have) continue;
        rt[n].from=have; rt[n].to=wid; rt[n].resource=0; n++;
    }
    if(!n){ if(missing==3) return op_fail("Special.uax declares neither Play_Switch_*%s nor Play_Switch_*_Custom -- no surface set for this level code",code); return 0; }
    if(out_n) *out_n=n;
    if(prior){
        /* combine: undo the old, then this; one owner's pairs are one list */
        DmBank *B2=B; uint32_t L; const uint8_t *kv=dm_kv_get(&B2->kv,"retag.surface",&L);
        int k=(int)(L/12), tot=0; DareRetag2 *all=(DareRetag2*)malloc(sizeof(DareRetag2)*(size_t)(k+n));
        for(int i=0;i<k;i++){ all[tot].from=rd32(kv,(size_t)i*12); all[tot].to=rd32(kv,(size_t)i*12+4); all[tot].resource=(int)rd32(kv,(size_t)i*12+8); tot++; }
        for(int i=0;i<n;i++){ int hit=-1; for(int j=0;j<tot;j++) if(!all[j].resource && all[j].to==rt[i].from) hit=j;
            if(hit>=0) all[hit].to=rt[i].to; else all[tot++]=rt[i]; }
        int rc=op_retag(p,b,"surface",all,tot); free(all); return rc;
    }
    return op_retag(p,b,"surface",rt,n);
}

/* Chaos Theory / Double Agent replacement audio goes in the Sample's own codec, so the game reads what it
 * read before; an external Sample keeps it as its body until export appends it to a copy of its file */
int ogg_info(const uint8_t *d, long n, int *ch, int *rate, uint32_t *frames, uint32_t *nom){
    if(n<64 || memcmp(d,"OggS",4)) return 1;
    int ns=d[26]; long p=27+ns;
    if(p+30>n || d[p]!=1 || memcmp(d+p+1,"vorbis",6)) return 1;
    *ch=d[p+11]; *rate=(int)rd32(d,(size_t)p+12); *nom=rd32(d,(size_t)p+20);
    /* walk the pages; the stream's length in frames is the granule of its end-of-stream page (or
     * the last page that carries one). A second stream after it (an intro + body pair) is not read. */
    long o=0; uint64_t g=0; int got=0;
    while(o+27<=n && !memcmp(d+o,"OggS",4)){
        int segs=d[o+26]; if(o+27+segs>n) break;
        long body=0; for(int k=0;k<segs;k++) body+=d[o+27+k];
        uint64_t gp=0; for(int k=7;k>=0;k--) gp=(gp<<8)|d[o+6+k];
        if(gp!=0xFFFFFFFFFFFFFFFFull){ g=gp; got=1; }
        int eos=d[o+5]&4;
        o+=27+segs+body;
        if(eos) break;
    }
    if(!got || g==0 || g>0xFFFFFFFFull) return 1;
    *frames=(uint32_t)g; return 0;
}
static void ct_res_file(const DmBank *B, const DmRes *r, char *out, int cap){
    out[0]=0; if(!r->snode) return;
    int k=dm_node_index(B,r->snode); if(k<0) return;
    const DmNode *x=&B->nd[k]; int i=0;
    for(;i<cap-1 && (uint32_t)i<x->n;i++){ char c=(char)x->bytes[i]; if(!c) break; out[i]=c; }
    out[i]=0; while(i>0 && out[i-1]==' ') out[--i]=0;
}
uint8_t* read_file_all(const char *path, long *n){
    FILE *f=fopen(path,"rb"); if(!f) return NULL; fseek(f,0,SEEK_END); long L=ftell(f); fseek(f,0,SEEK_SET);
    uint8_t *d=(uint8_t*)malloc((size_t)(L>0?L:1)); if(d && L>0 && fread(d,1,(size_t)L,f)!=(size_t)L){ free(d); d=NULL; }
    fclose(f); *n=L; return d;
}
/* the Sample's current data: its body (inline, or a replacement waiting for export) or its span of
 * the external file; *own: the caller frees it */
static const uint8_t* ct_sample_bytes(DareProj *p, const DmBank *B, const DmRes *r, long *n, uint8_t **own){
    *own=NULL; *n=0;
    if(r->body.n){ const uint8_t *d=dm_body(dp_model(p),&r->body); if(d) *n=(long)r->body.n; return d; }
    char fn[128]; ct_res_file(B,r,fn,sizeof fn); if(!fn[0]) return NULL;
    long en=0; int ow=0; uint8_t *e=dp_file(p,fn,&en,&ow); if(!e) return NULL;
    uint32_t off=rd32(r->rec,0x10), sz=rd32(r->rec,0x08);
    if((long)off+(long)sz>en){ if(ow) free(e); return NULL; }
    if(ow){ uint8_t *c=(uint8_t*)malloc(sz? sz : 1); if(c) memcpy(c,e+off,sz); free(e); *own=c; *n=(long)sz; return c; }
    *n=(long)sz; return e+off;
}
/* retail's type-5 loops are all body-only; a point inside makes two slots, each re-encoded as a complete
 * stream with the original's header. Untested in game. */
static int ct_loop_t5(DareProj *p, int b, uint32_t res, uint32_t intro, uint32_t body){
    DmBank *B; DmRes *r; if(op_res_edit(p,b,res,&B,&r)) return 1;
    const int da= B->ct==2;
    const int oFA= da? 0x28 : 0x30, oFB= da? 0x30 : 0x38;
    uint32_t fa=rd32(r->rec,(size_t)oFA), fb=rd32(r->rec,(size_t)oFB), total=fa+fb;
    if(intro+body!=total) return op_fail("the intro and the body must add up to the sample's %u frames",total);
    if((intro && intro<=10) || (body && body<=10)) return op_fail("each slot of a type-5 Sample needs more than 10 frames");
    if(intro==fa && body==fb) return 0;
    long n=0; uint8_t *own=NULL; const uint8_t *d=ct_sample_bytes(p,B,r,&n,&own);
    if(!d) return op_fail("this Sample's audio is not here to re-encode (its file is not beside the source container)");
    long ib= (fa && fb)? (long)rd32(r->rec,(size_t)oFA+4) : 0;
    int ns=0, ch=0; int16_t *pcm=dare_decode_ubi_v_slots(d,n,ib,(long)fa,&ns,&ch);
    uint8_t hdr[28]; int have= n>=28 && d[0]==5; if(have) memcpy(hdr,d,28);
    free(own);
    if(!pcm || ch<1 || ns/ch<(int)total){ free(pcm); return op_fail("this Sample does not decode to its %u frames",total); }
    uint8_t *a=NULL, *z=NULL; size_t an=0, zn=0; int rc=0;
    if(intro && body){
        rc=dare_encode_ubi_v(pcm,intro,ch,5,have? hdr : NULL,&a,&an);
        if(!rc) rc=dare_encode_ubi_v(pcm+(size_t)intro*ch,body,ch,5,have? hdr : NULL,&z,&zn);
    } else rc=dare_encode_ubi_v(pcm,total,ch,5,have? hdr : NULL,&a,&an);
    free(pcm);
    if(rc){ free(a); free(z); return op_fail("the re-encode failed"); }
    uint8_t *all=(uint8_t*)malloc(an+zn+1); memcpy(all,a,an); if(zn) memcpy(all+an,z,zn); free(a); free(z);
    STEP("Loop point"); dp_touch(p,b);
    DmModel *m=dp_model(p);
    uint32_t blob=dm_blob_add(m,all,(uint32_t)(an+zn)); free(all);
    r->body.blob=blob; r->body.off=0; r->body.n=(uint32_t)(an+zn);
    uint32_t N=(uint32_t)(an+zn), IB= (intro && body)? (uint32_t)an : body? 0 : N;
    wr32(r->rec,0x08,N);
    wr32(r->rec,(size_t)oFA,intro); wr32(r->rec,(size_t)oFA+4,IB);
    wr32(r->rec,(size_t)oFB,body);  wr32(r->rec,(size_t)oFB+4,N-IB);
    if(da){ uint32_t f=rd32(r->rec,0x20); wr32(r->rec,0x20,body? (f|0x400u) : (f&~0x400u)); }
    else wr32(r->rec,0x28,body? 1u : 0u);
    DONE();
}
/* the intro then the body, two complete streams back to back. Retail has no Ogg loop, so this is untested
 * in game. body_ogg NULL makes it one-shot again. */
int op_ct_set_loop_ogg(DareProj *p, int b, uint32_t res, const char *intro_ogg, const char *body_ogg){
    DmModel *m=dp_model(p);
    if(!m || m->dialect!=DM_SCCT) return op_fail("an Ogg loop is a Chaos Theory Sample's");
    DmBank *B; DmRes *r; if(op_res_edit(p,b,res,&B,&r)) return 1;
    if(rd32(r->rec,4)!=1 || rd32(r->rec,0x50)!=4) return op_fail("this is not an Ogg Vorbis Sample");
    uint32_t rch=rd32(r->rec,0x4C);
    const char *fs[2]={intro_ogg,body_ogg}; uint8_t *d[2]={0,0}; long dn[2]={0,0}; uint32_t fr[2]={0,0}; int rate=0;
    for(int i=0;i<2;i++){ if(!fs[i]) continue;
        d[i]=read_file_all(fs[i],&dn[i]); if(!d[i]){ free(d[0]); return op_fail("cannot read %s",fs[i]); }
        int c, rt; uint32_t nom;
        if(ogg_info(d[i],dn[i],&c,&rt,&fr[i],&nom)){ free(d[0]); free(d[1]); return op_fail("%s is not an Ogg Vorbis stream reDARE can read",fs[i]); }
        if((uint32_t)c!=rch){ free(d[0]); free(d[1]); return op_fail("%s is %s; this Sample is %s",fs[i],c==1?"mono":"stereo",rch==1?"mono":"stereo"); }
        if(rate && rt!=rate){ free(d[0]); free(d[1]); return op_fail("the intro and the body must share a rate"); }
        rate=rt; }
    size_t N=(size_t)(dn[0]+dn[1]); uint8_t *all=(uint8_t*)malloc(N+1);
    memcpy(all,d[0],(size_t)dn[0]); if(d[1]) memcpy(all+dn[0],d[1],(size_t)dn[1]); free(d[0]); free(d[1]);
    STEP("Ogg loop"); dp_touch(p,b);
    uint32_t blob=dm_blob_add(m,all,(uint32_t)N); free(all);
    r->body.blob=blob; r->body.off=0; r->body.n=(uint32_t)N;
    int loop= body_ogg!=NULL;
    wr32(r->rec,0x08,(uint32_t)N);
    wr32(r->rec,0x30,fr[0]); wr32(r->rec,0x34,(uint32_t)dn[0]);
    wr32(r->rec,0x38,loop? fr[1] : 0); wr32(r->rec,0x3C,loop? (uint32_t)dn[1] : 0);
    wr32(r->rec,0x28,loop? 1u : 0u); wr32(r->rec,0x44,(uint32_t)rate);
    DONE();
}
/* in_step: the caller has a step open (a new Sample is its record, then this) */
int ct_replace_core(DareProj *p, int b, uint32_t res, const char *path, char *msg, int msgcap, int in_step){
    if(msg && msgcap) msg[0]=0;
    DmModel *m=dp_model(p);
    if(!m || m->dialect==DM_SC1) return op_fail("this replaces a Chaos Theory or Double Agent Sample (SC1 has its own replace)");
    DmBank *B; DmRes *r; if(op_res_edit(p,b,res,&B,&r)) return 1;
    if(rd32(r->rec,4)!=1) return op_fail("only a Sample has audio");
    const int da= B->ct==2;
    uint32_t codec=rd32(r->rec,da? 0x48 : 0x50), rch=rd32(r->rec,da? 0x44 : 0x4C);
    if(rch<1||rch>2) rch=1;
    int pcm_kind= da? codec==1 : codec<=1, t5= codec==3, ima= da && codec==0, ogg= !da && codec==4;
    if(!pcm_kind && !t5 && !ima && !ogg) return op_fail("a codec-%u Sample is not one reDARE can write yet",codec);
    size_t L=strlen(path); int in_ogg= L>4 && !strcasecmp(path+L-4,".ogg");
    if(ogg && !in_ogg) return op_fail("this Sample is Ogg Vorbis: give it a finished .ogg (reDARE has no Vorbis encoder)");
    if(!ogg && in_ogg) return op_fail("this Sample is not Ogg Vorbis: give it a 16-bit WAV");
    uint8_t *data=NULL; size_t dn=0; long frames=0; int ch=0, rate=0; uint32_t nom=0; char how[160]="";
    if(ogg){
        long n=0; uint8_t *d=read_file_all(path,&n); if(!d) return op_fail("cannot read %s",path);
        uint32_t fr; if(ogg_info(d,n,&ch,&rate,&fr,&nom)){ free(d); return op_fail("%s is not an Ogg Vorbis stream reDARE can read",path); }
        if((uint32_t)ch!=rch){ free(d); return op_fail("the .ogg is %s and this Sample %s: re-encode it with %u channel(s)",ch==1?"mono":"stereo",rch==1?"mono":"stereo",rch); }
        data=d; dn=(size_t)n; frames=(long)fr;
        snprintf(how,sizeof how,"Ogg Vorbis, %d Hz, %ld frames",rate,frames);
    } else {
        int16_t *pcm=op_read_wav(path,&frames,&ch,&rate);
        if(!pcm) return op_fail("%s is not a 16-bit PCM WAV",path);
        if(frames<16){ free(pcm); return op_fail("%s is too short",path); }
        if(rate<4000 || rate>48000){ free(pcm); return op_fail("%d Hz is outside 4000..48000",rate); }
        const char *conv="";
        if((uint32_t)ch!=rch){
            int16_t *q=(int16_t*)malloc((size_t)frames*rch*2); if(!q){ free(pcm); return op_fail("out of memory"); }
            for(long i=0;i<frames;i++){
                if(rch==1) q[i]=(int16_t)(((int)pcm[2*i]+(int)pcm[2*i+1])/2);
                else { q[2*i]=pcm[i]; q[2*i+1]=pcm[i]; } }
            free(pcm); pcm=q; conv= rch==1? ", mixed to mono" : ", doubled to stereo"; ch=(int)rch;
        }
        int rc=0;
        if(pcm_kind){ dn=(size_t)frames*rch*2; data=(uint8_t*)malloc(dn); if(data) memcpy(data,pcm,dn); else rc=1; }
        else if(ima) rc=dare_encode_xbox_ima(pcm,frames,ch,&data,&dn);
        else {
            /* the original's header: its inline body, an earlier replacement, or the external file */
            uint8_t hdr[28]; int have=0;
            if(r->body.n>=28){ const uint8_t *bd=dm_body(m,&r->body); if(bd){ memcpy(hdr,bd,28); have=1; } }
            if(!have){ char fn[128]; ct_res_file(B,r,fn,sizeof fn); long en=0; int own=0;
                uint8_t *e= fn[0]? dp_file(p,fn,&en,&own) : NULL; uint32_t off=rd32(r->rec,0x10);
                if(e && (long)off+28<=en && e[off]==5){ memcpy(hdr,e+off,28); have=1; }
                if(e && own) free(e); }
            rc=dare_encode_ubi_v(pcm,frames,ch,5,have? hdr : NULL,&data,&dn);
        }
        free(pcm);
        if(rc || !data){ free(data); return op_fail("the encode failed"); }
        snprintf(how,sizeof how,"%s, %d Hz, %ld frames%s",pcm_kind? "PCM" : ima? "Xbox IMA" : "type-5 IMA",rate,frames,conv);
    }
    /* the record */
    uint32_t looped= da? rd32(r->rec,0x30) : rd32(r->rec,0x38);
    uint32_t br= pcm_kind? (uint32_t)rate*rch*2 : t5? (uint32_t)rate*rch/2 : ima? (uint32_t)(((uint64_t)rate*rch*36)/64) : nom/8;
    if(ogg && !br) br=rd32(r->rec,0x40);
    /* the Sample's length as it stands, for the Theme parts timed to it (below) */
    uint32_t old_fr= da? rd32(r->rec,0x28)+rd32(r->rec,0x30) : rd32(r->rec,0x30)+rd32(r->rec,0x38);
    uint32_t old_hz= da? rd32(r->rec,0x3C) : rd32(r->rec,0x44);
    if(!in_step) STEP("Replace sample");
    dp_touch(p,b);
    uint32_t blob=dm_blob_add(m,data,(uint32_t)dn); free(data);
    r->body.blob=blob; r->body.off=0; r->body.n=(uint32_t)dn;
    uint32_t F=(uint32_t)frames, N=(uint32_t)dn;
    wr32(r->rec,0x08,N);
    if(da){
        wr32(r->rec,0x28,looped? 0 : F); wr32(r->rec,0x2C,looped? 0 : N);
        wr32(r->rec,0x30,looped? F : 0); wr32(r->rec,0x34,looped? N : 0);
        { uint32_t f=rd32(r->rec,0x20); wr32(r->rec,0x20,looped? (f|0x400u) : (f&~0x400u)); }
        wr32(r->rec,0x38,br); wr32(r->rec,0x3C,(uint32_t)rate); wr32(r->rec,0x40,16); wr32(r->rec,0x44,rch);
    } else {
        wr32(r->rec,0x30,looped? 0 : F); wr32(r->rec,0x34,looped? 0 : N);
        wr32(r->rec,0x38,looped? F : 0); wr32(r->rec,0x3C,looped? N : 0);
        wr32(r->rec,0x28,looped? 1u : 0u);
        wr32(r->rec,0x40,br); wr32(r->rec,0x44,(uint32_t)rate); wr32(r->rec,0x48,16); wr32(r->rec,0x4C,rch);
    }
    /* every retail Theme part is timed to its Sample's length: a part that was (within 20 ms) is retimed to
     * the new audio, so it is not cut short and leaves no gap */
    int retimed=0;
    if(old_hz && rate>0){
        uint32_t uid=r->uid;
        uint64_t old_v=((uint64_t)old_fr<<16)/old_hz, new_v=((uint64_t)(uint32_t)frames<<16)/(uint32_t)rate, tol=(uint64_t)(0.020*65536);
        for(int i=0;i<B->nrs;i++){ DmRes *t=&B->rs[i]; if(rd32(t->rec,4)!=5) continue;
            uint32_t mu[64], mv[64]; int n=dm_members(B,t,mu,mv,64);
            for(int k=0;k<n && k<64;k++) if(mu[k]==uid){
                uint64_t v=mv[k]; if((v>old_v? v-old_v : old_v-v)<=tol && v!=new_v && new_v && new_v<=(3600u<<16)){ dm_elem_set_value(B,t,k,(uint32_t)new_v); retimed++; } } }
        r=&B->rs[dm_res_index(B,uid)];
    }
    if(msg && msgcap){
        char fn[128]; ct_res_file(B,r,fn,sizeof fn);
        snprintf(msg,(size_t)msgcap,"replaced: %s%s%s%s",how,looped? ", looping whole" : "",
                 r->inl? "" : " -- appended to ", r->inl? "" : (fn[0]? fn : "its file"));
        if(!r->inl){ size_t l=strlen(msg); snprintf(msg+l,(size_t)msgcap-l," at export"); }
        if(retimed){ size_t l=strlen(msg); snprintf(msg+l,(size_t)msgcap-l,"; %d Theme part(s) retimed to %.3f s",retimed,(double)frames/rate); }
    }
    if(in_step) return 0;
    DONE();
}
int op_ct_replace_sample(DareProj *p, int b, uint32_t res, const char *path, char *msg, int msgcap){ return ct_replace_core(p,b,res,path,msg,msgcap,0); }

static void rp(DareBuildReport *r, const char *fmt, ...){
    size_t L=strlen(r->text); if(L+1>=sizeof r->text) return;
    va_list a; va_start(a,fmt); vsnprintf(r->text+L,sizeof r->text-L,fmt,a); va_end(a);
}
static int fexists(const char *p){ struct stat st; return p && *p && !stat(p,&st) && (st.st_mode & S_IFREG); }
static int dexists(const char *p){ struct stat st; return p && *p && !stat(p,&st) && (st.st_mode & S_IFDIR); }
static int same_file(const char *a, const char *b){
    for(;*a && *b;a++,b++){ char x= *a=='/'? '\\' : *a, y= *b=='/'? '\\' : *b; if((x|32)!=(y|32)) return 0; }
    return !*a && !*b;
}
/* one of the level's containers: its project saved, the container written over the one the game loads
 * (the project keeps what it was made from), and checked. The project stays open for the reference check. */
static DareProj* build_container(DareBuildReport *r, DareProj *open, const char *proj, const char *cont,
                                 const char *label, const char *uax, int *own){
    *own=0;
    DareProj *p= (open && same_file(dp_path(open),proj))? open : NULL;
    if(!p){
        if(!fexists(proj)){
            if(fexists(cont)) rp(r,"  %s: no project, left as it is\n",label);
            else { rp(r,"  %s: missing\n",label); r->failed++; }
            return NULL;
        }
        char err[600]=""; p=dp_open(proj,err,sizeof err);
        if(!p){ rp(r,"  %s: %s\n",label,err); r->failed++; return NULL; }
        *own=1;
    }
    if(dp_dirty(p) && dp_save(p)){ rp(r,"  %s: not saved: %s\n",label,dp_error(p)); r->failed++; return p; }
    long on=0, nn=0; uint8_t *old=read_file_all(cont,&on);
    if(dp_export(p,cont)){ rp(r,"  %s: not written: %s\n",label,dp_error(p)); r->failed++; free(old); return p; }
    uint8_t *nw=read_file_all(cont,&nn);
    const int same= old && nw && on==nn && !memcmp(old,nw,(size_t)on);
    free(old); free(nw);
    const int crc=dare_maps_check(cont,uax); const long w=dare_maps_check_warnings();
    if(crc) r->failed++;
    r->warnings+=(int)w;
    rp(r,"  %s: %s",label,same? "up to date" : "written");
    if(crc) rp(r," (check failed)"); else if(w) rp(r," (%ld warning%s)",w,w==1? "" : "s");
    rp(r,"\n");
    return p;
}
static int build_has_event(DareProj *p, uint32_t id){
    if(!p) return 0;
    const DmModel *m=dp_model(p);
    for(int b=0;b<m->nb;b++) if(op_ev_by_id(&m->b[b],id)>=0) return 1;
    return 0;
}
/* V13: every sound the map names (UnrealEd writes them into <Map>_sound.json on save) is an event in a
 * bank this level loads -- else the game logs "MISS (not in any loaded bank)" and plays nothing */
/* stock: Chaos Theory's install MAPS.SM0, whose Fix bank the game keeps loaded beside a map's own container */
static int stock_fix_has(const DmModel *stock, uint32_t id){
    int fx= stock? dm_fix_bank(stock) : -1;
    return fx>=0 && op_ev_by_id(&stock->b[fx],id)>=0;
}
static void build_references(DareBuildReport *r, const char *json, DareProj *sm0, DareProj *lm0, const DmModel *stock){
    long n=0; uint8_t *d=read_file_all(json,&n);
    if(!d){ rp(r,"  No map sound data yet; save the map in UnrealEd.\n"); return; }
    int tot=0, miss=0;
    char *t=(char*)realloc(d,(size_t)n+1); if(!t){ free(d); return; } t[n]=0;
    char *s=strstr(t,"\"sounds\""), *end= s? strstr(s,"\"surfaces\"") : NULL;
    for(char *line=s; line && *line && (!end || line<end); ){
        char *nl=strchr(line,'\n'); if(nl) *nl=0;
        char *pp=strstr(line,"\"path\": \""), *ip=strstr(line,"\"id\": \"");
        if(pp && ip){
            pp+=9; char *pe=strchr(pp,'"'); uint32_t id=(uint32_t)strtoul(ip+7,NULL,16);
            tot++;
            if(!build_has_event(sm0,id) && !build_has_event(lm0,id) && !stock_fix_has(stock,id)){
                if(miss<40) rp(r,"  Missing: %.*s\n",pe? (int)(pe-pp) : 64,pp);
                miss++;
            }
        }
        line= nl? nl+1 : NULL;
    }
    free(t);
    r->warnings+=miss; r->missing=miss;
    (void)tot;
    if(miss>40) rp(r,"  ...and %d more\n",miss-40);
}
static void ship(DareBuildReport *r, const char *path, const char *shown){ if(fexists(path)) rp(r,"    %s\n",shown); }

int op_build_level(const char *level_dir, const char *sounds_dir, DareProj *open, DareBuildReport *r){
    op_clear_error();
    memset(r,0,sizeof *r);
    if(!level_dir || !*level_dir || !sounds_dir || !*sounds_dir) return op_fail("no level folder");
    const char sep= strchr(level_dir,'\\')? '\\' : '/';
    char map[128];
    {   char tmp[1100]; snprintf(tmp,sizeof tmp,"%s",level_dir);
        size_t L=strlen(tmp); while(L && (tmp[L-1]=='\\' || tmp[L-1]=='/')) tmp[--L]=0;
        const char *b=strrchr(tmp,'\\'), *b2=strrchr(tmp,'/'); if(b2>b) b=b2;
        snprintf(map,sizeof map,"%s",b? b+1 : tmp); }
    if(!map[0]) return op_fail("no level folder");
    char sm0[1300], lm0[1300], sm0p[1400], lm0p[1400], eng[1200];
    /* Chaos Theory: English is int\, the other languages are their codes, and the game folder's sound
     * data is under Data\ */
    char cp[1300]; snprintf(cp,sizeof cp,"%s%cMAPS.SM0",sounds_dir,sep);
    const int ct=ct_container(cp);
    const char *lg= ct? "int" : "English", *root= ct? "Data\\" : "";
    snprintf(sm0,sizeof sm0,"%s%cMAPS.SM0",level_dir,sep);
    snprintf(eng,sizeof eng,"%s%c%s",level_dir,sep,lg);
    snprintf(lm0,sizeof lm0,"%s%cMAPS.LM0",eng,sep);
    snprintf(sm0p,sizeof sm0p,"%s.redare",sm0); snprintf(lm0p,sizeof lm0p,"%s.redare",lm0);
    rp(r,"Building %s\n",map);
    int own_s=0, own_l=0;
    char lml[32]; snprintf(lml,sizeof lml,"%s\\MAPS.LM0",lg);
    DareProj *ps=build_container(r,open,sm0p,sm0,"MAPS.SM0",sounds_dir,&own_s);
    DareProj *pl=build_container(r,open,lm0p,lm0,lml,sounds_dir,&own_l);
    /* every other language the map has a project for: the same dialogue, its own recordings */
    static const char *const LANG_SC1[4]={ "French","German","Italien","Spanish" }, *const LANG_CT[4]={ "fra","deu","ita","esp" };
    const char *const *LANG= ct? LANG_CT : LANG_SC1;
    for(int i=0;i<4;i++){
        char lc[1300], lp[1400], shown[64];
        snprintf(lc,sizeof lc,"%s%c%s%cMAPS.LM0",level_dir,sep,LANG[i],sep); snprintf(lp,sizeof lp,"%s.redare",lc);
        if(!fexists(lp)) continue;
        snprintf(shown,sizeof shown,"%s\\MAPS.LM0",LANG[i]);
        int own=0; DareProj *x=build_container(r,open,lp,lc,shown,sounds_dir,&own);
        if(own && x) dp_close(x);
    }
    /* the voice package's lines, bound to the lipsync that exists for them */
    char voice[1300], lsd[1300]; snprintf(voice,sizeof voice,ct? "%s%cSCX_Voice_%s.uax" : "%s%cS%s_Voice.uax",sounds_dir,sep,map);
    snprintf(lsd,sizeof lsd,"%s%c..%cLipsync%cint",sounds_dir,sep,sep,sep);
    if(fexists(voice)){
        DareLipScan ls;
        if(op_lipsync_scan(voice,ct? lsd : NULL,&ls)){ rp(r,"  Lipsync: %s\n",op_error()); r->failed++; }
        else if(ls.lines) rp(r,"  Lipsync: %d of %d lines\n",ls.bound+ls.kept,ls.lines);
    }
    char json[1400]; snprintf(json,sizeof json,"%s%c..%cMaps%c%s_sound.json",sounds_dir,sep,sep,sep,map);
    if(ps || pl) build_references(r,json,ps,pl,ct? op_donor(cp) : NULL);
    if(own_s) dp_close(ps);
    if(own_l) dp_close(pl);
    /* what an author zips for this level's sound; relative to the game folder */
    rp(r,"\nFiles:\n");
    char p[1500], s[600];
    snprintf(p,sizeof p,"%s%c..%cMaps%c%s.scl",sounds_dir,sep,sep,sep,map); snprintf(s,sizeof s,"%sMaps\\%s.scl",root,map); ship(r,p,s);
    snprintf(s,sizeof s,"%sSounds\\%s\\MAPS.SM0",root,map); ship(r,sm0,s);
    { char ss[64][64]; int k=dare_dir_files(level_dir,".SS0",ss,64);
      for(int i=0;i<k;i++){ rp(r,"    %sSounds\\%s\\%s\n",root,map,ss[i]); } }
    snprintf(s,sizeof s,"%sSounds\\%s\\%s\\MAPS.LM0",root,map,lg); ship(r,lm0,s);
    { char ls[64][64]; int k=dare_dir_files(eng,".LS0",ls,64);
      for(int i=0;i<k;i++) rp(r,"    %sSounds\\%s\\%s\\%s\n",root,map,lg,ls[i]); }
    for(int g=0;g<4;g++){
        char ld[1300]; snprintf(ld,sizeof ld,"%s%c%s",level_dir,sep,LANG[g]);
        snprintf(p,sizeof p,"%s%cMAPS.LM0",ld,sep); snprintf(s,sizeof s,"%sSounds\\%s\\%s\\MAPS.LM0",root,map,LANG[g]); ship(r,p,s);
        char ls[64][64]; int k=fexists(p)? dare_dir_files(ld,".LS0",ls,64) : 0;
        for(int i=0;i<k;i++) rp(r,"    %sSounds\\%s\\%s\\%s\n",root,map,LANG[g],ls[i]);
    }
    for(int i=0;i<3;i++){ char nm[200];
        if(i==0) snprintf(nm,sizeof nm,"%s_Ambiance",map); else if(i==1) snprintf(nm,sizeof nm,"%s_SFX",map); else snprintf(nm,sizeof nm,"S%s_Voice",map);
        snprintf(p,sizeof p,"%s%c%s.uax",sounds_dir,sep,nm); snprintf(s,sizeof s,"Sounds\\%s.uax",nm); ship(r,p,s); }
    snprintf(p,sizeof p,"%s%c..%cLipsynch%cint%cS%s_Voice",sounds_dir,sep,sep,sep,sep,map);
    if(dexists(p)) rp(r,"    Lipsynch\\int\\S%s_Voice\\*.bin\n",map);
    rp(r,"\nBuild complete: %d error(s), %d warning(s)\n",r->failed,r->warnings);
    return r->failed? 1 : 0;
}

/* in at least 22 of the 24 retail map banks: game code and class defaults reach them, so no map names them */
static const char *const SYNC_CORE_SM0[]={
    "CommonMusic.Play_theme_FisherDeath1", "CommonMusic.Play_theme_FisherPartA", "CommonMusic.Play_theme_FisherPartB",
    "CommonMusic.Play_theme_FisherPartC", "CommonMusic.Play_theme_FisherPartD", "CommonMusic.Play_theme_MissionSuccess",
    "CommonMusic.Play_theme_Missionfailure", "DestroyableObjet.Play_LittleLightDestroyed", "Door.Play_DoorJam",
    "Door.Play_WoodDoorClose", "Door.Play_WoodDoorOpen", "Door.Play_WoodDoorOpenSilent",
    "Electronic.Play_Sq_ComputerKeyBoard", "Electronic.Stop_Sq_ComputerKeyBoard", "Electronic.Stop_Seq_AlarmFindBody",
    "FisherFoley.Play_FisherRollWater", "GearCommon.Play_MediumGearFall", "GearCommon.Play_Random_CivilGearRun",
    "GearCommon.Play_Random_CivilGearWalk", "GenericLife.Play_GenericWhistle1", "GunCommon.Play_BulletHitHelmet",
    "GunCommon.Play_Random_BulletHitGlass", "GunCommon.Play_RifleEmpty", "GunCommon.Play_Switch_ShellSingleImpact",
    "Special.Play_Random_BulletHitFence", "ThrowObject.Play_WaterImpact" };
static const char *const SYNC_CORE_LM0[]={ "Lambert.Play_AlarmStage1Opt1", "Lambert.Play_AlarmStage1Opt2", "Lambert.Play_AlarmStage1Opt3" };

enum { SY_ONE, SY_MUSIC, SY_CAMERA, SY_BARK };
enum { SY_SM0, SY_LM0, SY_DLC1, SY_DLC2, SY_DLC3, SY_NSRC };
typedef struct { uint32_t id; char name[96]; int set, src, bank, done; } SyWant;
enum { SY_MAXW = 2048 };   /* a Chaos Theory bark set is about 240 events */

static uint32_t sy_id(DareProj *p, const char *name){
    for(int i=0;i<dp_nsym(p);i++){ uint32_t id; const char *nm=dp_sym_at(p,i,&id); if(nm && !strcasecmp(nm,name)) return id; }
    return 0;
}
static void sy_add(SyWant *w, int *n, uint32_t id, const char *name, int set){
    if(!id || *n>=SY_MAXW) return;
    for(int i=0;i<*n;i++) if(w[i].id==id) return;
    memset(&w[*n],0,sizeof w[*n]);
    w[*n].id=id; snprintf(w[*n].name,sizeof w[*n].name,"%s",name); w[*n].set=set; w[*n].src=-1; w[*n].bank=-1; (*n)++;
}
static int ends_with(const char *s, const char *tail){ size_t a=strlen(s), b=strlen(tail); return a>=b && !strcasecmp(s+a-b,tail); }
static int has_ci(const char *s, const char *needle){ size_t L=strlen(needle); for(;*s;s++) if(!strncasecmp(s,needle,L)) return 1; return 0; }
/* the "music" / "cameravoice" values, the "barks" list (SCCT-UnrealEd: the BarkBank of the map's pawns) and every
 * sound the map names */
static int sy_read_json(const char *json, SyWant *w, int *n, char *music, char *cam, int cap, char (*barks)[32], int *nbarks){
    music[0]=cam[0]=0; *nbarks=0;
    long len=0; uint8_t *d=read_file_all(json,&len); if(!d) return 1;
    char *t=(char*)realloc(d,(size_t)len+1); if(!t){ free(d); return 1; } t[len]=0;
    int in_sounds=0;
    for(char *line=t; line && *line; ){
        char *nl=strchr(line,'\n'); if(nl) *nl=0;
        char *q;
        if((q=strstr(line,"\"music\": \""))){ q+=10; snprintf(music,(size_t)cap,"%.*s",(int)(strcspn(q,"\"")),q); }
        if((q=strstr(line,"\"cameravoice\": \""))){ q+=16; snprintf(cam,(size_t)cap,"%.*s",(int)(strcspn(q,"\"")),q); }
        if((q=strstr(line,"\"barks\": ["))){ q+=10;
            for(const char *e=strchr(q,']'); (q=strchr(q,'"'))!=NULL && (!e || q<e) && *nbarks<16; ){ q++; size_t L=strcspn(q,"\"");
                snprintf(barks[(*nbarks)++],32,"%.*s",(int)(L<31? L : 31),q); q+=L+1; } }
        if(strstr(line,"\"sounds\"")) in_sounds=1;
        if(strstr(line,"\"surfaces\"")) in_sounds=0;
        char *pp=strstr(line,"\"path\": \""), *ip=strstr(line,"\"id\": \"");
        if(in_sounds && pp && ip){ char nm[96]; pp+=9; snprintf(nm,sizeof nm,"%.*s",(int)strcspn(pp,"\""),pp);
            sy_add(w,n,(uint32_t)strtoul(ip+7,NULL,16),nm,SY_ONE); }
        line= nl? nl+1 : NULL;
    }
    free(t); return 0;
}
/* what an event plays, as a hash: the same sound in two banks hashes the same, a variant does not */
static void sy_mix(uint64_t *h, uint64_t v){ *h^=v; *h*=1099511628211ULL; }
static uint64_t sy_sig_res(const DmBank *B, int ri, int depth){
    uint64_t h=1469598103934665603ULL;
    if(ri<0 || depth>16) return h;
    const DmRes *r=&B->rs[ri]; const uint32_t et=rd32(r->rec,4); sy_mix(&h,et);
    if(et==1){ char nm[48]; op_res_name(r,nm,sizeof nm); for(const char *c=nm;*c;c++) sy_mix(&h,(uint8_t)(*c|32)); sy_mix(&h,rd32(r->rec,0x0C)); return h; }
    uint32_t u[64], v[64]; int n=dm_members(B,r,u,v,64); if(n>64) n=64;
    sy_mix(&h,(uint32_t)n);
    for(int k=0;k<n;k++){ sy_mix(&h,v[k]); sy_mix(&h,sy_sig_res(B,dm_res_index(B,u[k]),depth+1)); }
    return h;
}
static uint64_t sy_sig_event(const DmBank *B, int ei){
    const DmEvent *e=&B->ev[ei]; uint64_t h=1469598103934665603ULL;
    sy_mix(&h,rd32(e->rec,4)); sy_mix(&h,e->a.kind);
    if(e->a.kind==DM_REF_RES) sy_mix(&h,sy_sig_res(B,dm_res_index(B,e->a.uid),0));
    else if(e->a.kind==DM_REF_EV){ int j=dm_ev_index(B,e->a.uid); if(j>=0) sy_mix(&h,rd32(B->ev[j].rec,0)); }
    return h;
}
static int sy_bank_ok(const DmModel *m, int b){ return b!=dm_fix_bank(m) && strncasecmp(m->b[b].name,"fix",3) && strcasecmp(m->b[b].name,"menu"); }
/* the bank holding id in the variant most banks hold, the first in container order on a tie; -1: none */
static int sy_pick(const DmModel *m, uint32_t id){
    uint64_t sig[128]; int bank[128], n=0;
    for(int b=0;b<m->nb && n<128;b++){ if(!sy_bank_ok(m,b)) continue;
        int e=op_ev_by_id(&m->b[b],id); if(e<0) continue;
        sig[n]=sy_sig_event(&m->b[b],e); bank[n]=b; n++; }
    int best=-1, bc=0;
    for(int i=0;i<n;i++){ int c=0; for(int j=0;j<n;j++) if(sig[j]==sig[i]) c++; if(c>bc){ bc=c; best=bank[i]; } }
    return best;
}
/* the first bank holding every event of a set, so a region's themes and their stops share one closure */
static int sy_pick_set(const DmModel *m, const SyWant *w, int n, int set){
    for(int b=0;b<m->nb;b++){ if(!sy_bank_ok(m,b)) continue;
        int all=1, any=0;
        for(int i=0;i<n && all;i++){ if(w[i].set!=set || w[i].done) continue; any=1; all= op_ev_by_id(&m->b[b],w[i].id)>=0; }
        if(any && all) return b; }
    return -1;
}
static int sy_bank_of(DareProj *p, const char *map){
    if(!p) return -1;
    const DmModel *m=dp_model(p);
    for(int b=0;b<m->nb;b++) if(!strcasecmp(m->b[b].name,map)) return b;
    return -1;
}
/* the prototype's Russian camera voice (assets_camera.h). Retail ships no RU set to import, but EnhancedSC ships
 * its audio, Sounds\English\Music_Russie.LS0, which these records point into. */
static int sy_ru_camera(DareProj *p, int b){
    DmModel *m=dp_model(p); dp_touch(p,b);
    uint32_t uid[32]; int nr=0;
    for(int pass=0;pass<2;pass++)
    for(const char *l=CAMRU_BANK_TXT; *l; ){
        const char *nl=strchr(l,'\n'); const size_t L= nl? (size_t)(nl-l) : strlen(l);
        const char kind=l[0];
        if(L>2 && l[1]==' ' && ((pass==0 && kind=='R') || (pass==1 && kind=='E'))){
            char line[700]; snprintf(line,sizeof line,"%.*s",(int)L,l);
            const size_t want= kind=='R'? 2*DM_S2 : 2*DM_S1;
            char *tok[24]; int nt=0;
            for(char *s=strtok(line," "); s && nt<24; s=strtok(NULL," ")) tok[nt++]=s;
            const char *hx=NULL; for(int i=0;i<nt && !hx;i++) if(strlen(tok[i])==want) hx=tok[i];
            if(!hx || nt<4) return op_fail("assets_camera.h: a malformed %c line",kind);
            DmBank *T=&m->b[b];
            if(kind=='R'){
                if(nr>=32) return op_fail("assets_camera.h: too many records");
                uint8_t rec[DM_S2]; op_unhex(hx,rec,DM_S2);
                uint32_t id=rd32(rec,0); if(op_res_by_id(T,id)>=0) id=op_mint_res_id(p,b,id>>16);
                DmRes *r=dm_new_res(m,T,-1); memcpy(r->rec,rec,DM_S2); wr32(r->rec,0,id);
                const uint32_t ru=r->uid;
                if(rd32(rec,4)==10){ DmNode *x=dm_new_node(m,T,-1); x->et=10; x->stride=12; T->rs[dm_res_index(T,ru)].node=x->uid; }
                uid[nr++]=ru;
            } else {
                const uint32_t ref=(uint32_t)strtoul(tok[3],NULL,10)&0x3FFFFFFFu;
                if(ref>=(uint32_t)nr) return op_fail("assets_camera.h: an event plays a record that is not there");
                DmEvent *e=dm_new_event(m,T,-1); op_unhex(hx,e->rec,DM_S1);
                e->a.kind=DM_REF_RES; e->a.uid=uid[ref]; e->a.raw=0;
                e->b.kind=DM_REF_RAW; e->b.raw=rd32(e->rec,0x0C);
            }
        }
        l= nl? nl+1 : l+L;
    }
    /* the Randoms' elements: a member (bit 30, the language container's flag, then the record's index) and its weight */
    for(const char *l=CAMRU_SECTION3_TXT; (l=strstr(l,"RANDOM off="))!=NULL; l++){
        int off=0, res=0, n=0;
        if(sscanf(l,"RANDOM off=%d res=%d n=%d",&off,&res,&n)!=3 || res<0 || res>=nr || off<0 || off+12*n>(int)sizeof CAMRU_SECTION3_BIN)
            return op_fail("assets_camera.h: a malformed RANDOM");
        DmBank *T=&m->b[b];
        for(int k=0;k<n;k++){
            const uint8_t *el=CAMRU_SECTION3_BIN+off+12*k;
            const uint32_t mi=rd32(el,0)&0x3FFFFFFFu; if(mi>=(uint32_t)nr) return op_fail("assets_camera.h: a Random names a record that is not there");
            DmRes *o=&T->rs[dm_res_index(T,uid[res])];
            dm_elem_insert(T,o,k,el,uid[mi]);
        }
    }
    return 0;
}

int op_sync_level(const char *level_dir, const char *sounds_dir, DareProj *open, DareBuildReport *r){
    op_clear_error();
    memset(r,0,sizeof *r);
    if(!level_dir || !*level_dir || !sounds_dir || !*sounds_dir) return op_fail("no level folder");
    const char sep= strchr(level_dir,'\\')? '\\' : '/';
    char map[128];
    {   char tmp[1100]; snprintf(tmp,sizeof tmp,"%s",level_dir);
        size_t L=strlen(tmp); while(L && (tmp[L-1]=='\\' || tmp[L-1]=='/')) tmp[--L]=0;
        const char *b=strrchr(tmp,'\\'), *b2=strrchr(tmp,'/'); if(b2>b) b=b2;
        snprintf(map,sizeof map,"%s",b? b+1 : tmp); }
    if(!map[0]) return op_fail("no level folder");
    rp(r,"Syncing %s\n",map);
    /* Chaos Theory: English is int\, and the core set is measured from the retail banks (below) */
    char cp[1300]; snprintf(cp,sizeof cp,"%s%cMAPS.SM0",sounds_dir,sep);
    const int ct=ct_container(cp);
    const char *lg= ct? "int" : "English";
    char projp[2][1400], lm_label[32]; snprintf(lm_label,sizeof lm_label,"%s\\MAPS.LM0",lg);
    snprintf(projp[0],sizeof projp[0],"%s%cMAPS.SM0.redare",level_dir,sep);
    snprintf(projp[1],sizeof projp[1],"%s%c%s%cMAPS.LM0.redare",level_dir,sep,lg,sep);
    const char *const LABEL[2]={ "MAPS.SM0", lm_label };
    DareProj *pj[2]={ NULL, NULL }; int own[2]={ 0, 0 }, tb[2]={ -1, -1 };
    for(int k=0;k<2;k++){
        if(open && same_file(dp_path(open),projp[k])) pj[k]=open;
        else if(fexists(projp[k])){ char err[600]=""; pj[k]=dp_open(projp[k],err,sizeof err); own[k]=pj[k]!=NULL;
            if(!pj[k]){ rp(r,"  %s: %s\n",LABEL[k],err); r->failed++; } }
        else rp(r,"  %s: no project\n",LABEL[k]);
        if(pj[k] && (tb[k]=sy_bank_of(pj[k],map))<0){ rp(r,"  %s: no sound map named %s\n",LABEL[k],map); r->failed++; }
    }
    DareProj *names= pj[0]? pj[0] : pj[1];
    SyWant *w=(SyWant*)calloc(SY_MAXW,sizeof(SyWant)); int nw=0;
    DmModel *src[SY_NSRC]={ NULL };
    int added[2]={ 0, 0 };
    if(!names || r->failed || !w){ if(!names) r->failed++; goto done; }
    if(dp_nsym(names)<=0){ rp(r,"  the project has no UAX names\n"); r->failed++; goto done; }
    /* the want-list: what the map names, the core set, the region music, the camera voice */
    char json[1400], music[32], cam[32];
    snprintf(json,sizeof json,"%s%c..%cMaps%c%s_sound.json",sounds_dir,sep,sep,sep,map);
    char barks[16][32]; int nbarks=0;
    if(sy_read_json(json,w,&nw,music,cam,(int)sizeof music,barks,&nbarks)) rp(r,"  No map sound data yet; save the map in UnrealEd.\n");
    /* Chaos Theory's NPC barks: a pawn's BarkBank (BC_<Nation>Exp / Inexp) is answered from its two
     * SCX_Barks_ packages, kept in the dialogue bank; a package name is taken as it is */
    for(int k=0;k<nbarks;k++){
        char pk[2][64]; int np=0; const char *b=barks[k]; size_t L=strlen(b);
        if(!strncasecmp(b,"SCX_Barks_",10)) snprintf(pk[np++],64,"%s",b);
        else if(!strncasecmp(b,"BC_",3) && L>8){
            const int inexp= ends_with(b,"Inexp"); const size_t nl=L-3-(inexp? 5 : 3);
            if(inexp || ends_with(b,"Exp")){
                snprintf(pk[np++],64,"SCX_Barks_%.*s%s",(int)nl,b+3,inexp? "Inexperienced" : "Experienced");
                snprintf(pk[np++],64,"SCX_Barks_Fight_%.*s%s",(int)nl,b+3,inexp? "Inexp" : "Exp"); } }
        if(!np){ rp(r,"  Barks %s: not a BarkBank (BC_<Nation>Exp / Inexp)\n",b); r->warnings++; continue; }
        for(int j=0;j<np;j++){ const size_t pl=strlen(pk[j]); int got=0;
            for(int i=0;i<dp_nsym(names);i++){ uint32_t id; const char *nm=dp_sym_at(names,i,&id);
                if(nm && !strncasecmp(nm,pk[j],pl) && nm[pl]=='.'){ sy_add(w,&nw,id,nm,SY_BARK); got++; } }
            if(!got){ rp(r,"  Barks %s: no package %s\n",b,pk[j]); r->warnings++; } }
        rp(r,"  Barks: %s\n",b);
    }
    if(!ct) for(size_t i=0;i<sizeof SYNC_CORE_SM0/sizeof SYNC_CORE_SM0[0];i++) sy_add(w,&nw,sy_id(names,SYNC_CORE_SM0[i]),SYNC_CORE_SM0[i],SY_ONE);
    if(!ct) for(size_t i=0;i<sizeof SYNC_CORE_LM0/sizeof SYNC_CORE_LM0[0];i++) sy_add(w,&nw,sy_id(names,SYNC_CORE_LM0[i]),SYNC_CORE_LM0[i],SY_ONE);
    {   const char *tok= !strcasecmp(music,"usa")? "USA" : !strcasecmp(music,"georgie")? "Georgie" : !strcasecmp(music,"birmanie")? "Birmanie" : NULL;
        if(!strcasecmp(music,"russie")) rp(r,"  Russie music isn't available yet.\n");
        if(tok) for(int i=0;i<dp_nsym(names);i++){ uint32_t id; const char *nm=dp_sym_at(names,i,&id);
            if(nm && !strncasecmp(nm,"CommonMusic.",12) && (has_ci(nm,"Play_theme_") || has_ci(nm,"Stop_theme_")) &&
               (has_ci(nm,"Combat") || has_ci(nm,"Stress")) && ends_with(nm,tok)) sy_add(w,&nw,id,nm,SY_MUSIC); } }
    const char *xx= !strcasecmp(cam,"usa")? "US" : !strcasecmp(cam,"georgia")? "GE" : !strcasecmp(cam,"china")? "CH" : !strcasecmp(cam,"russia")? "RU" : NULL;
    if(xx){ static const char *const LINE[3]={ "CSeePlayer", "CFindCorpse", "IAFindCorpse" };
        for(int i=0;i<3;i++){ char nm[96]; snprintf(nm,sizeof nm,"Camera.Play_Random_%s%s",xx,LINE[i]); sy_add(w,&nw,sy_id(names,nm),nm,SY_CAMERA); } }
    /* already in the level */
    int have=0;
    for(int i=0;i<nw;i++) if(build_has_event(pj[0],w[i].id) || build_has_event(pj[1],w[i].id)){ w[i].done=1; have++; }
    /* donors: the base containers, then the DLC maps' for anything but music */
    {   char p[1400];
        static const char *const DLC[3]={ "1_6_1_1KolaCell", "1_7_1_1VselkaInfiltration", "1_7_1_2Vselka" };
        for(int k=0;k<SY_NSRC;k++){
            if(k==SY_SM0) snprintf(p,sizeof p,"%s%cMAPS.SM0",sounds_dir,sep);
            else if(k==SY_LM0) snprintf(p,sizeof p,"%s%c%s%cMAPS.LM0",sounds_dir,sep,lg,sep);
            else snprintf(p,sizeof p,"%s%c%s%cMAPS.SM0",sounds_dir,sep,DLC[k-SY_DLC1],sep);
            if(!fexists(p)) continue;
            src[k]=dm_load(p);
            if(src[k]->err[0] || op_donor_fit(names,src[k])){ rp(r,"  cannot read %s: %s\n",p,src[k]->err[0]? src[k]->err : op_error()); dm_free(src[k]); src[k]=NULL; } }
        if(!src[SY_SM0] && !src[SY_LM0]){ rp(r,"  no retail MAPS.SM0 / %s in %s to copy from\n",lm_label,sounds_dir); r->failed++; goto done; } }
    /* Chaos Theory's core set: what game code plays and no map names, as the events all but two retail campaign
     * banks hold (all but one co-op bank when the map's .ini says Multiplayer=true) */
    if(ct && src[SY_SM0]){
        static const char *const COOP[7]={ "00_Training_Coop","01_Panama","02_seoulthree","03_ChemBunker","04_GCS","05_NuclearPlant","07_UNhq" };
        char ini[1400]; snprintf(ini,sizeof ini,"%s%c..%cMaps%c%s.ini",sounds_dir,sep,sep,sep,map);
        int coop=0; { long n=0; uint8_t *t=read_file_all(ini,&n);
            if(t){ char *s=(char*)realloc(t,(size_t)n+1); if(s){ s[n]=0; const char *q=strstr(s,"Multiplayer=");
                    coop= q && !strncasecmp(q+12,"true",4); free(s); } else free(t); } }
        const DmModel *S=src[SY_SM0]; int grp[64], ng=0;
        for(int b=0;b<S->nb && ng<64;b++){ if(!sy_bank_ok(S,b)) continue;
            int is=0; for(int k=0;k<7;k++) if(!strcasecmp(S->b[b].name,COOP[k])) is=1;
            if(is==coop) grp[ng++]=b; }
        const int thr= ng-(coop? 1 : 2);
        for(int g=0;g<ng && thr>0;g++){ const DmBank *B=&S->b[grp[g]];
            for(int e=0;e<B->nev;e++){ const uint32_t id=rd32(B->ev[e].rec,0); int c=0;
                for(int h=0;h<ng;h++) if(op_ev_by_id(&S->b[grp[h]],id)>=0) c++;
                if(c<thr) continue;
                const char *full=NULL; for(int i=0;i<dp_nsym(names) && !full;i++){ uint32_t sid; const char *s=dp_sym_at(names,i,&sid); if(s && sid==id) full=s; }
                const int before=nw; sy_add(w,&nw,id,full? full : "?",SY_ONE);
                if(nw>before && (build_has_event(pj[0],id) || build_has_event(pj[1],id))) w[nw-1].done=1; } }
        rp(r,"  Core set: %s banks\n",coop? "co-op" : "campaign");
    }
    /* Chaos Theory: the stock Fix banks stay loaded beside a map's own containers, so what they hold is there */
    if(ct){ int infix=0;
        for(int i=0;i<nw;i++) if(!w[i].done && (stock_fix_has(src[SY_SM0],w[i].id) || stock_fix_has(src[SY_LM0],w[i].id))){ w[i].done=1; infix++; }
        if(infix) rp(r,"  %d in the stock Fix bank, always loaded\n",infix); }
    /* a region's names retail never plays (CommonMusic names Stop_theme_ events no bank holds) are not needed */
    int unused=0;
    for(int i=0;i<nw;i++){
        if(w[i].done || w[i].set==SY_ONE || (w[i].set==SY_CAMERA && xx && !strcmp(xx,"RU"))) continue;
        const DmModel *m= w[i].set==SY_MUSIC? src[SY_SM0] : src[SY_LM0];
        int held=0; for(int b=0;m && b<m->nb && !held;b++) held= sy_bank_ok(m,b) && op_ev_by_id(&m->b[b],w[i].id)>=0;
        if(!held){ w[i].done=1; unused++; } }
    /* sets first: a region's music from one bank, the camera voice from one bank */
    if(src[SY_SM0]){ int b=sy_pick_set(src[SY_SM0],w,nw,SY_MUSIC);
        if(b>=0) for(int i=0;i<nw;i++) if(w[i].set==SY_MUSIC && !w[i].done){ w[i].src=SY_SM0; w[i].bank=b; } }
    if(xx && strcmp(xx,"RU") && src[SY_LM0]){ int b=sy_pick_set(src[SY_LM0],w,nw,SY_CAMERA);
        if(b>=0) for(int i=0;i<nw;i++) if(w[i].set==SY_CAMERA && !w[i].done){ w[i].src=SY_LM0; w[i].bank=b; } }
    for(int i=0;i<nw;i++){
        if(w[i].done || w[i].src>=0 || (w[i].set==SY_CAMERA && xx && !strcmp(xx,"RU"))) continue;
        for(int k=0;k<SY_NSRC && w[i].src<0;k++){
            if(!src[k] || (k>=SY_DLC1 && !strncasecmp(w[i].name,"CommonMusic.",12))) continue;
            const int b=sy_pick(src[k],w[i].id); if(b>=0){ w[i].src=k; w[i].bank=b; } } }
    /* the copies: one import per donor bank, into the container retail keeps the event in */
    for(int k=0;k<2;k++) if(pj[k] && tb[k]>=0) dp_step(pj[k],"Sync from Map");
    for(int i=0;i<nw && !r->failed;i++){
        if(w[i].done || w[i].src<0) continue;
        const int t= w[i].src==SY_LM0? 1 : 0;
        if(!pj[t] || tb[t]<0){ rp(r,"  Skipped %s: %s has no project\n",w[i].name,LABEL[t]); continue; }
        uint32_t ids[SY_MAXW]; int n=0;
        for(int j=i;j<nw;j++) if(!w[j].done && w[j].src==w[i].src && w[j].bank==w[i].bank && !build_has_event(pj[t],w[j].id)) ids[n++]=w[j].id;
        if(n){
            const DmModel *D=src[w[i].src]; int nres=0;
            /* Chaos Theory: a custom map's container has no fix bank, so a retail event that plays one of fix's
             * records cannot come in; it is skipped, not the whole sync */
            if(op_graft_in(pj[t],tb[t],src[w[i].src],w[i].bank,ids,n,NULL,NULL,0,&nres)){
                if(!ct){ rp(r,"  Failed: %s (%s)\n",op_error(),D->b[w[i].bank].name); r->failed++; break; }
                rp(r,"  Skipped %d from %s: %s\n",n,D->b[w[i].bank].name,op_error()); r->warnings++; }
        }
        for(int j=i;j<nw;j++) if(!w[j].done && w[j].src==w[i].src && w[j].bank==w[i].bank){
            w[j].done=1; if(build_has_event(pj[t],w[j].id)){ rp(r,"  Added %s\n",w[j].name); added[t]++; } }
    }
    if(!r->failed && xx && !strcmp(xx,"RU") && pj[1] && tb[1]>=0){
        int need=0; for(int i=0;i<nw;i++) if(w[i].set==SY_CAMERA && !w[i].done) need++;
        if(need){
            if(sy_ru_camera(pj[1],tb[1])){ rp(r,"  Failed: Russian camera voice: %s\n",op_error()); r->failed++; }
            else for(int i=0;i<nw;i++) if(w[i].set==SY_CAMERA){ w[i].done=1; added[1]++; rp(r,"  Added %s\n",w[i].name); } } }
    for(int k=0;k<2;k++) if(pj[k] && tb[k]>=0){ if(r->failed) dp_cancel(pj[k]); else dp_commit(pj[k]); }
    /* footsteps and bullet hits: a map whose level code Special does not declare answers them with the
     * universal set (EnhancedSC's Play_Switch_*_Custom), rebuilt whenever any of its three Plays is missing */
    if(!r->failed && !ct && pj[0] && tb[0]>=0){
        DmBank *S=&dp_model(pj[0])->b[tb[0]];
        char code[8]="", want[96]; int own_set=0;
        if(!dare_level_code(S->name,code,sizeof code) && code[0]){
            snprintf(want,sizeof want,"Special.Play_Switch_FisherMove%s",code);
            for(int i=0;i<dp_nsym(pj[0]) && !own_set;i++){ const char *nm=dp_sym_at(pj[0],i,NULL); own_set= nm && !strcasecmp(nm,want); } }
        const int gone= op_ev_by_id(S,0x000003B0u)<0 || op_ev_by_id(S,0x000003B1u)<0 || op_ev_by_id(S,0x000003B2u)<0;
        if(!own_set && gone){
            int nres=0;
            if(op_surface_universal(pj[0],tb[0],sounds_dir,&nres)){ rp(r,"  Failed: surfaces: %s\n",op_error()); r->failed++; }
            else { rp(r,"  Added every surface (footsteps and bullet hits, %d resources)\n",nres); added[0]++; }
        }
    }
    /* what retail could not supply: the author's own events, or a region retail does not ship */
    {   int none=0;
        for(int i=0;i<nw;i++) if(!w[i].done){ if(none<40) rp(r,"  Not found: %s\n",w[i].name); none++; }
        r->missing=none; r->warnings+=none;
        (void)have; (void)unused; }
    for(int k=0;k<2;k++) if(pj[k] && (added[k] || dp_dirty(pj[k])) && !r->failed && dp_save(pj[k])){ rp(r,"  %s: not saved: %s\n",LABEL[k],dp_error(pj[k])); r->failed++; }
done:
    for(int k=0;k<SY_NSRC;k++) dm_free(src[k]);
    for(int k=0;k<2;k++) if(own[k]) dp_close(pj[k]);
    free(w);
    rp(r,"\nSync complete: %d sound(s) added, %d error(s), %d warning(s)\n",added[0]+added[1],r->failed,r->warnings);
    return r->failed? 1 : 0;
}
