/* Splinter Cell .uax packages: scripts find a sound by Package.Name and its USound carries the DARE
 * event id. A new export's table entry is cloned from an existing one, so nothing is guessed. */
#include "dare.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
  #include <windows.h>
#endif

#define UAX_MAGIC 0x9E2A83C1u

static char g_uerr[512];
const char* dare_uaxpkg_error(void){ return g_uerr; }
static int ufail(const char *fmt, const char *a){ snprintf(g_uerr,sizeof g_uerr,fmt,a?a:""); return 1; }
static int ufaill(const char *fmt, long v){ snprintf(g_uerr,sizeof g_uerr,fmt,v); return 1; }

static uint32_t urd32(const uint8_t *p, size_t o){ return (uint32_t)p[o]|((uint32_t)p[o+1]<<8)|((uint32_t)p[o+2]<<16)|((uint32_t)p[o+3]<<24); }
static void     uwr32(uint8_t *p, size_t o, uint32_t v){ p[o]=(uint8_t)(v&0xff); p[o+1]=(uint8_t)((v>>8)&0xff); p[o+2]=(uint8_t)((v>>16)&0xff); p[o+3]=(uint8_t)((v>>24)&0xff); }

/* UE2 compact index: first byte carries the sign, 6 value bits and a continue flag; then up to four
 * bytes of 7 bits each. maps.c reads the same encoding. */
static int32_t u_ci_get(const uint8_t *d, long n, long o, long *adv){
    if(o<0 || o>=n){ *adv=1; return 0; }
    uint8_t b=d[o]; int neg=b&0x80; int32_t v=b&0x3f; long k=1;
    if(b&0x40){ int sh=6;
        for(int i=0;i<4 && o+k<n;i++){ b=d[o+k]; k++; v|=(int32_t)(b&0x7f)<<sh; sh+=7; if(!(b&0x80)) break; } }
    *adv=k; return neg? -v : v;
}
static int u_ci_put(uint8_t *out, int32_t val){
    int neg = val<0; uint32_t v = (uint32_t)(neg? -val : val);
    int n=0; uint8_t first=(uint8_t)((neg?0x80:0) | (v & 0x3f)); v>>=6;
    if(v) first|=0x40;
    out[n++]=first;
    while(v){ uint8_t nb=(uint8_t)(v&0x7f); v>>=7; if(v) nb|=0x80; out[n++]=nb; }
    return n;
}
static int u_ci_len(int32_t v){ uint8_t t[8]; return u_ci_put(t,v); }

typedef struct { char *name; uint32_t flags; } UName;
typedef struct { int32_t clsPkg, clsName, pkg, objName; } UImport;
typedef struct { int32_t cls, sup, pkg, name; uint32_t flags; uint8_t *data; long dlen; } UExport;

struct DareUaxPkg;
static int u_serialise(struct DareUaxPkg *u, uint8_t **res, long *res_n);
struct DareUaxPkg {
    uint16_t ver, lic; uint32_t flags;
    /* Chaos Theory (100/122) and Double Agent (100/127) add a dword at +0x0C and store name lengths
     * without the NUL (still written); hb is where the table fields start: 12 on SC1, 16 there */
    int hb, nulterm; uint32_t x0c;
    int exact;               /* serializing it unchanged gives back the file byte for byte */
    uint8_t *blob; long bloblen;
    UName   *names;   int nn;
    UImport *imports; int ni;
    UExport *exports; int ne;
};

static uint8_t* u_load(const char *path, long *n){
    FILE *f=fopen(path,"rb"); if(!f) return NULL;
    if(fseek(f,0,SEEK_END)){ fclose(f); return NULL; }
    long sz=ftell(f); if(sz<0){ fclose(f); return NULL; }
    if(fseek(f,0,SEEK_SET)){ fclose(f); return NULL; }
    uint8_t *d=(uint8_t*)malloc((size_t)(sz?sz:1));
    if(!d){ fclose(f); return NULL; }
    if(sz && fread(d,1,(size_t)sz,f)!=(size_t)sz){ free(d); fclose(f); return NULL; }
    fclose(f); *n=sz; return d;
}

void dare_uaxpkg_close(DareUaxPkg *u){
    if(!u) return;
    for(int i=0;i<u->nn;i++) free(u->names[i].name);
    for(int i=0;i<u->ne;i++) free(u->exports[i].data);
    free(u->names); free(u->imports); free(u->exports); free(u->blob); free(u);
}

static DareUaxPkg* u_open(uint8_t *d, long n, const char *path);
DareUaxPkg* dare_uaxpkg_open(const char *path){
    g_uerr[0]=0;
    long n=0; uint8_t *d=u_load(path,&n);
    if(!d){ ufail("cannot read %s",path); return NULL; }
    return u_open(d,n,path);
}
static DareUaxPkg* u_open(uint8_t *d, long n, const char *path){
    if(n<36 || urd32(d,0)!=UAX_MAGIC){ ufail("%s is not an Unreal package",path); free(d); return NULL; }
    DareUaxPkg *u=(DareUaxPkg*)calloc(1,sizeof *u);
    if(!u){ ufail("out of memory",NULL); free(d); return NULL; }
    u->ver=(uint16_t)(d[4]|(d[5]<<8)); u->lic=(uint16_t)(d[6]|(d[7]<<8)); u->flags=urd32(d,8);
    /* which shape: the first name is "None" at the name offset of one of them (maps.c reads the same way) */
    u->hb=12; u->nulterm=0;
    for(int t=0;t<2;t++){ int b= t? 16 : 12; long no2=(long)urd32(d,(size_t)b+4), k;
        if(!urd32(d,(size_t)b) || no2<36 || no2+8>n) continue;
        int32_t ln=u_ci_get(d,n,no2,&k);
        if(ln>=4 && no2+k+5<=n && !memcmp(d+no2+k,"None",4) && d[no2+k+4]==0){ u->hb=b; u->nulterm=(ln==4); break; } }
    const int hb=u->hb, hl=hb+24;
    if(hb==16) u->x0c=urd32(d,12);
    int32_t nc=(int32_t)urd32(d,(size_t)hb), no=(int32_t)urd32(d,(size_t)hb+4);
    int32_t ec=(int32_t)urd32(d,(size_t)hb+8), eo=(int32_t)urd32(d,(size_t)hb+12);
    int32_t ic=(int32_t)urd32(d,(size_t)hb+16), io=(int32_t)urd32(d,(size_t)hb+20);
    if(no<hl || no>n || nc<0 || ec<0 || ic<0 || eo<0 || eo>n || io<0 || io>n){
        ufail("%s has a header that does not describe its own tables",path); free(d); dare_uaxpkg_close(u); return NULL; }

    /* the SC-specific blob between the header and the name table, replayed verbatim on write */
    u->bloblen=no-hl;
    u->blob=(uint8_t*)malloc((size_t)(u->bloblen?u->bloblen:1));
    if(!u->blob){ ufail("out of memory",NULL); free(d); dare_uaxpkg_close(u); return NULL; }
    memcpy(u->blob,d+hl,(size_t)u->bloblen);

    u->names=(UName*)calloc((size_t)(nc?nc:1),sizeof(UName));
    if(!u->names){ ufail("out of memory",NULL); free(d); dare_uaxpkg_close(u); return NULL; }
    long o=no;
    for(int i=0;i<nc;i++){
        long k; int32_t ln=u_ci_get(d,n,o,&k); o+=k;
        int sl=ln+u->nulterm;   /* the bytes it occupies: SC1's length counts the NUL, CT's / DA's does not */
        if(ln<0 || o+sl+4>n){ ufail("%s: the name table runs past the file",path); free(d); dare_uaxpkg_close(u); return NULL; }
        int c=sl;
        while(c>0 && d[o+c-1]==0) c--;
        char *s=(char*)malloc((size_t)c+1);
        if(!s){ ufail("out of memory",NULL); free(d); dare_uaxpkg_close(u); return NULL; }
        memcpy(s,d+o,(size_t)c); s[c]=0;
        u->names[i].name=s; u->names[i].flags=urd32(d,(size_t)(o+sl));
        o+=sl+4; u->nn=i+1;
    }

    u->imports=(UImport*)calloc((size_t)(ic?ic:1),sizeof(UImport));
    if(!u->imports){ ufail("out of memory",NULL); free(d); dare_uaxpkg_close(u); return NULL; }
    o=io;
    for(int i=0;i<ic;i++){
        long k; UImport *m=&u->imports[i];
        m->clsPkg =u_ci_get(d,n,o,&k); o+=k;
        m->clsName=u_ci_get(d,n,o,&k); o+=k;
        if(o+4>n){ ufail("%s: the import table runs past the file",path); free(d); dare_uaxpkg_close(u); return NULL; }
        m->pkg=(int32_t)urd32(d,(size_t)o); o+=4;
        m->objName=u_ci_get(d,n,o,&k); o+=k;
        u->ni=i+1;
    }

    u->exports=(UExport*)calloc((size_t)(ec?ec:1),sizeof(UExport));
    if(!u->exports){ ufail("out of memory",NULL); free(d); dare_uaxpkg_close(u); return NULL; }
    o=eo;
    for(int i=0;i<ec;i++){
        long k; UExport *e=&u->exports[i];
        e->cls=u_ci_get(d,n,o,&k); o+=k;
        e->sup=u_ci_get(d,n,o,&k); o+=k;
        if(o+4>n){ ufail("%s: the export table runs past the file",path); free(d); dare_uaxpkg_close(u); return NULL; }
        e->pkg=(int32_t)urd32(d,(size_t)o); o+=4;
        e->name=u_ci_get(d,n,o,&k); o+=k;
        if(o+4>n){ ufail("%s: the export table runs past the file",path); free(d); dare_uaxpkg_close(u); return NULL; }
        e->flags=urd32(d,(size_t)o); o+=4;
        int32_t sz=u_ci_get(d,n,o,&k); o+=k;
        int32_t off=0;
        /* UE2 serializes SerialOffset only when SerialSize > 0 */
        if(sz>0){ off=u_ci_get(d,n,o,&k); o+=k; }
        if(sz<0 || (sz>0 && (off<0 || (long)off+sz>n))){
            ufail("%s: an export's payload lies outside the file",path); free(d); dare_uaxpkg_close(u); return NULL; }
        e->dlen=sz;
        if(sz>0){ e->data=(uint8_t*)malloc((size_t)sz);
            if(!e->data){ ufail("out of memory",NULL); free(d); dare_uaxpkg_close(u); return NULL; }
            memcpy(e->data,d+off,(size_t)sz); }
        u->ne=i+1;
    }
    { uint8_t *re=NULL; long rn=0; u->exact= !u_serialise(u,&re,&rn) && rn==n && !memcmp(re,d,(size_t)n); free(re); }
    free(d);
    return u;
}

int dare_uaxpkg_count(const DareUaxPkg *u){ return u? u->ne : 0; }

static const char* u_name(const DareUaxPkg *u, int32_t i){
    return (i>=0 && i<u->nn && u->names[i].name)? u->names[i].name : "";
}
/* the object name an index refers to: positive = an export, negative = an import, 0 = None */
static const char* u_objname(const DareUaxPkg *u, int32_t i){
    if(i>0 && i<=u->ne)  return u_name(u,u->exports[i-1].name);
    if(i<0 && -i<=u->ni) return u_name(u,u->imports[-i-1].objName);
    return "None";
}
/* a Sound payload's id: the u32 after the properties terminator */
static uint32_t u_sound_id(const UExport *e){
    if(e->dlen>=5 && e->data && e->data[0]==0) return urd32(e->data,1);
    return 0;
}

int dare_uaxpkg_get(const DareUaxPkg *u, int i, char *name, int ncap, uint32_t *id, char *cls, int ccap){
    if(!u || i<0 || i>=u->ne) return 1;
    const UExport *e=&u->exports[i];
    if(name&&ncap) snprintf(name,(size_t)ncap,"%s",u_name(u,e->name));
    if(id) *id=u_sound_id(e);
    if(cls&&ccap) snprintf(cls,(size_t)ccap,"%s",e->cls? u_objname(u,e->cls) : "Class");
    return 0;
}
int dare_uaxpkg_find(const DareUaxPkg *u, const char *name){
    if(!u||!name) return -1;
    for(int i=0;i<u->ne;i++) if(!strcmp(u_name(u,u->exports[i].name),name)) return i;
    return -1;
}

/* one past the highest id an export names, which is where retail appends numbered cues; 0 when no
 * export names an id or the next would leave the package's high word */
uint32_t dare_uaxpkg_next_free(const DareUaxPkg *u){
    g_uerr[0]=0;
    if(!u||u->ne<1){ ufail("the package has no exports to derive an id from",NULL); return 0; }
    uint32_t hi=0;
    for(int i=0;i<u->ne;i++){ uint32_t v=u_sound_id(&u->exports[i]); if(v>hi) hi=v; }
    if(!hi){ ufail("no export in the package names an id yet -- give one as Name=0xID",NULL); return 0; }
    uint32_t nx=hi+1;
    if((nx>>16)!=(hi>>16)){ ufaill("0x%08lx is the last id this package can hold",(long)hi); return 0; }
    return nx;
}

/* the index of `name`, appended when absent. New names take the flags UnrealEd writes. */
static int32_t u_name_idx(DareUaxPkg *u, const char *name){
    for(int i=0;i<u->nn;i++) if(!strcmp(u_name(u,i),name)) return i;
    UName *g=(UName*)realloc(u->names,(size_t)(u->nn+1)*sizeof(UName));
    if(!g) return -1;
    u->names=g;
    char *s=(char*)malloc(strlen(name)+1); if(!s) return -1;
    strcpy(s,name);
    int special = !strcmp(name,"Sound")||!strcmp(name,"Engine")||!strcmp(name,"Package")||!strcmp(name,"Class");
    u->names[u->nn].name=s; u->names[u->nn].flags = special? 0x04070010u : 0x00070010u;
    return u->nn++;
}

/* the plain 10-byte sfx shape: [00][id u32][0 u32][00]. A voice export carries a lipsync path and is
 * not cloned, because a new export has no path of its own to put there. */
static int u_is_plain_sound(const UExport *e){
    if(!e->data || e->dlen<5 || e->data[0]!=0) return 0;
    if(e->dlen==10) return e->data[9]==0 && urd32(e->data,5)==0;
    /* CT / DA (100/122, 100/127): [00][id][-1][0][00][hasLipsync][00 empty path], 19 bytes; older CT
     * packages carry 15, 14 and 5-byte forms of the same. A voice line ends in its .bin path instead. */
    if(e->dlen==19) return e->data[18]==0 && urd32(e->data,14)==0;
    if(e->dlen==15 || e->dlen==14) return e->data[e->dlen-1]==0;
    return e->dlen==5;
}

int dare_uaxpkg_add_sound(DareUaxPkg *u, const char *name, uint32_t id, const char *template_name){
    g_uerr[0]=0;
    if(!u) return ufail("no package",NULL);
    if(!name||!*name) return ufail("a new export needs a name",NULL);
    /* a dot splits Package.Name lookups and a quote ends a Sound'...' literal; Unreal names hold 63 */
    for(const char *c=name;*c;c++) if(*c<0x21||*c>0x7e||*c=='.'||*c=='\''||*c=='"') return ufail("'%s' is not a usable export name (plain ASCII, no spaces, dots or quotes)",name);
    if(strlen(name)>63) return ufail("'%s' is longer than the 63 characters an Unreal name holds",name);
    if(!id) return ufail("0 is not an id: the engine looks nothing up by it",NULL);
    if(dare_uaxpkg_find(u,name)>=0) return ufail("the package already exports %s",name);

    int ti=-1, synth=0;
    if(template_name && *template_name){
        ti=dare_uaxpkg_find(u,template_name);
        if(ti<0) return ufail("no export named %s to clone the entry from",template_name);
        if(!u_is_plain_sound(&u->exports[ti]))
            return ufail("%s is not a plain Sound export (it carries a voice path), so its entry cannot be cloned",template_name);
    } else {
        for(int i=0;i<u->ne;i++){
            char cls[64]; dare_uaxpkg_get(u,i,NULL,0,NULL,cls,sizeof cls);
            if(!strcmp(cls,"Sound") && u_is_plain_sound(&u->exports[i])){ ti=i; break; }
        }
        /* a pure voice package has no plain body to clone: take the entry from any Sound export (class,
         * super, package and flags are the package's) and write the plain 10-byte body, a retail shape */
        if(ti<0){
            for(int i=0;i<u->ne;i++){
                char cls[64]; dare_uaxpkg_get(u,i,NULL,0,NULL,cls,sizeof cls);
                if(!strcmp(cls,"Sound")){ ti=i; synth=1; break; }
            }
        }
        if(ti<0) return ufail("the package exports no Sound at all, so there is no entry to take -- name one with a template",NULL);
    }
    /* an id another export already names would make two names for one event: the engine resolves
     * whichever it finds and the bank can only answer once */
    for(int i=0;i<u->ne;i++) if(u_sound_id(&u->exports[i])==id)
        return ufaill("id 0x%08lx is already named by this package",(long)id);

    int32_t ni=u_name_idx(u,name);
    if(ni<0) return ufail("out of memory",NULL);
    UExport *g=(UExport*)realloc(u->exports,(size_t)(u->ne+1)*sizeof(UExport));
    if(!g) return ufail("out of memory",NULL);
    u->exports=g;
    UExport *t=&u->exports[ti], *e=&u->exports[u->ne];
    memset(e,0,sizeof *e);
    e->cls=t->cls; e->sup=t->sup; e->pkg=t->pkg; e->flags=t->flags; e->name=ni;
    e->dlen=synth? (u->hb==16? 19 : 10) : t->dlen;
    e->data=(uint8_t*)malloc((size_t)e->dlen);
    if(!e->data) return ufail("out of memory",NULL);
    if(synth){ memset(e->data,0,(size_t)e->dlen);   /* SC1: [00 props][id][0 hasLipsync][00 empty path] */
        if(u->hb==16) uwr32(e->data,5,0xFFFFFFFFu); }  /* CT / DA: [00][id][-1][0][00][0][00] */
    else      memcpy(e->data,t->data,(size_t)e->dlen);   /* the template body, with only the id replaced */
    uwr32(e->data,1,id);
    u->ne++;
    return 0;
}

/* exports point at each other by 1-based index (a group as package), so the later ones move down by
 * one; one that something belongs to is refused. Its name stays in the name table, unused. */
int dare_uaxpkg_remove(DareUaxPkg *u, const char *name){
    g_uerr[0]=0;
    if(!u) return ufail("no package",NULL);
    const int i=dare_uaxpkg_find(u,name);
    if(i<0) return ufail("the package exports no %s",name);
    const int32_t ref=i+1;
    for(int k=0;k<u->ne;k++){ const UExport *e=&u->exports[k];
        if(k!=i && (e->cls==ref || e->sup==ref || e->pkg==ref)) return ufail("another object of the package belongs to %s",name); }
    for(int k=0;k<u->ni;k++) if(u->imports[k].pkg==ref) return ufail("an import of the package belongs to %s",name);
    free(u->exports[i].data);
    memmove(u->exports+i,u->exports+i+1,sizeof(UExport)*(size_t)(u->ne-i-1)); u->ne--;
    for(int k=0;k<u->ne;k++){ UExport *e=&u->exports[k]; if(e->cls>ref) e->cls--; if(e->sup>ref) e->sup--; if(e->pkg>ref) e->pkg--; }
    for(int k=0;k<u->ni;k++) if(u->imports[k].pkg>ref) u->imports[k].pkg--;
    return 0;
}

/* an export's DARE id is the payload's u32 after the properties terminator, so giving an UnrealEd stub
 * (id 0) its id moves nothing else in the file */
int dare_uaxpkg_set_id(DareUaxPkg *u, const char *name, uint32_t id){
    g_uerr[0]=0;
    if(!u) return ufail("no package",NULL);
    int i=dare_uaxpkg_find(u,name);
    if(i<0) return ufail("the package does not export %s",name);
    UExport *e=&u->exports[i];
    if(!(e->dlen>=5 && e->data && e->data[0]==0)) return ufail("%s is not a Sound export with an id",name);
    if(!id) return ufail("an id of 0 names no event",NULL);
    for(int k=0;k<u->ne;k++) if(k!=i && u_sound_id(&u->exports[k])==id)
        return ufaill("id 0x%08lx is already named by this package",(long)id);
    uwr32(e->data,1,id);
    return 0;
}

/* hasLipsync 1 and "\<Package>\<line>.bin"; the engine prepends ..\lipsynch\<language>. CT / DA
 * keep [-1][0][00] before the flag, so it sits at +14, not +5. */
int dare_uaxpkg_set_lipsync(DareUaxPkg *u, const char *name, const char *path){
    g_uerr[0]=0;
    if(!u) return ufail("no package",NULL);
    int i=dare_uaxpkg_find(u,name);
    if(i<0) return ufail("the package does not export %s",name);
    UExport *e=&u->exports[i];
    const int P= u->hb==16? 14 : 5;
    if(!(e->dlen>=P+4 && e->data && e->data[0]==0)) return ufail("%s is not a Sound export",name);
    int32_t L=(int32_t)strlen(path)+1; uint8_t ci[8]; int cn=u_ci_put(ci,L);
    long n=P+4+cn+L;
    uint8_t *d=(uint8_t*)malloc((size_t)n);
    if(!d) return ufail("out of memory",NULL);
    memcpy(d,e->data,(size_t)P); uwr32(d,P,1);
    memcpy(d+P+4,ci,(size_t)cn); memcpy(d+P+4+cn,path,(size_t)L);
    free(e->data); e->data=d; e->dlen=n;
    return 0;
}
int dare_uaxpkg_get_lipsync(const DareUaxPkg *u, const char *name, char *path, int cap){
    if(path && cap>0) path[0]=0;
    if(!u) return -1;
    int i=dare_uaxpkg_find(u,name); if(i<0) return -1;
    const UExport *e=&u->exports[i];
    const int P= u->hb==16? 14 : 5;
    if(!(e->dlen>=P+4 && e->data && e->data[0]==0)) return -1;
    if(!urd32(e->data,P)) return 0;
    long adv=0; int32_t L=u_ci_get(e->data,e->dlen,P+4,&adv);
    if(L<=1 || P+4+adv+L>e->dlen) return 0;
    if(path && cap>0) snprintf(path,(size_t)cap,"%.*s",(int)(L-1),(const char*)e->data+P+4+adv);
    return 1;
}

/* a new package is cut from an existing one, never synthesized: header, blob and imports are the
 * template's; it keeps one plain Sound export so the next add has an entry to clone */
int dare_uaxpkg_reset(DareUaxPkg *u, const char *pkgname, const char *first, uint32_t id){
    g_uerr[0]=0;
    if(!u) return ufail("no package",NULL);
    if(u->hb!=12 && u->hb!=16) return ufail("a new package is made from an SC1, Pandora Tomorrow or Chaos Theory package",NULL);
    /* nine Chaos Theory packages carry an older version than the game's 100 */
    if(u->hb==16 && u->ver!=100) return ufail("a new package is made from a version-100 package",NULL);
    if(!pkgname||!*pkgname) return ufail("a new package needs a name",NULL);
    for(const char *c=pkgname;*c;c++)
        if(!((*c>='0'&&*c<='9')||(*c>='A'&&*c<='Z')||(*c>='a'&&*c<='z')||*c=='_'))
            return ufail("'%s' is not a package name (letters, digits and _ only)",pkgname);
    if(strlen(pkgname)>63) return ufail("'%s' is longer than the 63 characters an Unreal name holds",pkgname);
    if(!first||!*first) return ufail("a new package needs its first export's name",NULL);
    for(const char *c=first;*c;c++) if(*c<0x21||*c>0x7e||*c=='.'||*c=='\''||*c=='"') return ufail("'%s' is not a usable export name (plain ASCII, no spaces, dots or quotes)",first);
    if(strlen(first)>63) return ufail("'%s' is longer than the 63 characters an Unreal name holds",first);
    if(!strcmp(first,pkgname)) return ufail("the export cannot share the package's name",NULL);
    {   static const char *RES[6]={"None","Core","Engine","Package","Class","Sound"};
        for(int r=0;r<6;r++) if(!strcasecmp(pkgname,RES[r])||!strcasecmp(first,RES[r]))
            return ufail("'%s' is a name the package's own imports use",RES[r]); }
    int ti=-1;
    for(int i=0;i<u->ne && ti<0;i++){ char cls[64]; dare_uaxpkg_get(u,i,NULL,0,NULL,cls,sizeof cls); if(!strcmp(cls,"Sound")) ti=i; }
    if(ti<0) return ufail("the template exports no Sound, so there is no entry to take",NULL);
    if(u->nn<1 || strcmp(u->names[0].name,"None")) return ufail("the template's name 0 is not None",NULL);

    /* the names worth keeping, in their order, and where each one lands */
    int32_t *map=(int32_t*)malloc(sizeof(int32_t)*(size_t)u->nn);
    UName *nn=(UName*)calloc((size_t)u->nn+2,sizeof(UName));
    if(!map||!nn){ free(map); free(nn); return ufail("out of memory",NULL); }
    int keep=0;
    for(int i=0;i<u->nn;i++){
        int used = (i==0);
        for(int k=0;k<u->ni && !used;k++){ UImport *m=&u->imports[k]; used = m->clsPkg==i || m->clsName==i || m->objName==i; }
        if(used){ map[i]=keep; nn[keep++]=u->names[i]; }
        else { map[i]=-1; free(u->names[i].name); }
    }
    UExport t=u->exports[ti];
    for(int i=0;i<u->ne;i++) free(u->exports[i].data);
    free(u->names); u->names=nn; u->nn=keep;
    for(int k=0;k<u->ni;k++){ UImport *m=&u->imports[k]; m->clsPkg=map[m->clsPkg]; m->clsName=map[m->clsName]; m->objName=map[m->objName]; }
    free(map);
    u->ne=0;
    if(u_name_idx(u,pkgname)<0) return ufail("out of memory",NULL);
    int32_t ni=u_name_idx(u,first);
    const int bl= u->hb==16? 19 : 10;
    uint8_t *body=(uint8_t*)calloc((size_t)bl,1);
    if(ni<0||!body){ free(body); return ufail("out of memory",NULL); }
    UExport *e=&u->exports[0];                 /* the old array always holds at least one slot */
    memset(e,0,sizeof *e);
    e->cls=t.cls; e->sup=t.sup; e->pkg=t.pkg; e->flags=t.flags; e->name=ni;
    e->dlen=bl; e->data=body;                  /* [00 props][id][0 hasLipsync][00 empty path]; CT / DA [00][id][-1][0][00][0][00] */
    uwr32(e->data,1,id);
    if(u->hb==16) uwr32(e->data,5,0xFFFFFFFFu);
    u->ne=1;
    return 0;
}

/* header, blob, names, export data, imports, exports -- the order every retail package uses */
static int u_serialise(DareUaxPkg *u, uint8_t **res, long *res_n){
    *res=NULL; *res_n=0;
    const int hb=u->hb? u->hb : 12, hl=hb+24, nt=u->nulterm;
    long nlen=0;
    for(int i=0;i<u->nn;i++){ size_t L=strlen(u->names[i].name)+1; nlen+=u_ci_len((int32_t)(L-(size_t)nt))+(long)L+4; }
    long dlen=0;
    for(int i=0;i<u->ne;i++) dlen+=u->exports[i].dlen;
    long no=hl+u->bloblen, dataOff=no+nlen, io=dataOff+dlen;
    long ilen=0;
    for(int i=0;i<u->ni;i++){ UImport *m=&u->imports[i];
        ilen+=u_ci_len(m->clsPkg)+u_ci_len(m->clsName)+4+u_ci_len(m->objName); }
    long eo=io+ilen;
    long elen=0;
    { long at=dataOff;
      for(int i=0;i<u->ne;i++){ UExport *e=&u->exports[i];
        elen+=u_ci_len(e->cls)+u_ci_len(e->sup)+4+u_ci_len(e->name)+4+u_ci_len((int32_t)e->dlen);
        if(e->dlen>0){ elen+=u_ci_len((int32_t)at); at+=e->dlen; } } }

    long total=eo+elen;
    uint8_t *out=(uint8_t*)calloc((size_t)(total?total:1),1);
    if(!out) return ufail("out of memory",NULL);

    uwr32(out,0,UAX_MAGIC);
    out[4]=(uint8_t)(u->ver&0xff); out[5]=(uint8_t)(u->ver>>8);
    out[6]=(uint8_t)(u->lic&0xff); out[7]=(uint8_t)(u->lic>>8);
    uwr32(out,8,u->flags);
    if(hb==16) uwr32(out,12,u->x0c);
    uwr32(out,(size_t)hb,(uint32_t)u->nn); uwr32(out,(size_t)hb+4,(uint32_t)no);
    uwr32(out,(size_t)hb+8,(uint32_t)u->ne); uwr32(out,(size_t)hb+12,(uint32_t)eo);
    uwr32(out,(size_t)hb+16,(uint32_t)u->ni); uwr32(out,(size_t)hb+20,(uint32_t)io);
    memcpy(out+hl,u->blob,(size_t)u->bloblen);
    /* the last generation record's (exportCount, nameCount) must agree with the tables */
    if(u->bloblen>=12 && (int32_t)urd32(out,(size_t)(hl+u->bloblen-12))>=1){
        uwr32(out,(size_t)(hl+u->bloblen-8),(uint32_t)u->ne);
        uwr32(out,(size_t)(hl+u->bloblen-4),(uint32_t)u->nn);
    }
    long p=no;
    for(int i=0;i<u->nn;i++){
        size_t L=strlen(u->names[i].name)+1;
        p+=u_ci_put(out+p,(int32_t)(L-(size_t)nt));
        memcpy(out+p,u->names[i].name,L); p+=(long)L;
        uwr32(out,(size_t)p,u->names[i].flags); p+=4;
    }
    long at=dataOff;
    for(int i=0;i<u->ne;i++){ if(u->exports[i].dlen>0){ memcpy(out+p,u->exports[i].data,(size_t)u->exports[i].dlen); p+=u->exports[i].dlen; } }
    for(int i=0;i<u->ni;i++){ UImport *m=&u->imports[i];
        p+=u_ci_put(out+p,m->clsPkg); p+=u_ci_put(out+p,m->clsName);
        uwr32(out,(size_t)p,(uint32_t)m->pkg); p+=4;
        p+=u_ci_put(out+p,m->objName); }
    for(int i=0;i<u->ne;i++){ UExport *e=&u->exports[i];
        p+=u_ci_put(out+p,e->cls); p+=u_ci_put(out+p,e->sup);
        uwr32(out,(size_t)p,(uint32_t)e->pkg); p+=4;
        p+=u_ci_put(out+p,e->name);
        uwr32(out,(size_t)p,e->flags); p+=4;
        p+=u_ci_put(out+p,(int32_t)e->dlen);
        if(e->dlen>0){ p+=u_ci_put(out+p,(int32_t)at); at+=e->dlen; } }
    if(p!=total){ free(out); return ufaill("serialised %ld bytes where the layout wanted a different length",p); }
    *res=out; *res_n=total; return 0;
}
int dare_uaxpkg_exact(const DareUaxPkg *u){ return u && u->exact; }
/* SC-UnrealEd keeps every package it loaded open; its main frame closes one package's file when sent this path
 * (WM_COPYDATA, dwData 'RUAX'). Any other window with a matching class ignores the unknown dwData. */
#ifdef _WIN32
static BOOL CALLBACK u_release_one(HWND h, LPARAM lp){
    char cls[128];
    if(GetClassNameA(h,cls,sizeof cls) && strstr(cls,"WEditorFrame")){
        COPYDATASTRUCT cd;
        DWORD_PTR r=0;
        cd.dwData=0x52554158; cd.cbData=(DWORD)strlen((const char*)lp); cd.lpData=(void*)lp;
        SendMessageTimeoutA(h,WM_COPYDATA,0,(LPARAM)&cd,SMTO_ABORTIFHUNG,5000,&r);
    }
    return TRUE;
}
static void u_release_editors(const char *path){ EnumWindows(u_release_one,(LPARAM)path); }
#else
static void u_release_editors(const char *path){ (void)path; }
#endif

int dare_uaxpkg_save(DareUaxPkg *u, const char *path, char *bak, int bakcap){
    g_uerr[0]=0;
    if(bak&&bakcap) bak[0]=0;
    if(!u||!path||!*path) return ufail("nothing to save",NULL);
    if(!u->exact) return ufail("this package's layout is not one reDARE writes back byte for byte, so it is not written",NULL);
    uint8_t *out=NULL; long total=0;
    if(u_serialise(u,&out,&total)) return 1;
    /* the new file is complete before anything is moved. One .bak is kept, the package as it was before
     * reDARE first wrote it; later saves replace the file without another */
    char tp[1400]; snprintf(tp,sizeof tp,"%s.tmp",path);
    FILE *w=fopen(tp,"wb");
    if(!w){ free(out); return ufail("cannot write %s",tp); }
    int ok = fwrite(out,1,(size_t)total,w)==(size_t)total;
    if(fclose(w)) ok=0;
    free(out);
    if(!ok){ remove(tp); return ufail("short write to %s",path); }
    { FILE *t=fopen(path,"rb");
      if(t){ fclose(t);
          char b[1400]; snprintf(b,sizeof b,"%s.bak",path);
          FILE *x=fopen(b,"rb");
          /* a file another program holds (UnrealEd keeps every package it loaded open) can be neither moved nor removed */
          if(x){ fclose(x); if(remove(path) && (u_release_editors(path), remove(path))){ remove(tp); return ufail("%s is open in another program (UnrealEd?); close it there and try again",path); } }
          else { if(rename(path,b) && (u_release_editors(path), rename(path,b))){ remove(tp); return ufail("%s is open in another program (UnrealEd?); close it there and try again",path); }
                 if(bak&&bakcap) snprintf(bak,(size_t)bakcap,"%s",b); }
      } }
    if(rename(tp,path)) return ufail("cannot replace %s; the new package is beside it as .tmp",path);
    return 0;
}
