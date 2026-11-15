/* Streamed dialogue: lines in a .LS0 beside the container, named from the shipped lipsync. An edited .LS0 is
 * carried by the project and written beside the export; the original is never touched. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dare.h"
#include "ops_int.h"
#ifdef _WIN32
  #include <windows.h>
#else
  #include <dirent.h>
#endif

#define A4(x) (((x)+3u)&~3u)
/* an external Sample: id, etype 1, +0x0C size, +0x14 offset, +0x30 frames, +0x34 size, +0x40
 * byterate, +0x44 freq, +0x4C codec 2, the stream's name at +0x50 */
#define T_EXT_RES "03003f000100000001000000afac000000000000000000000000f6ff01000000000000000100000001000000000000002f4d0100afac00000000000000000000584d0000a08c00001000010002000000315f315f322e4c53300000000000000000000000000000000000000000000000000000000000000001000000ffffffff"

static int ends_ls0(const char *f){ size_t L=strlen(f); return L>=5 && !strcasecmp(f+L-4,".ls0"); }
static int is_voice(const DmRes *r){
    if(!op_is_external(r) || rd32(r->rec,0x4C)!=2) return 0;
    char f[48]; op_res_name(r,f,sizeof f); return ends_ls0(f);
}

typedef struct { char name[96]; uint32_t ms; } LipEnt;
typedef struct { uint32_t id, ms, off; } VRec;
typedef struct { uint32_t id; char name[96]; char conv[80]; int line; int slot; } VLine;

static int conv_of(const char *name, char *conv, int cap, int *lineno){
    const char *u=strrchr(name,'_'); if(!u||!u[1]) return 1;
    for(const char *c=u+1;*c;c++) if(*c<'0'||*c>'9') return 1;
    *lineno=atoi(u+1);
    int k=(int)(u-name); if(k>=cap) k=cap-1;
    memcpy(conv,name,(size_t)k); conv[k]=0;
    return 0;
}
/* the uax gives "S3_4_2Voice.Play_34_01_02", the lipsync file is "34_01_02.bin" or "Play_34_01_02.bin" */
static const char* bare(const char *name){
    const char *d=strrchr(name,'.'); if(d) name=d+1;
    if(!strncmp(name,"Play_",5)) name+=5;
    return name;
}
static const LipEnt* lip_find(const LipEnt *le, int nle, const char *name){
    const char *b=bare(name);
    for(int i=0;i<nle;i++) if(!strcasecmp(bare(le[i].name),b)) return &le[i];
    return NULL;
}
static int lip_add(LipEnt **le, int *n, int *cap, const char *dir, const char *fn){
    size_t L=strlen(fn); if(L<=4 || strcasecmp(fn+L-4,".bin")) return 0;
    char path[1800]; snprintf(path,sizeof path,"%s/%s",dir,fn);
    FILE *f=fopen(path,"rb"); if(!f) return 0;
    uint8_t h[12]; size_t got=fread(h,1,12,f); fclose(f); if(got<12) return 0;
    if(*n>=*cap){ *cap=*cap? *cap*2 : 128; *le=(LipEnt*)realloc(*le,(size_t)*cap*sizeof(LipEnt)); }
    snprintf((*le)[*n].name,sizeof (*le)[*n].name,"%.*s",(int)(L-4),fn);
    (*le)[*n].ms=rd32(h,8); (*n)++;
    return 0;
}

/* the id a record had before this owner's relabel */
static uint32_t orig_id(const uint8_t *kv, uint32_t L, uint32_t cur, int resource){
    for(uint32_t i=0;i+12<=L;i+=12) if((int)rd32(kv,i+8)==resource && rd32(kv,i+4)==cur) return rd32(kv,i);
    return cur;
}

/* a clip is named by its duration (<line>.bin's ms at +0x08); lines with no lipsync are placed outwards from the
 * pinned ones, and anything not forced is refused, never guessed */
int op_retag_voice_from_lipsync(DareProj *p, int b, const char *dir, uint32_t package, int *out_total, int *out_changed){
    if(out_total) *out_total=0;
    if(out_changed) *out_changed=0;
    op_clear_error();
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(!dir || !*dir) return op_fail("no lipsync folder given");
    if(dp_nsym(p)<=0) return op_fail("the project has no UAX names");
    const int tol=2;   /* the ms field is rounded, so a record's own rounding can differ by 1 */
    int rc=1;
    LipEnt *le=NULL; int nle=0, cle=0;
    VRec *vr=NULL; int nvr=0;
    VLine *vl=NULL; int nvl=0;
    int *assign=NULL;
    uint32_t L=0; const uint8_t *prior=dm_kv_get(&B->kv,"retag.voice",&L);
    #define FAILV(...) do{ op_fail(__VA_ARGS__); goto done; }while(0)

#ifdef _WIN32
    { char pat[1700]; snprintf(pat,sizeof pat,"%s\\*.bin",dir); WIN32_FIND_DATAA fd; HANDLE h=FindFirstFileA(pat,&fd);
      if(h!=INVALID_HANDLE_VALUE){ do lip_add(&le,&nle,&cle,dir,fd.cFileName); while(FindNextFileA(h,&fd)); FindClose(h); } }
#else
    { DIR *dp=opendir(dir); struct dirent *de; if(dp){ while((de=readdir(dp))) lip_add(&le,&nle,&cle,dir,de->d_name); closedir(dp); } }
#endif
    if(!nle) FAILV("no .bin lipsync files in %s",dir);

    /* the package holding the most streamed lines is the dialogue when none is named */
    if(!package){
        uint32_t pk[256]; int cnt[256], npk=0;
        for(int i=0;i<B->nrs;i++){ if(!op_is_external(&B->rs[i])) continue;
            uint32_t g=rd32(B->rs[i].rec,0)>>16; int k=-1;
            for(int j=0;j<npk;j++) if(pk[j]==g){ k=j; break; }
            if(k<0 && npk<256){ k=npk++; pk[k]=g; cnt[k]=0; }
            if(k>=0) cnt[k]++; }
        int best=-1; for(int i=0;i<npk;i++) if(best<0||cnt[i]>cnt[best]) best=i;
        if(best<0) FAILV("the sound map holds no streamed voice records");
        package=pk[best];
    }
    vr=(VRec*)calloc((size_t)B->nrs+1,sizeof(VRec));
    for(int i=0;i<B->nrs;i++){ const DmRes *r=&B->rs[i];
        if(!op_is_external(r)) continue;
        uint32_t id=orig_id(prior,L,rd32(r->rec,0),1);
        if((id>>16)!=package) continue;
        uint32_t fq=rd32(r->rec,0x44), fr=rd32(r->rec,0x30); if(!fq) continue;
        vr[nvr].id=id; vr[nvr].off=rd32(r->rec,0x14); vr[nvr].ms=(uint32_t)(((uint64_t)fr*1000u+fq/2)/fq); nvr++; }
    if(!nvr) FAILV("no streamed voice records of package 0x%04x in %s",package,B->name);
    for(int i=1;i<nvr;i++){ VRec t=vr[i]; int j=i-1; while(j>=0 && vr[j].off>t.off){ vr[j+1]=vr[j]; j--; } vr[j+1]=t; }

    vl=(VLine*)calloc((size_t)dp_nsym(p)+1,sizeof(VLine));
    for(int i=0;i<dp_nsym(p);i++){ uint32_t id; const char *nm=dp_sym_at(p,i,&id);
        if(!nm || (id>>16)!=package) continue;
        int ln; char cv[80]; if(conv_of(bare(nm),cv,sizeof cv,&ln)) continue;
        vl[nvl].id=id; snprintf(vl[nvl].name,sizeof vl[nvl].name,"%s",nm); snprintf(vl[nvl].conv,sizeof vl[nvl].conv,"%s",cv);
        vl[nvl].line=ln; vl[nvl].slot=-1; nvl++; }
    if(nvl<nvr) FAILV("the UAX lists %d line(s) of package 0x%04x but the sound map holds %d record(s)",nvl,package,nvr);
    assign=(int*)malloc(sizeof(int)*(size_t)nvr); for(int i=0;i<nvr;i++) assign[i]=-1;

    /* anchors: a line whose duration matches exactly one record */
    {   int *ncand=(int*)calloc((size_t)nvl,sizeof(int)), *only=(int*)calloc((size_t)nvl,sizeof(int)); int bad=0;
        for(int i=0;i<nvl;i++){ const LipEnt *E=lip_find(le,nle,vl[i].name); if(!E){ ncand[i]=-1; continue; }
            for(int q=0;q<nvr;q++){ long d=(long)vr[q].ms-(long)E->ms; if(d<0) d=-d; if(d<=tol){ ncand[i]++; only[i]=q; } } }
        for(int i=0;i<nvl && !bad;i++) if(ncand[i]==1){
            if(assign[only[i]]>=0){ op_fail("%s and %s both match one record by duration (%u ms) -- cannot resolve",vl[i].name,vl[assign[only[i]]].name,vr[only[i]].ms); bad=1; break; }
            assign[only[i]]=i; vl[i].slot=only[i]; }
        /* a shared duration goes to the free candidate nearest its own conversation; a tie is refused */
        for(int i=0;i<nvl && !bad;i++){ if(ncand[i]<=1) continue;
            const LipEnt *E=lip_find(le,nle,vl[i].name); long b1=-1,b2=-1; int bp1=-1;
            for(int q=0;q<nvr;q++){ long d=(long)vr[q].ms-(long)E->ms; if(d<0) d=-d; if(d>tol || assign[q]>=0) continue;
                long best=-1;
                for(int k=0;k<nvl;k++) if(k!=i && vl[k].slot>=0 && !strcmp(vl[k].conv,vl[i].conv)){ long dd=vl[k].slot-q; if(dd<0) dd=-dd; if(best<0||dd<best) best=dd; }
                if(best<0) best=1<<28;
                if(b1<0||best<b1){ b2=b1; b1=best; bp1=q; } else if(b2<0||best<b2) b2=best; }
            if(bp1<0){ op_fail("%s has no free record of its duration left",vl[i].name); bad=1; break; }
            if(b2>=0 && b2==b1){ op_fail("%s could sit on two records equally close to its conversation -- cannot resolve",vl[i].name); bad=1; break; }
            assign[bp1]=i; vl[i].slot=bp1; }
        free(ncand); free(only); if(bad) goto done;
    }
    {   int miss=0; for(int i=0;i<nvl;i++) if(vl[i].slot<0 && lip_find(le,nle,vl[i].name)) miss++;
        if(miss) dare_log(DARE_LOG_INFO,"voicetag: %d line(s) with lipsync have no record of their duration -- not in this container\n",miss); }

    /* the rest grow out from the anchors */
    {   int freen=0, remain=0;
        for(int q=0;q<nvr;q++) if(assign[q]<0) freen++;
        for(int i=0;i<nvl;i++) if(vl[i].slot<0 && !lip_find(le,nle,vl[i].name)) remain++;
        if(freen!=remain) FAILV("%d record(s) are unnamed but %d line(s) without lipsync are unplaced -- the lipsync set does not describe this sound map",freen,remain);
        for(int moved=1;moved;){ moved=0;
            for(int q=0;q<nvr;q++){ if(assign[q]>=0) continue;
                int hit=-1, nhit=0;
                for(int s=-1;s<=1;s+=2){ int o=q+s; if(o<0||o>=nvr||assign[o]<0) continue;
                    const VLine *nb=&vl[assign[o]]; int want=nb->line+(s<0? 1 : -1);
                    for(int i=0;i<nvl;i++) if(vl[i].slot<0 && vl[i].line==want && !strcmp(vl[i].conv,nb->conv) && !lip_find(le,nle,vl[i].name)){ if(hit!=i){ hit=i; nhit++; } break; } }
                if(nhit==1){ assign[q]=hit; vl[hit].slot=q; moved=1; } } }
        for(int moved=1;moved;){ moved=0;
            for(int q=0;q<nvr;q++){ if(assign[q]>=0) continue;
                int hit=-1, nconv=0; char seen[80]="";
                for(int s=-1;s<=1;s+=2){ int o=q+s; if(o<0||o>=nvr||assign[o]<0) continue;
                    const char *cv=vl[assign[o]].conv; if(seen[0] && !strcmp(seen,cv)) continue;
                    int best=-1;
                    for(int i=0;i<nvl;i++) if(vl[i].slot<0 && !strcmp(vl[i].conv,cv) && !lip_find(le,nle,vl[i].name)) if(best<0||vl[i].line<vl[best].line) best=i;
                    if(best>=0){ snprintf(seen,sizeof seen,"%s",cv); hit=best; nconv++; } }
                if(nconv==1){ assign[q]=hit; vl[hit].slot=q; moved=1; } } }
        int fp=-1, fl=-1, nf=0, nl=0;
        for(int q=0;q<nvr;q++) if(assign[q]<0){ fp=q; nf++; }
        for(int i=0;i<nvl;i++) if(vl[i].slot<0 && !lip_find(le,nle,vl[i].name)){ fl=i; nl++; }
        if(nf==1 && nl==1){ assign[fp]=fl; vl[fl].slot=fp; }
        else if(nf){ char names[400]=""; int o=0;
            for(int i=0;i<nvl && o<300;i++) if(vl[i].slot<0 && !lip_find(le,nle,vl[i].name)) o+=snprintf(names+o,sizeof names-(size_t)o,"%s%s",o?", ":"",vl[i].name);
            FAILV("%d record(s) could not be named without guessing (unplaced: %s)",nf,names); }
    }

    /* a voice line's Sample carries the same id as its Play, so both tables move together */
    {   DareRetag2 *rt=(DareRetag2*)malloc(sizeof(DareRetag2)*(size_t)(2*nvr+1)); int k=0;
        for(int q=0;q<nvr;q++){ uint32_t to=vl[assign[q]].id; if(to==vr[q].id) continue;
            rt[k].from=vr[q].id; rt[k].to=to; rt[k].resource=0; k++; }
        for(int i=0,n0=k;i<n0;i++){ rt[k]=rt[i]; rt[k].resource=1; k++; }
        if(out_total) *out_total=nvr;
        if(out_changed) *out_changed=k/2;
        rc=op_retag(p,b,"voice",rt,k);
        free(rt);
    }
done:
    free(le); free(vr); free(vl); free(assign);
    return rc;
    #undef FAILV
}

static int file_shared(DareProj *p, int b, const char *file){
    DmModel *m=dp_model(p);
    for(int k=0;k<m->nb;k++){ if(k==b) continue;
        for(int i=0;i<m->b[k].nrs;i++){ char f[48]; if(!op_is_external(&m->b[k].rs[i])) continue; op_res_name(&m->b[k].rs[i],f,sizeof f); if(!strcasecmp(f,file)) return 1; } }
    return 0;
}
/* a WAV a dialogue line can be encoded from */
static int16_t* voice_wav(const char *wav, long freq, long *fr, int *rate){
    int ch; int16_t *pcm=op_read_wav(wav,fr,&ch,rate);
    if(!pcm){ op_fail("%s is not a 16-bit PCM WAV",wav); return NULL; }
    if(ch!=1){ free(pcm); op_fail("%s: %d channels; a dialogue line is mono",wav,ch); return NULL; }
    if(*fr<=0){ free(pcm); op_fail("%s holds no samples",wav); return NULL; }
    if(*rate<8000 || *rate>48000){ free(pcm); op_fail("%d Hz is outside the 8000..48000 the voice encoder takes",*rate); return NULL; }
    if(freq>0 && freq!=*rate){ free(pcm); op_fail("%s is %d Hz -- the line plays at %ld Hz; resample it first",wav,*rate,freq); return NULL; }
    return pcm;
}
/* the size a record declares is the bank's own, from its header -- not the encoder's output,
 * which carries the bank's trailing alignment (retail: 114290 declared, the next at 114292) */
static uint32_t declared(const uint8_t *enc, size_t n){
    long o[2],s[2],f[2]; int c=0;
    if(!codec8_segment_table(enc,n,2,o,s,f,&c) && c>=1 && s[0]>0 && (size_t)s[0]<=n) return (uint32_t)s[0];
    return (uint32_t)n;
}
static void geom(DmRes *r, uint32_t off, uint32_t size, uint32_t frames){
    if(rd32(r->rec,0x34)==rd32(r->rec,0x0C)) wr32(r->rec,0x34,size);
    wr32(r->rec,0x0C,size); wr32(r->rec,0x14,off); wr32(r->rec,0x30,frames);
}

int op_add_voice_line(DareProj *p, int b, uint32_t id, const char *ls0, const char *wav, long freq, long vol16, uint32_t *out_res){
    op_clear_error();
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(op_ev_by_id(B,id)>=0) return op_fail("event 0x%08x is already in this sound map",id);
    if(op_res_by_id(B,id)>=0) return op_fail("a resource 0x%08x is already in this sound map",id);
    if(!ls0 || !ends_ls0(ls0)) return op_fail("'%s' is not a .LS0 name",ls0?ls0:"");
    if(strlen(ls0)>0x27) return op_fail("'%s' is longer than a record's file name",ls0);
    for(const char *c=ls0;*c;c++) if(*c=='\\'||*c=='/') return op_fail("the .LS0 is a file name beside the container, not a path");
    long fr; int rate; int16_t *pcm=voice_wav(wav,freq,&fr,&rate); if(!pcm) return 1;
    uint8_t *enc=NULL; size_t encn=0;
    int erc=codec8_encode_bank_voice(pcm,fr,1,rate,0,&enc,&encn); free(pcm);
    if(erc || !enc) return op_fail("the voice encoder failed on %s",wav);
    long ln=0; int own=0; uint8_t *ls=dp_file(p,ls0,&ln,&own);
    uint32_t at=A4((uint32_t)ln);
    uint8_t *nb=(uint8_t*)calloc((size_t)at+encn,1); if(ln>0) memcpy(nb,ls,(size_t)ln); memcpy(nb+at,enc,encn);
    if(own) free(ls);
    uint32_t decl=declared(enc,encn); free(enc);
    DmModel *m=dp_model(p);
    dp_step(p,"New dialogue line"); dp_touch(p,-1); B=&m->b[b];
    dp_set_file(p,ls0,nb,(long)(at+encn)); free(nb);
    DmRes *r=dm_new_res(m,B,-1); uint32_t uid=r->uid;
    op_unhex(T_EXT_RES,r->rec,DM_S2);
    wr32(r->rec,0,id); wr32(r->rec,0x18,(uint32_t)(int32_t)vol16);
    wr32(r->rec,0x0C,decl); wr32(r->rec,0x34,decl); wr32(r->rec,0x14,at); wr32(r->rec,0x30,(uint32_t)fr);
    /* every retail shared-voice record: byterate = freq*11/20 (19800 at 36000 Hz) */
    wr32(r->rec,0x40,(uint32_t)(rate*11/20)); wr32(r->rec,0x44,(uint32_t)rate);
    op_set_res_name(r,ls0);
    r->inl=0; r->node=0; memset(&r->body,0,sizeof r->body); r->padn=0;
    if(op_add_play_in(p,b,id,uid,NULL)){ dp_cancel(p); return 1; }
    dp_commit(p);
    if(out_res) *out_res=uid;
    dare_log(DARE_LOG_INFO,"voice: 0x%08x -> %s @%u (%u bytes, %ld frames)\n",id,ls0,at,decl,fr);
    return 0;
}

/* WAVs as dialogue lines of package pkgname (made when absent), as one step, names[i] NULL or "" meaning
 * Play_<file name>; a name that already plays here is skipped, then lipsync is bound where the .bin exists */
int op_import_voice(DareProj *p, int b, const char *pkgname, const char *const *wavs, const char *const *names, int n,
                    const char *ls0, long vol16, int *out_added, int *out_skipped){
    op_clear_error();
    if(out_added) *out_added=0;
    if(out_skipped) *out_skipped=0;
    DmBank *B; if(op_bank(p,b,&B)) return 1;
    if(!pkgname || !*pkgname) return op_fail("a voice package needs a name");
    if(n<1) return op_fail("no WAV to import");
    if(n>64) return op_fail("at most 64 lines at once");
    char nm[64][96];
    for(int i=0;i<n;i++){
        if(names && names[i] && *names[i]) snprintf(nm[i],sizeof nm[i],"%s",names[i]);
        else { const char *s=strrchr(wavs[i],'\\'), *s2=strrchr(wavs[i],'/'); if(s2>s) s=s2; s= s? s+1 : wavs[i];
               const char *dot=strrchr(s,'.'); snprintf(nm[i],sizeof nm[i],"Play_%.*s",(int)(dot? dot-s : (long)strlen(s)),s);
               for(char *c=nm[i]+5;*c;c++) if(!((*c>='a'&&*c<='z')||(*c>='A'&&*c<='Z')||(*c>='0'&&*c<='9')||*c=='_')) *c='_'; }
        for(const char *c=nm[i];*c;c++)
            if(!((*c>='a'&&*c<='z')||(*c>='A'&&*c<='Z')||(*c>='0'&&*c<='9')||*c=='_')) return op_fail("%s: a line's name takes letters, digits and _ only",nm[i]);
    }
    uint32_t pkg=0, id[64]={0}; const size_t L=strlen(pkgname);
    for(int i=0;i<dp_nsym(p) && !pkg;i++){ uint32_t sid; const char *s=dp_sym_at(p,i,&sid);
        if(sid && s && !strncasecmp(s,pkgname,L) && s[L]=='.') pkg=sid>>16; }
    if(!pkg){ if(op_new_package(p,pkgname,nm[0],&id[0])) return 1; pkg=id[0]>>16; }
    op_bank(p,b,&B);
    int skipped=0;
    for(int i=0;i<n;i++){
        if(id[i]) continue;
        char full[200]; snprintf(full,sizeof full,"%s.%s",pkgname,nm[i]);
        uint32_t have=0; int dup=0;
        for(int k=0;k<i && !dup;k++) dup= !strcasecmp(nm[k],nm[i]);
        for(int k=0;!dup && k<dp_nsym(p) && !have;k++){ uint32_t s; const char *x=dp_sym_at(p,k,&s); if(s && x && !strcasecmp(x,full)) have=s; }
        if(dup || (have && op_ev_by_id(B,have)>=0)){ id[i]=0xFFFFFFFFu; skipped++; continue; }
        if(have) id[i]=have;
        else if(op_ct_mint_event(p,pkg,B->name,nm[i],&id[i],NULL,0)) return 1;
        op_bank(p,b,&B);
    }
    /* each line is its own step in op_add_voice_line; the batch undoes as one */
    const int d0=dp_undo_depth(p); int added=0;
    for(int i=0;i<n;i++){
        if(id[i]==0xFFFFFFFFu) continue;
        if(op_add_voice_line(p,b,id[i],ls0,wavs[i],0,vol16,NULL)){
            char e[600]; snprintf(e,sizeof e,"%s: %s",nm[i],op_error());
            if(added>1) dp_merge(p,dp_undo_depth(p)-d0,"Import Dialogue");
            if(out_added) *out_added=added;
            return op_fail("%s",e);
        }
        added++;
    }
    if(added>1) dp_merge(p,dp_undo_depth(p)-d0,"Import Dialogue");
    if(out_added) *out_added=added;
    if(out_skipped) *out_skipped=skipped;
    /* retail binds a line to its lipsync whenever the .bin ships beside the game */
    if(added && dp_uax_dir(p)){ char uax[1400]; snprintf(uax,sizeof uax,"%s/%s.uax",dp_uax_dir(p),pkgname);
        DareLipScan ls; if(op_lipsync_scan(uax,NULL,&ls)) op_clear_error(); }
    return 0;
}

/* the line's audio replaced: its .LS0 is laid out again, every other record of this bank moving
 * with it; a .LS0 another bank of the container streams from is refused (its windows would shift) */
int op_set_voice_wav(DareProj *p, int b, uint32_t res, const char *wav, long freq){
    op_clear_error();
    DmBank *B; DmRes *r; if(op_res(p,b,res,&B,&r)) return 1;
    if(!is_voice(r)) return op_fail("0x%08x is not a streamed .LS0 dialogue line",rd32(r->rec,0));
    char file[48]; op_res_name(r,file,sizeof file);
    if(file_shared(p,b,file)) return op_fail("%s is streamed by another sound map too; its lines cannot be laid out again from here",file);
    long fq= freq>0? freq : (long)rd32(r->rec,0x44);
    long fr; int rate; int16_t *pcm=voice_wav(wav,fq,&fr,&rate); if(!pcm) return 1;
    long ln=0; int own=0; uint8_t *ls=dp_file(p,file,&ln,&own);
    if(!ls){ free(pcm); return op_fail("%s was not found beside the container or in the project",file); }
    /* every record of this file, in file order */
    int *ref=(int*)malloc(sizeof(int)*(size_t)(B->nrs+1)); int nref=0;
    for(int i=0;i<B->nrs;i++){ char f[48]; if(!op_is_external(&B->rs[i])) continue; op_res_name(&B->rs[i],f,sizeof f); if(!strcasecmp(f,file)) ref[nref++]=i; }
    for(int a=1;a<nref;a++){ int t=ref[a], j=a-1; while(j>=0 && rd32(B->rs[ref[j]].rec,0x14)>rd32(B->rs[t].rec,0x14)){ ref[j+1]=ref[j]; j--; } ref[j+1]=t; }
    const char *bad=NULL;
    for(int a=0;a<nref;a++){ const uint8_t *q=B->rs[ref[a]].rec;
        if((long)rd32(q,0x14)+(long)rd32(q,0x0C)>ln) bad="a line's window runs past the end of the file";
        if(a && rd32(q,0x14)<rd32(B->rs[ref[a-1]].rec,0x14)+rd32(B->rs[ref[a-1]].rec,0x0C)) bad="its lines overlap"; }
    if(bad){ free(pcm); free(ref); if(own) free(ls); return op_fail("%s cannot be laid out again: %s",file,bad); }
    uint32_t meta1c=0; { uint32_t o=rd32(r->rec,0x14); if((long)o+0x20<=ln) meta1c=rd32(ls,o+0x1C); }
    uint8_t *enc=NULL; size_t encn=0;
    int erc=codec8_encode_bank_voice(pcm,fr,1,rate,meta1c,&enc,&encn); free(pcm);
    if(erc || !enc){ free(ref); if(own) free(ls); return op_fail("the voice encoder failed on %s",wav); }
    uint32_t decl=declared(enc,encn);
    size_t cap=(size_t)ln+encn+16; uint8_t *ob=(uint8_t*)calloc(cap,1); size_t on=0;
    uint32_t *noff=(uint32_t*)malloc(sizeof(uint32_t)*(size_t)(nref+1));
    long head= nref? (long)rd32(B->rs[ref[0]].rec,0x14) : ln;
    memcpy(ob,ls,(size_t)head); on=(size_t)head;
    for(int a=0;a<nref;a++){ const uint8_t *q=B->rs[ref[a]].rec; uint32_t o=rd32(q,0x14), sz=rd32(q,0x0C);
        long span= a+1<nref? (long)rd32(B->rs[ref[a+1]].rec,0x14)-(long)o : (long)sz;
        noff[a]=(uint32_t)on;
        if(B->rs[ref[a]].uid!=res){ memcpy(ob+on,ls+o,(size_t)span); on+=(size_t)span; }
        else { memcpy(ob+on,enc,encn); on+=encn; if(a+1<nref) on=A4((uint32_t)on); } }
    if(nref){ const uint8_t *q=B->rs[ref[nref-1]].rec; long tail=(long)rd32(q,0x14)+(long)rd32(q,0x0C);
        if(tail<ln){ memcpy(ob+on,ls+tail,(size_t)(ln-tail)); on+=(size_t)(ln-tail); } }
    free(enc); if(own) free(ls);
    DmModel *m=dp_model(p);
    dp_step(p,"Replace dialogue line"); dp_touch(p,-1); B=&m->b[b];
    dp_set_file(p,file,ob,(long)on); free(ob);
    for(int a=0;a<nref;a++){ DmRes *x=&B->rs[ref[a]];
        if(x->uid==res){ geom(x,noff[a],decl,(uint32_t)fr); wr32(x->rec,0x44,(uint32_t)rate); }
        else geom(x,noff[a],rd32(x->rec,0x0C),rd32(x->rec,0x30)); }
    dp_commit(p);
    free(ref); free(noff);
    dare_log(DARE_LOG_INFO,"voice: %s laid out again with 0x%08x <- %s (%ld frames)\n",file,rd32(r->rec,0),wav,fr);
    return 0;
}

int op_voice_lines(DareProj *p, int b, uint32_t *res, uint32_t *ids, char (*stream)[64], uint32_t *frames, int cap){
    op_clear_error();
    DmBank *B; if(op_bank(p,b,&B)) return -1;
    int n=0;
    for(int i=0;i<B->nrs && n<cap;i++){ const DmRes *r=&B->rs[i]; if(!is_voice(r)) continue;
        if(res) res[n]=r->uid;
        if(ids) ids[n]=rd32(r->rec,0);
        if(stream) op_res_name(r,stream[n],64);
        if(frames) frames[n]=rd32(r->rec,0x30);
        n++; }
    return n;
}

/* binds each Play_<line> to \<Package>\<line>.bin where that .bin exists in lipsync_dir (NULL: the uax folder's
 * ..\Lipsynch\int); a line already bound or without a .bin is left alone, and the package saved only if changed */
int op_lipsync_scan(const char *uax_path, const char *lipsync_dir, DareLipScan *out){
    op_clear_error();
    DareLipScan st; memset(&st,0,sizeof st); if(out) *out=st;
    if(!uax_path || !*uax_path) return op_fail("no package");
    const char sep= strchr(uax_path,'\\')? '\\' : '/';
    char folder[1100], pkg[128];
    snprintf(folder,sizeof folder,"%s",uax_path);
    { char *s=strrchr(folder,'\\'), *s2=strrchr(folder,'/'); if(s2>s) s=s2;
      snprintf(pkg,sizeof pkg,"%s",s? s+1 : folder); if(s) *s=0; else snprintf(folder,sizeof folder,"."); }
    { char *d=strrchr(pkg,'.'); if(d) *d=0; }
    char dir[1300];
    if(lipsync_dir && *lipsync_dir) snprintf(dir,sizeof dir,"%s",lipsync_dir);
    else snprintf(dir,sizeof dir,"%s%c..%cLipsynch%cint",folder,sep,sep,sep);
    DareUaxPkg *u=dare_uaxpkg_open(uax_path);
    if(!u) return op_fail("%s",dare_uaxpkg_error());
    int changed=0;
    for(int i=0,n=dare_uaxpkg_count(u);i<n;i++){
        char nm[128], cls[32]; uint32_t id=0;
        if(dare_uaxpkg_get(u,i,nm,sizeof nm,&id,cls,sizeof cls) || strncasecmp(nm,"Play_",5) || !nm[5]) continue;
        char cur[300]; const int bound=dare_uaxpkg_get_lipsync(u,nm,cur,sizeof cur);
        if(bound<0) continue;
        st.lines++;
        char want[300], bin[1700];
        snprintf(want,sizeof want,"\\%s\\%s.bin",pkg,nm+5);
        snprintf(bin,sizeof bin,"%s%c%s%c%s.bin",dir,sep,pkg,sep,nm+5);
        FILE *f=fopen(bin,"rb");
        if(!f){ if(bound) st.stale++; else st.none++; continue; }
        fclose(f);
        if(bound && !strcasecmp(cur,want)){ st.kept++; continue; }
        if(dare_uaxpkg_set_lipsync(u,nm,want)){ op_fail("%s: %s",nm,dare_uaxpkg_error()); dare_uaxpkg_close(u); return 1; }
        st.bound++; changed=1;
    }
    if(changed && dare_uaxpkg_save(u,uax_path,st.bak,sizeof st.bak)){ op_fail("%s",dare_uaxpkg_error()); dare_uaxpkg_close(u); return 1; }
    dare_uaxpkg_close(u);
    if(st.bak[0]) dare_log(DARE_LOG_INFO,"uax: kept the previous package as %s\n",st.bak);
    dare_log(DARE_LOG_INFO,"lipsync: %s: %d line(s), %d bound now, %d already bound, %d without a .bin%s\n",
             pkg,st.lines,st.bound,st.kept,st.none+st.stale,st.stale? " (some keep a path to a .bin that is gone)" : "");
    if(out) *out=st;
    return 0;
}
