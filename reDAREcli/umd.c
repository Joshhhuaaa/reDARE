/* Chaos Theory's .umd (UMOD): files stored whole from offset 0, then the directory (ci count; per file
 * ci length + name with NUL, u32 offset, size, flags), found via a 20-byte trailer (u32 magic 0x9FE3C5A3,
 * directory offset, file size, version, CRC). Only the directory is read on open: 20,252 files. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dare.h"

#define UMD_MAGIC 0x9FE3C5A3u

typedef struct { char *name; uint32_t off, size, flags; } UmdEnt;
struct DareUmd { FILE *f; UmdEnt *e; int n; uint64_t total; };

static char g_err[400];
const char* dare_umd_error(void){ return g_err; }

static uint32_t rd32(const uint8_t *p){ return p[0]|(p[1]<<8)|(p[2]<<16)|((uint32_t)p[3]<<24); }
static int fseek64(FILE *f, int64_t off, int whence){
#ifdef _WIN32
    return _fseeki64(f, off, whence);
#else
    return fseeko(f, (off_t)off, whence);
#endif
}
static int64_t ftell64(FILE *f){
#ifdef _WIN32
    return _ftelli64(f);
#else
    return (int64_t)ftello(f);
#endif
}
/* Unreal's compact index: sign and 6 bits, then 7 bits a byte while the top bit is set */
static int ci(const uint8_t *d, uint32_t n, uint32_t *at, int32_t *out){
    if(*at>=n) return 1;
    uint8_t b=d[(*at)++]; int neg=b&0x80; int32_t v=b&0x3f;
    if(b&0x40){ int sh=6;
        do{ if(*at>=n || sh>27) return 1; b=d[(*at)++]; v|=(int32_t)(b&0x7f)<<sh; sh+=7; }while(b&0x80); }
    *out= neg? -v : v; return 0;
}

void dare_umd_close(DareUmd *u){
    if(!u) return;
    for(int i=0;i<u->n;i++) free(u->e[i].name);
    free(u->e); if(u->f) fclose(u->f); free(u);
}

DareUmd* dare_umd_open(const char *path){
    g_err[0]=0;
    DareUmd *u=(DareUmd*)calloc(1,sizeof *u);
    u->f=fopen(path,"rb");
    if(!u->f){ snprintf(g_err,sizeof g_err,"cannot open %s",path); dare_umd_close(u); return NULL; }
    uint8_t t[20];
    if(fseek64(u->f,-20,SEEK_END) || fread(t,1,20,u->f)!=20 || rd32(t)!=UMD_MAGIC){
        snprintf(g_err,sizeof g_err,"%s is not a .umd archive",path); dare_umd_close(u); return NULL; }
    int64_t size=ftell64(u->f);
    uint32_t diro=rd32(t+4), total=rd32(t+8);
    if((int64_t)total!=size || (int64_t)diro+20>size){
        snprintf(g_err,sizeof g_err,"%s: the archive's trailer does not describe the file (truncated?)",path); dare_umd_close(u); return NULL; }
    uint32_t dn=(uint32_t)(size-20-diro);
    uint8_t *d=(uint8_t*)malloc(dn?dn:1);
    if(fseek64(u->f,diro,SEEK_SET) || fread(d,1,dn,u->f)!=dn){ free(d); snprintf(g_err,sizeof g_err,"%s: cannot read the directory",path); dare_umd_close(u); return NULL; }
    uint32_t at=0; int32_t cnt;
    if(ci(d,dn,&at,&cnt) || cnt<0 || cnt>1000000){ free(d); snprintf(g_err,sizeof g_err,"%s: the directory is damaged",path); dare_umd_close(u); return NULL; }
    u->e=(UmdEnt*)calloc((size_t)cnt+1,sizeof(UmdEnt));
    for(int i=0;i<cnt;i++){
        int32_t L;
        if(ci(d,dn,&at,&L) || L<1 || at+(uint32_t)L+12>dn){ free(d); snprintf(g_err,sizeof g_err,"%s: the directory is damaged at entry %d",path,i); dare_umd_close(u); return NULL; }
        UmdEnt *x=&u->e[u->n++];
        x->name=(char*)malloc((size_t)L+1); memcpy(x->name,d+at,(size_t)L); x->name[L]=0; at+=(uint32_t)L;
        x->off=rd32(d+at); x->size=rd32(d+at+4); x->flags=rd32(d+at+8); at+=12;
        if((uint64_t)x->off+x->size>diro){ free(d); snprintf(g_err,sizeof g_err,"%s: %s runs past the stored files",path,x->name); dare_umd_close(u); return NULL; }
    }
    free(d); u->total=(uint64_t)size;
    return u;
}

int dare_umd_count(const DareUmd *u){ return u? u->n : 0; }
const char* dare_umd_name(const DareUmd *u, int i, uint32_t *size){
    if(!u || i<0 || i>=u->n) return NULL;
    if(size) *size=u->e[i].size;
    return u->e[i].name;
}
uint8_t* dare_umd_read(DareUmd *u, int i, long *n){
    if(n) *n=0;
    if(!u || i<0 || i>=u->n) return NULL;
    const UmdEnt *x=&u->e[i];
    uint8_t *d=(uint8_t*)malloc(x->size? x->size : 1);
    if(fseek64(u->f,x->off,SEEK_SET) || fread(d,1,x->size,u->f)!=x->size){ free(d); snprintf(g_err,sizeof g_err,"cannot read %s from the archive",x->name); return NULL; }
    if(n) *n=(long)x->size;
    return d;
}
