/* MAPS.SM0/LM0 verify and check, and the UAX event-name index. check reads the raw container, so it
 * judges what the game will load rather than what the model thinks it wrote. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "dare.h"
#include "model.h"
#ifdef _WIN32
  #include <windows.h>
#else
  #include <dirent.h>
#endif

#define S1_STRIDE 0x58
#define S2_STRIDE 0x80
#define DESC_STRIDE 48
#define MAGIC_SM 7

/* the engine's own resource type names */
static const char* mc_type(uint32_t et){
    switch(et){ case 1: return "Sample"; case 4: return "Sequence"; case 8: return "Switch"; case 10: return "Random";
                case 12: return "Theme"; case 13: return "MultiTrack"; case 14: return "MultiLayer"; case 15: return "Silence"; }
    return "resource";
}
/* a §2 record's own name field (+0x50): meaningful on a Sample only; other types keep stale
 * authoring-tool text */
static void mc_name(const uint8_t *r, char *out, int cap){
    char nm[41]; memcpy(nm,r+0x50,40); nm[40]=0; for(int c=0;c<40;c++) if((unsigned char)nm[c]<0x20){ nm[c]=0; break; }
    snprintf(out,(size_t)cap,"%s",nm);
}

static uint32_t rd32(const uint8_t *p, size_t o){ return p[o]|(p[o+1]<<8)|(p[o+2]<<16)|((uint32_t)p[o+3]<<24); }
static long     align4(long n){ return (n+3)&~3L; }

/* An inline record's §4 data region is its codec class (compressed 2/4 -> tag 1, PCM/.adp ->
 * tag 0), matched against the bank's own descriptor tags so the assignment survives reorders. */
static int s4_classtag(uint32_t codec){ return (codec==2u||codec==4u)?1:0; }
static int s4_region_of(uint32_t codec, const uint32_t *tag, int G){
    if(G<=1) return 0;
    int want=s4_classtag(codec);
    for(int g=0;g<G;g++) if(tag[g]==(uint32_t)want) return g;
    return 0;
}

static uint8_t* load_file(const char *path, long *sz){
    FILE*f=fopen(path,"rb"); if(!f){ *sz=0; return NULL; }
    fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
    uint8_t*b=(uint8_t*)malloc(n>0?n:1);
    if(fread(b,1,n,f)!=(size_t)n){ fclose(f); free(b); *sz=0; return NULL; }
    fclose(f); *sz=n; return b;
}


/* UAX index: event Id -> "Stem.EventName" (annotation; also how Stop_/StopGo_ events are told apart) */
typedef struct { uint32_t id; char name[96]; } UaxEnt;
/* package (Id>>16) -> the .uax stem whose events carry it; the retail set has no collisions, but
 * every custom map's *_Ambiance.uax claims package 200, so a package can hold several stems */
typedef struct { uint32_t pkg; char stem[64]; } UaxPkg;
typedef struct DareUax { UaxEnt *e; int n, cap; UaxPkg *pk; int pn, pcap; } UaxIdx;
/* Special.uax exports one surface switch id under two level codes, so only an exact (id, name)
 * repeat is dropped; uax_get answers with the first */
static void uax_add(UaxIdx *x, uint32_t id, const char *nm){
    for(int i=0;i<x->n;i++) if(x->e[i].id==id && !strcmp(x->e[i].name,nm)) return;
    if(x->n>=x->cap){ x->cap = x->cap? x->cap*2:256; x->e=(UaxEnt*)realloc(x->e,(size_t)x->cap*sizeof(UaxEnt)); }
    x->e[x->n].id=id; snprintf(x->e[x->n].name,sizeof(x->e[x->n].name),"%s",nm); x->n++;
}
static void uax_pkg_add(UaxIdx *x, uint32_t pkg, const char *stem){
    for(int i=0;i<x->pn;i++) if(x->pk[i].pkg==pkg && !strcmp(x->pk[i].stem,stem)) return;
    if(x->pn>=x->pcap){ x->pcap = x->pcap? x->pcap*2:64; x->pk=(UaxPkg*)realloc(x->pk,(size_t)x->pcap*sizeof(UaxPkg)); }
    x->pk[x->pn].pkg=pkg; snprintf(x->pk[x->pn].stem,sizeof(x->pk[x->pn].stem),"%s",stem); x->pn++;
}
static const char* uax_get(const UaxIdx *x, uint32_t id){
    for(int i=0;i<x->n;i++) if(x->e[i].id==id) return x->e[i].name; return NULL;
}
/* UE2 compact-index decode */
static int uax_ci(const uint8_t *d, long sz, long o, long *adv){
    if(o<0 || o>=sz){ *adv=1; return 0; }
    uint8_t b=d[o]; int neg=b&0x80; int val=b&0x3f, sh=6, n=1, more=b&0x40;
    while(more && n<5 && o+n<sz){ b=d[o+n]; val|=(b&0x7f)<<sh; sh+=7; more=b&0x80; n++; }
    *adv=n; return neg?-val:val;
}
/* one package's bytes; d is the caller's */
static void uax_load_mem(UaxIdx *x, const uint8_t *d, long sz, const char *stem){
    if(sz<0x40 || rd32(d,0)!=0x9E2A83C1) return;
    /* SCCT packages (ver 100 lic 122) insert a dword at +0x0C and leave the NUL out of each
     * name's length; both dialects start with the name "None" */
    int hb=0x0c, nulterm=0;
    for(int t=0;t<2;t++){
        int b=t?0x10:0x0c;
        uint32_t nc=rd32(d,b), no=rd32(d,b+4);
        if(!nc || (long)no+8>sz) continue;
        long k; int ln=uax_ci(d,sz,no,&k);
        if(ln>=4 && no+k+5<=(uint32_t)sz && !memcmp(d+no+k,"None",4) && d[no+k+4]==0){
            hb=b; nulterm=(ln==4); break;
        }
    }
    uint32_t nameCount=rd32(d,hb), nameOff=rd32(d,hb+4);
    uint32_t expCount=rd32(d,hb+8), expOff=rd32(d,hb+12);
    if(nameCount>(uint32_t)sz || nameOff>(uint32_t)sz || expCount>(uint32_t)sz || expOff>(uint32_t)sz) return;
    char (*names)[64]=(char(*)[64])calloc((size_t)(nameCount?nameCount:1),64);
    if(!names) return;
    long o=nameOff;
    for(uint32_t i=0;i<nameCount;i++){ long k; int ln=uax_ci(d,sz,o,&k); o+=k;
        if(ln<0 || o+ln+nulterm+4>sz) break;
        int c=ln<63?ln:63; memcpy(names[i],d+o,c); names[i][c]=0;
        for(int j=0;j<c;j++) if((unsigned char)names[i][j]==0){ names[i][j]=0; break; }
        o+=ln+nulterm+4; }
    o=expOff;
    for(uint32_t i=0;i<expCount;i++){
        long k; uax_ci(d,sz,o,&k); o+=k; uax_ci(d,sz,o,&k); o+=k; o+=4;
        int nm=uax_ci(d,sz,o,&k); o+=k; o+=4; if(o>sz) break;
        int snum=uax_ci(d,sz,o,&k); o+=k;
        /* UE2 serializes SerialOffset only when SerialSize>0 (Xbox-beta .uax carry such exports) */
        int of=0; if(snum>0){ of=uax_ci(d,sz,o,&k); o+=k; }
        if(snum>=5 && of>0 && of+5<=sz){
            uint32_t ev=rd32(d,of+1);           /* payload: [00=None][u32 Id] */
            char full[96]; snprintf(full,sizeof(full),"%s.%s",stem,(nm>=0&&(uint32_t)nm<nameCount)?names[nm]:"?");
            uax_add(x,ev,full);
            if(ev) uax_pkg_add(x,ev>>16,stem);   /* an UnrealEd stub (id 0) is not in Special's band */
        }
    }
    free(names);
}
static void uax_load_one(UaxIdx *x, const char *path, const char *stem){
    long sz; uint8_t *d=load_file(path,&sz); if(!d) return;
    uax_load_mem(x,d,sz,stem); free(d);
}
/* every .uax inside a .umd, named by its file stem as a loose one would be */
static void uax_load_umd(UaxIdx *x, const char *path){
    DareUmd *u=dare_umd_open(path); if(!u) return;
    for(int i=0;i<dare_umd_count(u);i++){
        const char *nm=dare_umd_name(u,i,NULL); size_t L=strlen(nm);
        if(L<5 || strcasecmp(nm+L-4,".uax")) continue;
        const char *b=nm+L; while(b>nm && b[-1]!='\\' && b[-1]!='/') b--;
        char stem[256]; snprintf(stem,sizeof stem,"%.*s",(int)(strlen(b)-4),b);
        long n; uint8_t *d=dare_umd_read(u,i,&n); if(!d) continue;
        uax_load_mem(x,d,n,stem); free(d);
    }
    dare_umd_close(u);
    /* packages reDARE wrote (a new event's export) wait loose beside the archive until the user
     * puts them into it: their names count as well */
    char ov[1100]; dare_umd_overlay_dir(path,ov,sizeof ov);
#ifdef _WIN32
    char pat[1200]; snprintf(pat,sizeof pat,"%s\\*.uax",ov);
    WIN32_FIND_DATAA fd; HANDLE h=FindFirstFileA(pat,&fd);
    if(h!=INVALID_HANDLE_VALUE){ do{
        char pp[1300],stem[256]; snprintf(pp,sizeof pp,"%s\\%s",ov,fd.cFileName);
        snprintf(stem,sizeof stem,"%s",fd.cFileName); char *dt=strrchr(stem,'.'); if(dt) *dt=0;
        uax_load_one(x,pp,stem);
    }while(FindNextFileA(h,&fd)); FindClose(h); }
#else
    DIR *dp=opendir(ov);
    if(dp){ struct dirent *de; while((de=readdir(dp))){ const char *e=strrchr(de->d_name,'.'); if(!e || strcasecmp(e,".uax")) continue;
        char pp[1300],stem[256]; snprintf(pp,sizeof pp,"%s/%s",ov,de->d_name);
        snprintf(stem,sizeof stem,"%s",de->d_name); char *dt=strrchr(stem,'.'); if(dt) *dt=0;
        uax_load_one(x,pp,stem); } closedir(dp); }
#endif
}
/* the folder beside a .umd where reDARE writes the packages it changed: "dynamic-pc_uax" next to
 * "dynamic-pc.umd". reDARE never writes the archive itself. */
void dare_umd_overlay_dir(const char *umd, char *out, size_t cap){
    size_t L=strlen(umd);
    if(L>4 && !strcasecmp(umd+L-4,".umd")) snprintf(out,cap,"%.*s_uax",(int)(L-4),umd);
    else snprintf(out,cap,"%s_uax",umd);
}
static void uax_build(UaxIdx *x, const char *dir){
    x->e=NULL; x->n=0; x->cap=0; x->pk=NULL; x->pn=0; x->pcap=0;
    if(!dir) return;
    { size_t L=strlen(dir); if(L>4 && !strcasecmp(dir+L-4,".umd")){ uax_load_umd(x,dir); return; } }
#ifdef _WIN32
    char pat[1024]; snprintf(pat,sizeof(pat),"%s\\*.uax",dir);
    WIN32_FIND_DATAA fd; HANDLE h=FindFirstFileA(pat,&fd);
    if(h!=INVALID_HANDLE_VALUE){ do{
        char path[1100],stem[256]; snprintf(path,sizeof(path),"%s\\%s",dir,fd.cFileName);
        snprintf(stem,sizeof(stem),"%s",fd.cFileName); char*d=strrchr(stem,'.'); if(d)*d=0;
        uax_load_one(x,path,stem);
    }while(FindNextFileA(h,&fd)); FindClose(h); }
    snprintf(pat,sizeof(pat),"%s\\*.umd",dir);
    h=FindFirstFileA(pat,&fd);
    if(h!=INVALID_HANDLE_VALUE){ do{
        char path[1100]; snprintf(path,sizeof(path),"%s\\%s",dir,fd.cFileName); uax_load_umd(x,path);
    }while(FindNextFileA(h,&fd)); FindClose(h); }
#else
    DIR*dp=opendir(dir); if(!dp) return; struct dirent*de;
    while((de=readdir(dp))){
        const char*e=strrchr(de->d_name,'.'); if(!e) continue;
        if(!strcasecmp(e,".umd")){ char path[1100]; snprintf(path,sizeof(path),"%s/%s",dir,de->d_name); uax_load_umd(x,path); continue; }
        if(strcasecmp(e,".uax")) continue;
        char path[1100],stem[256]; snprintf(path,sizeof(path),"%s/%s",dir,de->d_name);
        snprintf(stem,sizeof(stem),"%s",de->d_name); char*d=strrchr(stem,'.'); if(d)*d=0;
        uax_load_one(x,path,stem);
    }
    closedir(dp);
#endif
}

/* UnrealEd's own saves: the autosaves Auto0..Auto9 and the play-in-editor Autoplay */
static int map_is_temp(const char *stem){
    if(!strcasecmp(stem,"Autoplay")) return 1;
    return !strncasecmp(stem,"Auto",4) && stem[4]>='0' && stem[4]<='9' && !stem[5];
}
/* maps: the stem, minus the temporaries; otherwise the file name as it is */
static int list_add(char (*out)[64], int n, int cap, const char *file, const char *ext, int maps){
    char nm[256]; snprintf(nm,sizeof(nm),"%s",file);
    char*d=strrchr(nm,'.'); if(!d || strcasecmp(d,ext)) return n;
    if(maps){ *d=0; if(map_is_temp(nm)) return n; }
    if(strlen(nm)>=64 || n>=cap) return n;
    int at=n; while(at>0 && strcasecmp(out[at-1],nm)>0){ memcpy(out[at],out[at-1],64); at--; }
    snprintf(out[at],64,"%s",nm);
    return n+1;
}
static int list_dir(const char *dir, const char *ext, int maps, char (*out)[64], int cap){
    int n=0;
    if(!dir || !ext || !out || cap<=0) return 0;
#ifdef _WIN32
    char pat[1024]; snprintf(pat,sizeof(pat),"%s\\*%s",dir,ext);
    WIN32_FIND_DATAA fd; HANDLE h=FindFirstFileA(pat,&fd);
    if(h!=INVALID_HANDLE_VALUE){ do{ n=list_add(out,n,cap,fd.cFileName,ext,maps); }while(FindNextFileA(h,&fd)); FindClose(h); }
#else
    DIR*dp=opendir(dir); if(!dp) return 0; struct dirent*de;
    while((de=readdir(dp))) n=list_add(out,n,cap,de->d_name,ext,maps);
    closedir(dp);
#endif
    return n;
}
int dare_map_list(const char *maps_dir, char (*out)[64], int cap){ return list_dir(maps_dir,".scl",1,out,cap); }
int dare_dir_files(const char *dir, const char *ext, char (*out)[64], int cap){ return list_dir(dir,ext,0,out,cap); }


DareUax* dare_uax_open(const char *dir){
    UaxIdx *x=(UaxIdx*)calloc(1,sizeof(UaxIdx)); if(!x) return NULL;
    uax_build(x,dir); return x;
}
const char* dare_uax_name(const DareUax *x, uint32_t event_id){ return x? uax_get(x,event_id):NULL; }
/* a package shared by several stems (the custom-map band) goes to the stem that shares the most
 * leading characters with hint, which is the bank name: 1_1_2Tbilisi picks 1_1_2Ambiance */
const char* dare_uax_package(const DareUax *x, uint32_t pkg, const char *hint){
    const char *best=NULL; int bl=-1;
    if(x) for(int i=0;i<x->pn;i++){
        if(x->pk[i].pkg!=pkg) continue;
        int L=0; if(hint) while(hint[L] && x->pk[i].stem[L] && (hint[L]|32)==(x->pk[i].stem[L]|32)) L++;
        if(L>bl){ bl=L; best=x->pk[i].stem; }
    }
    return best;
}
int dare_uax_count(const DareUax *x){ return x? x->n : 0; }
const char* dare_uax_at(const DareUax *x, int i, uint32_t *id){
    if(!x||i<0||i>=x->n) return NULL;
    if(id) *id=x->e[i].id;
    return x->e[i].name;
}
void dare_uax_close(DareUax *x){ if(x){ free(x->e); free(x->pk); free(x); } }

/* Per-bank container geometry: the record strides measured from the section offsets rather than
 * assumed, so a bank of another dialect is told apart before any rule reads it */
typedef struct {
    long s1_disk, s2_disk;
} MapsGeom;

static MapsGeom maps_geom(uint32_t grpOff,uint32_t grpCnt,uint32_t resOff,uint32_t resCnt,uint32_t s3Off){
    MapsGeom g;
    g.s1_disk = grpCnt ? ((long)resOff-(long)grpOff)/(long)grpCnt : (long)S1_STRIDE;
    g.s2_disk = resCnt ? ((long)s3Off -(long)resOff)/(long)resCnt : (long)S2_STRIDE;
    return g;
}

/* Every word the engine resolves through its bank tables: event refs by event type, node members
 * at the engine's own count field and stride, and the §4 pairs its SubMap loader walks */
typedef struct { uint8_t *p; uint8_t ev, site; uint32_t owner; } RefWord;
enum { RW_EVENT, RW_NODE, RW_S4 };
static long ref_words(uint8_t *s1, long ne, uint8_t *s2, long nr, uint8_t *s3, long s3n,
                      uint8_t *s4, long s4n, RefWord **out, long *oob){
    long cap=256, n=0; RefWord *w=(RefWord*)malloc((size_t)cap*sizeof(RefWord));
    *oob=0;
    #define RW_ADD(ptr,isev,st,own) do{ if(n>=cap){ cap*=2; w=(RefWord*)realloc(w,(size_t)cap*sizeof(RefWord)); } \
        w[n].p=(ptr); w[n].ev=(uint8_t)(isev); w[n].site=(uint8_t)(st); w[n].owner=(uint32_t)(own); n++; }while(0)
    for(long e=0;e<ne;e++){ uint8_t *r=s1+e*S1_STRIDE; uint32_t t=rd32(r,4);
        if(t==1||t==5||t==6||t==7||t==9) RW_ADD(r+8,0,RW_EVENT,e);
        else if(t==2) RW_ADD(r+8,1,RW_EVENT,e);
        else if(t==4){ RW_ADD(r+8,1,RW_EVENT,e); RW_ADD(r+12,1,RW_EVENT,e); } }
    for(long i=0;i<nr;i++){ uint8_t *r=s2+i*S2_STRIDE; uint32_t cf, st;
        switch(rd32(r,4)){ case 4: cf=0x2C; st=4; break;  case 8: cf=0x1C; st=8; break;
                           case 10: cf=0x1C; st=12; break; case 12: cf=0x2C; st=52; break;
                           case 14: cf=0x1C; st=28; break; default: continue; }
        unsigned long long so=rd32(r,0x10); uint32_t mc=rd32(r,cf);
        for(uint32_t k=0;k<mc;k++){ unsigned long long o=so+(unsigned long long)k*st;
            if(o+4>(unsigned long long)s3n){ (*oob)++; break; }
            RW_ADD(s3+o,0,RW_NODE,i); }
        if(st==52 && rd32(r,0x30)!=0xFFFFFFFFu){ unsigned long long o=so+rd32(r,0x30);
            if(o+4>(unsigned long long)s3n) (*oob)++; else RW_ADD(s3+o,0,RW_NODE,i); } }
    if(s4n>=20){ uint32_t np=rd32(s4,8);
        for(uint32_t k=0;k<np && 20+(long)k*8+4<=s4n;k++) RW_ADD(s4+20+(size_t)k*8,0,RW_S4,k); }
    #undef RW_ADD
    *out=w; return n;
}

/* verify: a container that does not round-trip through the model byte for byte is one no project
 * should be made from */
int dare_maps_verify(const char *maps_path, const char *uax_dir){
    (void)uax_dir;
    long an=0; uint8_t *a=load_file(maps_path,&an);
    if(!a){ dare_log(DARE_LOG_ERR,"verify: cannot read %s\n",maps_path); return 1; }
    DmModel *m=dm_load(maps_path);
    if(!m || m->err[0]){ dare_log(DARE_LOG_ERR,"verify: %s\n",m? m->err : "cannot load"); free(a); dm_free(m); return 1; }
    uint8_t *b=NULL; uint32_t bn=0; int rc=1;
    if(dm_write(m,&b,&bn)) dare_log(DARE_LOG_ERR,"verify: %s\n",m->err);
    else if((long)bn==an && !memcmp(a,b,(size_t)an)){ dare_log(DARE_LOG_INFO,"RESULT: BYTE-EXACT round-trip (%d bank(s))\n",m->nb); rc=0; }
    else { long diffs=0,first=-1, mn= an<(long)bn? an : (long)bn;
        for(long i=0;i<mn;i++) if(a[i]!=b[i]){ if(first<0) first=i; diffs++; }
        if(first<0) first=mn;
        dare_log(DARE_LOG_INFO,"RESULT: differ -- %ld byte diffs (+%ld len), first at 0x%lx\n",diffs,an>(long)bn? an-(long)bn : (long)bn-an,first); }
    free(a); free(b); dm_free(m);
    return rc;
}

/* check: engine-semantic invariants, each predicting a load/play symptom */
static int id_dup2(const uint8_t *base, uint32_t cnt, long stride, int *outj, uint32_t *outval){
    if(outj)*outj=-1; if(outval)*outval=0;
    for(uint32_t i=0;i<cnt;i++){ uint32_t a=rd32(base+(size_t)i*stride,0);
        for(uint32_t j=i+1;j<cnt;j++) if(rd32(base+(size_t)j*stride,0)==a){
            if(outj)*outj=(int)j; if(outval)*outval=a; return (int)i; } }
    return -1;
}

static int container_has_event(const uint8_t *d, uint32_t descOff, uint32_t count, uint32_t id){
    for(uint32_t m=0;m<count;m++){
        const uint8_t *blk=d+rd32(d,descOff+(size_t)m*DESC_STRIDE+0x08);
        uint32_t go=rd32(blk,0x04), gc=rd32(blk,0x08);
        for(uint32_t g=0;g<gc;g++) if(rd32(blk+go,(size_t)g*S1_STRIDE)==id) return 1;
    }
    return 0;
}

static long g_check_warnings=0;
long dare_maps_check_warnings(void){ return g_check_warnings; }
int dare_maps_check(const char *maps_path, const char *uax_dir){
    long n; uint8_t *d=load_file(maps_path,&n);
    if(!d){ dare_log(DARE_LOG_ERR,"cannot open %s\n",maps_path); return 1; }
    if(n>=12 && (rd32(d,0)==0x00120012u || rd32(d,0)==0x00160002u)){ long w=0; int rc=dare_maps_check_ct(d,n,maps_path,uax_dir,&w); free(d); g_check_warnings=w; return rc; }
    if(n<12 || rd32(d,0)!=MAGIC_SM){ dare_log(DARE_LOG_ERR,"%s: not a MAPS container (magic is neither 7 nor Chaos Theory's 0x00120012)\n",maps_path); free(d); return 1; }
    uint32_t descOff=rd32(d,4), count=rd32(d,8);
    const char *cext=strrchr(maps_path,'.'); int lm0c=cext && !strcasecmp(cext,".lm0");
    long failures=0, warnings=0, banks_ok=0;
    dare_log(DARE_LOG_INFO,"CHECK %s  (%u banks)\n", maps_path, count);
    UaxIdx ux={0}; if(uax_dir) uax_build(&ux,uax_dir);   /* every bank's V9 and V12 read the same folder */

    for(uint32_t m=0;m<count;m++){
        size_t doo=descOff+(size_t)m*DESC_STRIDE;
        uint32_t dtype=rd32(d,doo+0x00), base=rd32(d,doo+0x08), manif=rd32(d,doo+0x0C);
        char name[0x21]; int k=0; for(;k<0x20;k++){ char c=(char)d[doo+0x10+k]; if(!c)break; name[k]=c; } name[k]=0;
        uint32_t next_base=(m+1<count)? rd32(d,descOff+(size_t)(m+1)*DESC_STRIDE+0x08) : (uint32_t)n;
        const uint8_t *blk=d+base;
        uint32_t grpCnt=rd32(blk,0x08), resOff=rd32(blk,0x0C), resCnt=rd32(blk,0x10);
        uint32_t grpOff=rd32(blk,0x04), s4Off=rd32(blk,0x14);
        const uint8_t *s1=blk+grpOff, *s2=blk+resOff, *s4=blk+s4Off;
        long s4Len=(long)manif-(long)s4Off;
        /* every rule walks §1/§2 at the PC strides; a PS2 .SM1 has the same magic 7 but a 0x70 §2 record,
         * so it is turned away here */
        {   MapsGeom Gc = maps_geom(grpOff,grpCnt,resOff,resCnt,rd32(blk,0x1C));
            if(Gc.s2_disk!=S2_STRIDE){
                dare_log(DARE_LOG_ERR,"%s: bank %s has a %ld-byte §2 record, not the PC %d --\n"
                         "  check reads the SC1 PC layout; check an Xbox bank's PC export, and browse or extract a PS2 .SM1\n",
                         maps_path,name,Gc.s2_disk,(int)S2_STRIDE);
                free(d); free(ux.e); free(ux.pk); return 1;
            }
        }
        int bank_fail=0;
        #define FAIL(code,fmt,...) do{ dare_log(DARE_LOG_INFO,"  [FAIL %-3s] %-14s " fmt "\n", code, name, ##__VA_ARGS__); failures++; bank_fail=1; }while(0)
        #define WARN(code,fmt,...) do{ dare_log(DARE_LOG_INFO,"  [warn %-3s] %-14s " fmt "\n", code, name, ##__VA_ARGS__); warnings++; }while(0)

        if(base+manif > next_base) FAIL("V7","manifest overruns next bank (base+manif=%u > next=%u)",base+manif,next_base);

        { int ej=-1; uint32_t ev=0; int de=id_dup2(s1,grpCnt,S1_STRIDE,&ej,&ev);
          if(de>=0) FAIL("V6","duplicate event Id 0x%08x (pkg 0x%04x) at indices %d and %d",ev,ev>>16,de,ej); }
        { int rj=-1; uint32_t rv=0; int dr=id_dup2(s2,resCnt,S2_STRIDE,&rj,&rv);
          if(dr>=0) FAIL("V6","duplicate resource Id 0x%08x at indices %d and %d",rv,dr,rj); }

        uint32_t s4count=(s4Len>=12)? rd32(s4,0x08):0;
        long pairs_end=20+(long)s4count*8, gap=(s4Len-16)-pairs_end;
        int has_trailer=(s4Len>=20+16) && (pairs_end+16<=s4Len) && (gap>=0) && (gap%16==0);
        int G = has_trailer ? (int)(gap/16)+1 : 0;
        if(has_trailer && G>=1 && G<=8){
            uint32_t prev_idx=0; unsigned long long cum[8]={0}; int v3=1;
            uint32_t s4tag[8]={0}; for(int g=0;g<G && g<8;g++) s4tag[g]=rd32(s4,pairs_end+(size_t)g*16);
            for(uint32_t i=0;i<s4count;i++){
                uint32_t raw=rd32(s4,20+(size_t)i*8), off=rd32(s4,20+(size_t)i*8+4);
                uint32_t idx=raw & 0x3FFFFFFFu;
                if(idx>=resCnt){ FAIL("V3","§4 pair %u index %u outside resource table (resCnt=%u)",i,idx,resCnt); v3=0; break; }
                if(i>0 && idx<=prev_idx){ FAIL("V3","§4 pair %u index %u not ascending (prev %u)",i,idx,prev_idx); v3=0; break; }
                int g=s4_region_of(rd32(s2+(size_t)idx*S2_STRIDE,0x4C),s4tag,G);
                if((unsigned long long)off!=cum[g]){ FAIL("V3","§4 pair %u (idx %u) offset %u != region %d running offset %llu",i,idx,off,g,cum[g]); v3=0; break; }
                uint32_t sz=rd32(s2+(size_t)idx*S2_STRIDE,0x0C);
                cum[g]+=align4((long)sz); prev_idx=idx;
            }
            if(v3){
                unsigned long long dbase=(unsigned long long)base+manif;
                for(int g=0;g<G;g++){
                    size_t dp=(size_t)pairs_end+(size_t)g*16;
                    uint32_t dsz=rd32(s4,dp+4), dsz2=rd32(s4,dp+8), db=rd32(s4,dp+12);
                    if(dsz!=cum[g] || dsz2!=cum[g]) FAIL("V1","§4 region %d dataSize %u/%u != align4 sum %llu",g,dsz,dsz2,cum[g]);
                    if(db!=(uint32_t)dbase)         FAIL("V1","§4 region %d dataBase %u != expected %u (onset-static risk)",g,db,(uint32_t)dbase);
                    dbase += cum[g];
                }
            }
            (void)v3;
        }

        {
            uint32_t s3Off=rd32(blk,0x1C), s3Size=rd32(blk,0x20); const uint8_t*s3=blk+s3Off;
            for(uint32_t g=0; g<grpCnt; g++){
                const uint8_t*e=s1+(size_t)g*S1_STRIDE;
                uint32_t ecnt=rd32(e,0x04), ref=rd32(e,0x08)&0x3FFFFFFFu;
                if(ecnt==2){                     /* stop: ref is a §1 index */
                    if(ref>=grpCnt)              FAIL("V8","stop/control event %u ref %u outside events (grpCnt=%u)",g,ref,grpCnt);
                }
                else if(ecnt==10){               /* opcode-10 volume event: no ref */
                    if(ref)                      FAIL("V8","volume event %u has non-zero ref %u (expected 0)",g,ref);
                }
                else if(ref>=resCnt)             FAIL("V8","event %u ref %u outside resources (resCnt=%u)",g,ref,resCnt);
                else if(ecnt && ref+ecnt>resCnt) FAIL("V8","event %u range [%u,%u) exceeds resCnt=%u",g,ref,ref+ecnt,resCnt);
            }
            uint32_t *no=(uint32_t*)malloc((size_t)(resCnt?resCnt:1)*sizeof(uint32_t)); int nno=0;
            for(uint32_t i=0;i<resCnt;i++){ uint32_t et=rd32(s2+(size_t)i*S2_STRIDE,0x04), so=rd32(s2+(size_t)i*S2_STRIDE,0x10);
                if((et==4||et==8||et==10||et==12||et==13||et==14)&&so<s3Size) no[nno++]=so; }
            for(int a=1;a<nno;a++){ uint32_t t=no[a]; int b=a-1; while(b>=0&&no[b]>t){no[b+1]=no[b];b--;} no[b+1]=t; }
            /* et 4 too: a SEQUENCE step is a §2 index like a RANDOM member, so an unrebased import fails here */
            for(uint32_t i=0;i<resCnt && nno;i++){
                uint32_t et=rd32(s2+(size_t)i*S2_STRIDE,0x04), so=rd32(s2+(size_t)i*S2_STRIDE,0x10);
                if(!(et==4||et==8||et==10||et==12)||so>=s3Size) continue;
                int stride=et==4?4:et==8?8:et==10?12:52; uint32_t end=s3Size;
                for(int q=0;q<nno;q++) if(no[q]==so){ end=(q+1<nno)?no[q+1]:s3Size; break; }
                for(uint32_t off=so; off+(uint32_t)stride<=end; off+=(uint32_t)stride){
                    uint32_t mi=rd32(s3,off)&0x3FFFFFFFu;
                    if(mi>=resCnt){ FAIL("V8","resource %u (%s): element at +%u points at resource %u, past the bank's %u",i,mc_type(et),off-so,mi,resCnt); break; }
                }
            }
            /* V11 (warnings): stock banks reach every record from some event, so an unreached record is an
             * orphaned import, and a pool whose members all name one record is a collapsed import */
            if(nno || resCnt){
                uint8_t *reach=(uint8_t*)calloc((size_t)(resCnt?resCnt:1),1);
                uint32_t *stk=(uint32_t*)malloc((size_t)(resCnt?resCnt:1)*sizeof(uint32_t));
                for(uint32_t g=0; g<grpCnt; g++){
                    const uint8_t*e=s1+(size_t)g*S1_STRIDE;
                    uint32_t ecnt=rd32(e,0x04), ref=rd32(e,0x08)&0x3FFFFFFFu;
                    if(ecnt==2||ecnt==10||ecnt==4||ref>=resCnt) continue;
                    uint32_t n=ecnt?ecnt:1; if(ref+n>resCnt) n=resCnt-ref;
                    int sp=0; for(uint32_t k=0;k<n;k++) stk[sp++]=ref+k;
                    while(sp){
                        uint32_t i=stk[--sp]; if(i>=resCnt||reach[i]) continue; reach[i]=1;
                        uint32_t et=rd32(s2+(size_t)i*S2_STRIDE,0x04), so=rd32(s2+(size_t)i*S2_STRIDE,0x10);
                        if(!(et==4||et==8||et==10||et==12||et==14)||so>=s3Size) continue;
                        uint32_t end=s3Size; for(int q=0;q<nno;q++) if(no[q]==so){ end=(q+1<nno)?no[q+1]:s3Size; break; }
                        if(et==8||et==10||et==12){ int stride=et==8?8:et==10?12:52;
                            for(uint32_t off=so; off+(uint32_t)stride<=end; off+=(uint32_t)stride){ uint32_t mi=rd32(s3,off)&0x3FFFFFFFu; if(mi<resCnt&&!reach[mi]&&sp<(int)resCnt) stk[sp++]=mi; } }
                        else { /* SEQUENCE: every word is a member index; ROUTER: word 0 is the one
                                  record it routes to, the rest is its DSP table (tree.c) */
                               if(et==14) end=so+4;
                               for(uint32_t off=so; off+4<=end; off+=4){ uint32_t mi=rd32(s3,off)&0x3FFFFFFFu;
                                   if(mi<resCnt&&!reach[mi]&&sp<(int)resCnt) stk[sp++]=mi; } }
                    }
                }
                /* a Sample is named by its file, other types by what their elements play (their own name field is
                 * stale) */
                for(uint32_t i=0;i<resCnt;i++){
                    if(reach[i]) continue;
                    const uint8_t *r=s2+(size_t)i*S2_STRIDE;
                    uint32_t et=rd32(r,0x04), so=rd32(r,0x10); if(et==13) continue;   /* a MultiTrack is fired through themes / cues */
                    char what[400];
                    if(et==1){ char nm[48]; mc_name(r,nm,sizeof nm); snprintf(what,sizeof what,"Sample %s",nm[0]?nm:"(unnamed)"); }
                    else if((et==4||et==8||et==10||et==12)&&so<s3Size){
                        int stride=et==4?4:et==8?8:et==10?12:52; uint32_t end=s3Size;
                        for(int q=0;q<nno;q++) if(no[q]==so){ end=(q+1<nno)?no[q+1]:s3Size; break; }
                        int L=snprintf(what,sizeof what,"%s of",mc_type(et)), k=0;
                        for(uint32_t off=so; off+(uint32_t)stride<=end && L<(int)sizeof what-60; off+=(uint32_t)stride, k++){
                            uint32_t mi=rd32(s3,off)&0x3FFFFFFFu; char el[64];
                            if(mi<resCnt && rd32(s2+(size_t)mi*S2_STRIDE,0x04)==1) mc_name(s2+(size_t)mi*S2_STRIDE,el,sizeof el);
                            else snprintf(el,sizeof el,"%s %u",mi<resCnt? mc_type(rd32(s2+(size_t)mi*S2_STRIDE,0x04)) : "resource",mi);
                            if(k==4){ L+=snprintf(what+L,sizeof what-(size_t)L," ..."); break; }
                            if(et==10) L+=snprintf(what+L,sizeof what-(size_t)L,"%s %s %.0f%%",k?",":"",el,(double)(int32_t)rd32(s3,off+4)*100.0/65536.0);
                            else       L+=snprintf(what+L,sizeof what-(size_t)L,"%s %s",k?",":"",el);
                        }
                    }
                    else snprintf(what,sizeof what,"%s",mc_type(et));
                    WARN("V11","resource %u (0x%08x) %s -- reached by no event",i,rd32(r,0),what);
                }
                for(uint32_t i=0;i<resCnt && nno;i++){
                    uint32_t et=rd32(s2+(size_t)i*S2_STRIDE,0x04), so=rd32(s2+(size_t)i*S2_STRIDE,0x10);
                    if(!(et==8||et==10||et==12)||so>=s3Size) continue;
                    int stride=et==8?8:et==10?12:52; uint32_t end=s3Size;
                    for(int q=0;q<nno;q++) if(no[q]==so){ end=(q+1<nno)?no[q+1]:s3Size; break; }
                    uint32_t first=0xFFFFFFFFu; int n=0, same=1;
                    for(uint32_t off=so; off+(uint32_t)stride<=end; off+=(uint32_t)stride){ uint32_t mi=rd32(s3,off)&0x3FFFFFFFu; if(first==0xFFFFFFFFu) first=mi; else if(mi!=first) same=0; n++; }
                    if(n>=2 && same) WARN("V11","resource %u (0x%08x) %s: all %d elements point at resource %u (a collapsed import)",i,rd32(s2+(size_t)i*S2_STRIDE,0),mc_type(et),n,first);
                }
                free(reach); free(stk);
            }
            free(no);
        }
        /* V10: each resolved word names this container's table and an existing target */
        {   const uint8_t *fixblk=NULL;
            for(uint32_t m2=0;m2<count;m2++) if(rd32(d,descOff+(size_t)m2*DESC_STRIDE)==1){
                fixblk=d+rd32(d,descOff+(size_t)m2*DESC_STRIDE+0x08); break; }
            RefWord *rw; long oob;
            long nw=ref_words((uint8_t*)s1,grpCnt,(uint8_t*)s2,resCnt,(uint8_t*)blk+rd32(blk,0x1C),rd32(blk,0x20),
                              (uint8_t*)s4,s4Len>0?s4Len:0,&rw,&oob);
            if(oob) FAIL("V10","%ld resource element list(s) run past the end of the bank's element data (§3)",oob);
            static const char *SITE[]={"event","node","§4 pair"};
            long nbad=0;
            for(long k=0;k<nw;k++){ uint32_t v=rd32(rw[k].p,0);
                if(v>=0xFFFFFFFEu) continue;
                const char *why=NULL;
                uint32_t ix=v&0x3FFFFFFFu, lim;
                if(!(v&0x40000000u)!=!lm0c) why=lm0c?"lacks the LM0-table bit 0x40000000":"carries the LM0-table bit 0x40000000";
                else if(dtype==1 && !(v&0x80000000u)) why="is in the fix bank but lacks 0x80000000";
                else if((v&0x80000000u) && !fixblk) why="targets the fix bank but the container has none";
                else if(dtype!=1 && (v&0x80000000u) && !rw[k].ev) why="resolves a resource in the fix bank (stock map banks only point Stop/StopGo there)";
                else {
                    const uint8_t *tb=(v&0x80000000u)?fixblk:blk;
                    lim=rd32(tb,rw[k].ev?0x08:0x10);
                    if(ix>=lim || ix>0xFFFFu) why=rw[k].ev?"indexes past the target's events":"indexes past the target's resources";
                }
                if(!why) continue;
                if(++nbad>8) continue;
                if(rw[k].site==RW_EVENT) FAIL("V10","event 0x%08x word 0x%08x %s",rd32(s1,(size_t)rw[k].owner*S1_STRIDE),v,why);
                else                     FAIL("V10","%s %u word 0x%08x %s",SITE[rw[k].site],rw[k].owner,v,why);
            }
            if(nbad>8) FAIL("V10","... %ld more reference word(s) like the above",nbad-8);
            free(rw);
        }
        /* V9: an export no event here implements resolves in game and plays nothing. Reported, never
         * failed: most retail dialogue banks have them (cut lines). */
        const char *mext=strrchr(maps_path,'.'); int lm0=mext && !strcasecmp(mext,".lm0");
        if(uax_dir){
            /* the packages this bank's own events fire, not its level code's (1_7_1_1VselkaInfiltration fires
             * 3_1_2Ambiance); only the per-level Ambiance/Voice stems give a meaningful count */
            static uint32_t bands[256]; int nband=0;
            for(uint32_t g=0; g<grpCnt && nband<256; g++){
                uint32_t eid=rd32(s1+(size_t)g*S1_STRIDE,0x00), bd=eid>>16;
                int seen=0; for(int i=0;i<nband;i++) if(bands[i]==bd) seen=1;
                if(!seen) bands[nband++]=bd;
            }
            for(int b=0;b<nband;b++){
                const char *stem=NULL;
                for(int i=0;i<ux.pn;i++) if(ux.pk[i].pkg==bands[b]){ stem=ux.pk[i].stem; break; }
                if(!stem) continue;
                size_t L=strlen(stem);
                int per_level = (L>8 && !strcmp(stem+L-8,"Ambiance")) || (L>5 && !strcmp(stem+L-5,"Voice"));
                if(!per_level) continue;
                int tot=0, miss=0; char first[3][96]; int nf=0;
                for(int i=0;i<ux.n;i++){
                    const char *dot=strchr(ux.e[i].name,'.');
                    if(!dot || (size_t)(dot-ux.e[i].name)!=L || strncmp(ux.e[i].name,stem,L)) continue;
                    tot++;
                    if(!container_has_event(d,descOff,count,ux.e[i].id)){
                        miss++;
                        if(nf<3) snprintf(first[nf++],96,"%s",dot+1);
                    }
                }
                if(!tot) continue;
                if(miss){
                    char names3[300]="";
                    for(int i=0;i<nf;i++)
                        snprintf(names3+strlen(names3),sizeof names3-strlen(names3),"%s%s",i?", ":"",first[i]);
                    dare_log(DARE_LOG_INFO,
                        "                 V9 %s.uax: %d of %d export(s) have no event here (%s%s)\n",
                        stem,miss,tot,names3,miss>nf?", ...":"");
                } else
                    dare_log(DARE_LOG_INFO,"                 V9 %s.uax: all %d export(s) are events here\n",stem,tot);
            }
            /* V12: the engine resolves Special.Play_Switch_FisherMove<levelcode> (and NpcMaleMove, BulletHit)
             * for this bank's code; a bank built from another level's donor lacks that id: silent footsteps */
            if(!lm0){   /* the surface set is SM0 content; an LM0 bank holds dialogue and never has it */
                char code[24];
                dare_level_code(name,code,sizeof code);    /* the first five characters */
                static const char *fam[3]={"Play_Switch_FisherMove","Play_Switch_NpcMaleMove","Play_Switch_BulletHit"};
                DareUax *sx = code[0]? &ux : NULL;
                for(int f=0; sx && f<3; f++){
                    /* EnhancedSC binds <family>_Custom for a code Special does not declare */
                    char want[128]; uint32_t wid=0; int have_decl=0;
                    for(int k=0;k<2 && !have_decl;k++){
                        snprintf(want,sizeof want,"Special.%s%s",fam[f],k?"_Custom":code);
                        for(int i=0,n2=dare_uax_count(sx);i<n2;i++){
                            uint32_t id2; const char *nm2=dare_uax_at(sx,i,&id2);
                            if(nm2 && !strcasecmp(nm2,want)){ wid=id2; have_decl=1; break; }
                        }
                    }
                    if(!have_decl) continue;                       /* no entry for this code at all */
                    if(container_has_event(d,descOff,count,wid)) continue;   /* already right */
                    /* what the bank does hold of this family, so the warning names the fix */
                    char got[128]=""; uint32_t gotid=0;
                    for(uint32_t g2=0; g2<grpCnt && !got[0]; g2++){
                        uint32_t eid=rd32(s1+(size_t)g2*S1_STRIDE,0);
                        const char *en=uax_dir? dare_uax_name(sx,eid) : NULL;
                        if(en && strstr(en,fam[f])){ snprintf(got,sizeof got,"%s",en); gotid=eid; }
                    }
                    if(got[0]) WARN("V12","%s resolves to id 0x%08x, which this bank lacks -- it holds %s (0x%08x) instead, so the engine asks for a sound that is not here",
                                    want,wid,got,gotid);
                    else       WARN("V12","%s resolves to id 0x%08x, which this bank has no event for",want,wid);
                }
            }
        }
        if(!bank_fail) banks_ok++;
        #undef FAIL
        #undef WARN
    }
    free(d); free(ux.e); free(ux.pk);
    dare_log(DARE_LOG_INFO,"RESULT: %ld/%u banks clean, %ld failure(s), %ld warning(s)\n",
           banks_ok, count, failures, warnings);
    g_check_warnings=warnings;
    return failures? 2 : 0;
}
