/* DareTree: a lazy, read-only node view over a DARE container (archive -> bank -> package -> node ->
 * leaf) and the writer every extraction is built on; one walk, a const profile per dialect. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "dare.h"

#ifdef _WIN32
  #include <direct.h>
  #include <io.h>
  #include <sys/stat.h>
  #define SEP '\\'
  #define MKDIR(p) _mkdir(p)
#else
  #include <dirent.h>
  #include <sys/stat.h>
  #define SEP '/'
  #define MKDIR(p) mkdir(p,0755)
#endif

static int is_dir(const char *path)
{
#ifdef _WIN32
    struct _stat st; return !_stat(path,&st) && (st.st_mode & _S_IFDIR);
#else
    struct stat st;  return !stat(path,&st)  && S_ISDIR(st.st_mode);
#endif
}

typedef struct { char *name; int isdir; } DirEnt;

static int de_cmp(const void *x, const void *y)
{
    const DirEnt *a=(const DirEnt*)x, *b=(const DirEnt*)y;
    if(a->isdir!=b->isdir) return b->isdir-a->isdir;
    return strcasecmp(a->name,b->name);
}
static int de_push(DirEnt **v, int *n, int *cap, const char *nm, int isdir)
{
    if(*n==*cap){
        int c=*cap? *cap*2 : 32;
        DirEnt *q=(DirEnt*)realloc(*v,(size_t)c*sizeof(DirEnt));
        if(!q) return 1;
        *v=q; *cap=c;
    }
    (*v)[*n].name=strdup(nm);
    if(!(*v)[*n].name) return 1;
    (*v)[(*n)++].isdir=isdir;
    return 0;
}
/* sorted subfolders-first: readdir order is unspecified and extraction output must be deterministic */
static int dir_read(const char *path, DirEnt **out)
{
    DirEnt *v=NULL; int n=0, cap=0;
    *out=NULL;
    if(!path) return 0;
#ifdef _WIN32
    char pat[1400]; snprintf(pat,sizeof(pat),"%s%c*",path,SEP);
    struct _finddata_t fd; intptr_t h=_findfirst(pat,&fd);
    if(h==-1) return 0;
    do{
        if(fd.name[0]=='.' && (!fd.name[1] || (fd.name[1]=='.' && !fd.name[2]))) continue;
        if(de_push(&v,&n,&cap,fd.name,(fd.attrib & _A_SUBDIR)!=0)) break;
    } while(_findnext(h,&fd)==0);
    _findclose(h);
#else
    DIR *dp=opendir(path);
    if(!dp) return 0;
    for(struct dirent *de; (de=readdir(dp))!=NULL; ){
        if(de->d_name[0]=='.' && (!de->d_name[1] || (de->d_name[1]=='.' && !de->d_name[2]))) continue;
        char full[1400]; snprintf(full,sizeof(full),"%s%c%s",path,SEP,de->d_name);
        if(de_push(&v,&n,&cap,de->d_name,is_dir(full))) break;
    }
    closedir(dp);
#endif
    if(n) qsort(v,(size_t)n,sizeof(DirEnt),de_cmp);
    *out=v;
    return n;
}

static uint32_t rd32(const uint8_t *p, size_t o){
    return (uint32_t)p[o] | ((uint32_t)p[o+1]<<8) | ((uint32_t)p[o+2]<<16) | ((uint32_t)p[o+3]<<24);
}
static uint32_t rd32be(const uint8_t *p, size_t o){
    return ((uint32_t)p[o]<<24) | ((uint32_t)p[o+1]<<16) | ((uint32_t)p[o+2]<<8) | (uint32_t)p[o+3];
}
typedef uint32_t (*DareRd32)(const uint8_t*, size_t);

static void mkdir_p(const char *path){
    char t[1400]; snprintf(t,sizeof(t),"%s",path);
    for(char *q=t+1; *q; q++) if(*q=='/'||*q=='\\'){ char c=*q; *q=0; MKDIR(t); *q=c; }
    MKDIR(t);
}
static uint8_t* load_file(const char *path, long *n){
    FILE *f=fopen(path,"rb"); if(!f) return NULL;
    fseek(f,0,SEEK_END); long sz=ftell(f); fseek(f,0,SEEK_SET);
    if(sz<=0){ fclose(f); return NULL; }
    uint8_t *d=(uint8_t*)malloc((size_t)sz);
    if(!d || fread(d,1,(size_t)sz,f)!=(size_t)sz){ free(d); fclose(f); return NULL; }
    fclose(f); *n=sz; return d;
}

/* the descriptor stride is not in the header: take the one whose base chain ascends and whose names
 * are printable. Bounds are 64-bit: this runs before the endianness is known, and long is 32-bit on MSVC. */
static int desc_stride_of(const uint8_t *d, long n, uint32_t descOff, uint32_t count, DareRd32 rd,
                          int *nameoff){
    /* Pandora Tomorrow's console descriptor is 0x38 with the name at +0x18; tried last so every other
     * dialect keeps its stride */
    static const struct { int st, no; } cand[]={{0x34,0x10},{0x30,0x10},{0x38,0x18}};
    if(!count || count>4096 || n<0) return 0;
    for(int c=0;c<3;c++){
        int st=cand[c].st, no=cand[c].no; uint32_t prev=0; int ok=1;
        if((uint64_t)descOff+(uint64_t)count*(uint64_t)st>(uint64_t)n) continue;
        for(uint32_t m=0;m<count && ok;m++){
            size_t o=descOff+(size_t)m*st;
            uint32_t base=rd(d,o+0x08);
            if(base<=prev || (uint64_t)base>=(uint64_t)n) ok=0; else prev=base;
            char ch=(char)d[o+no];
            if(!((ch>='A'&&ch<='Z')||(ch>='a'&&ch<='z')||(ch>='0'&&ch<='9')||ch=='_')) ok=0;
        }
        if(ok){ if(nameoff) *nameoff=no; return st; }
    }
    return 0;
}
static void safe_name(const char *in, char *out, size_t cap){
    size_t j=0; for(size_t i=0; in[i] && j+1<cap; i++){
        char c=in[i];
        out[j++] = (c=='\\'||c=='/'||c==':'||c=='*'||c=='?'||c=='"'||c=='<'||c=='>'||c=='|')?'_':c; }
    out[j]=0;
}

enum {
    PF_DESC_MEASURE = 1 << 0,   /* descriptor stride is not a constant of the dialect */
    PF_S4_MULTI     = 1 << 1,   /* §4 is N sub-blocks with every header at the front */
    PF_EXT_BY_NAME  = 1 << 2,   /* the record names its own container; the suffix decides storage */
    PF_RATE_PITCH   = 1 << 3,   /* playback rate = freq x the package's 16.16 §1 +0x10 pitch */
    PF_CH_FROM_RATE = 1 << 4,   /* no channel field: (byterate + freq) / (freq * 2) */
    PF_EVT_COUNTED  = 1 << 5,   /* §1 +0x04 is a member count and only 1 makes +0x08 a §2 index;
                                 * bit 31 of that index points into the fix bank (SC1) */
    PF_HDR_SCDA     = 1 << 6,   /* block header 0x2c: §3 at +0x14, region at +0x1c, §3 size at +0x28 */
    PF_BE           = 1 << 7,   /* the index is big-endian (Xbox 360, PS3); payloads keep their own */
    PF_EXT_BY_S4    = 1 << 8,   /* with PF_EXT_BY_NAME: the §4 pairing decides storage, not the suffix */
    PF_MTT_WHOLE    = 1 << 9,   /* a MultiTrack record's stream is its whole named file, offset 0 */
    PF_EVT_IDNAME   = 1 << 10,  /* no UAX names this title's events: a fired record carries its event's
                                 * Id as "ev_XXXXXXXX", so extraction still says what plays it */
    PF_C8_IMA       = 1 << 11,  /* codec-8 framing around a plain IMA kernel (codec8.c) */
    PF_MUS_TRACK    = 1 << 13,  /* a MultiTrack (eType 6) plays a layered track of a mus_*.SS2, found by
                                 * its layer count (+0x20) and data size (+0x2C) -- Double Agent v2 Xbox */
    PF_S3_COUNTED   = 1 << 12   /* a node's member count is in its record -- +0x18 for SWITCH / RANDOM,
                                 * +0x28 for SEQUENCE / THEME -- and the span only clips it (Chaos Theory PC) */
};

/* the two block-header shapes swap §3 and the data region; both put the region right after §3, which
 * is how expand_bank tells them apart */
static void blk_sections(const uint8_t *blk, unsigned flags, DareRd32 rd,
                         uint32_t *s3Off, uint32_t *s3Size, uint32_t *s4Off, uint32_t *gap)
{
    /* +0x24 sizes a section between §3 and the data: only Chaos Theory's PS3 port has one */
    if(flags & PF_HDR_SCDA){ *s3Off=rd(blk,0x14); *s4Off=rd(blk,0x1C); *s3Size=rd(blk,0x28);
                             *gap=rd(blk,0x24); }
    else                   { *s4Off=rd(blk,0x14); *s3Off=rd(blk,0x1C); *s3Size=rd(blk,0x20);
                             *gap=0; }
}

/* word 0 is DARE's version stamp: it names the engine build, never the title (Pandora Tomorrow
 * shipped on SC1's build, DA online on offline's), so the bank names decide */
typedef enum { GF_NONE = 0, GF_SC1, GF_SCCT, GF_SCDA, GF_SCE } DareFamily;

typedef struct { uint32_t magic; uint8_t family; const char *title; } DareGameId;
/* Double Agent shipped on three DARE majors, so each build needs its own row, not a platform test */
static const DareGameId g_games[] = {
    { 7u,          GF_SC1,  "Splinter Cell / Pandora Tomorrow" },
    { 0x0012000cu, GF_SCE,  "Splinter Cell Essentials" },    /* PSP only; no twin on any platform */
    { 0x00120012u, GF_SCCT, "Splinter Cell: Chaos Theory" },   /* PC and Xbox */
    { 0x00130001u, GF_SCCT, "Splinter Cell: Chaos Theory" },   /* GameCube, PS2 and 3DS */
    { 0x00160002u, GF_SCDA, "Splinter Cell: Double Agent" },   /* Xbox, GameCube and PS2 */
    { 0x00180006u, GF_SCDA, "Splinter Cell: Double Agent" },   /* PC and Xbox 360, both branches */
    { 0x00180007u, GF_SCDA, "Splinter Cell: Double Agent" },   /* Wii: the last-gen game, one minor above the next-gen one */
    { 0x00190005u, GF_SCDA, "Splinter Cell: Double Agent" },   /* PS3, both branches */
    { 0x001d0000u, GF_SC1,  "Splinter Cell HD Trilogy" }       /* the PS3 ports of SC1, SCPT and SCCT */
};

static const DareGameId* game_of(uint32_t ver){
    for(size_t i=0;i<sizeof(g_games)/sizeof(g_games[0]);i++)
        if(g_games[i].magic==ver) return &g_games[i];
    return NULL;
}

typedef struct {
    const char *name;
    uint32_t    magic;          /* container word 0 */
    char        plat;           /* the extension's last char, 0 = every platform on this build */
    int         desc_stride;    /* used unless PF_DESC_MEASURE */
    long        s2_stride, s2_alt;
    unsigned    flags;
    int o_size, o_data, o_intro, o_body, o_rate, o_brate, o_ch, o_codec, o_name;
    int         o_loop;         /* §2 offset of the loop flag; loop_mask picks its bit out */
    uint32_t    loop_mask;
    int         o_s4tag;        /* §2 offset of the §4 region tag; 0 = use s4_class1 instead */
    unsigned    s4_class1;      /* bitmask of codec ids whose data lives in the tag-1 §4 region */
    uint8_t     kind[8];        /* dialect codec id -> DK_* */
    /* the §3 layer; o_s3off 0 = not decoded. The eType numbering differs per DARE build, hence a table */
    int         o_s3off;        /* §2 offset of the record's §3 node offset */
    uint8_t     nkind[16];      /* dialect eType -> NK_* */
    /* et-13 MultiTrack names its container through an embedded _tdstStreamSourceTool (name at +0x34);
     * PS2 fills the tool's own offset / size, PC the record's generic pair, so 0 = the generic ones */
    int         o_mtt_off;      /* §2 offset of the stream's offset in its container; 0 -> o_data */
    int         o_mtt_size;     /* §2 offset of the stream's byte count;             0 -> o_size */
    /* _tdstThemePart on disk: 0x30 on the PS2 build, 0x34 on retail PC, the duration rLength one
     * word later on PC with it. 0 takes PC's pair. */
    int         s3_theme_stride;
    int         s3_theme_valoff;
    /* the three the PSP build moved; 0 keeps SC1's */
    int         o_silence;      /* §2 offset of a SILENCE's 16.16 duration;  0 -> +0x1C */
    int         o_mtt_name;     /* §2 offset of a MultiTrack's szFileName;   0 -> +0x34 */
    int         s3_random_stride; /* a RANDOM member's width;               0 -> 12 */
    /* PF_S3_COUNTED's count words: SEQUENCE / THEME, SWITCH / RANDOM (0 -> CT's +0x28 / +0x18) */
    int         o_cnt_seq, o_cnt_sw;
    uint8_t     name_samples_only;  /* only a SAMPLE's and a MultiTrack's +o_name is a §3 name (DA: a THEME's is not) */
    uint8_t     float_times;        /* a SILENCE's length and a THEME part's duration are floats (DA) */
} DareProfile;
static uint32_t f2fx(uint32_t raw){ float f; memcpy(&f,&raw,4); return (uint32_t)(int32_t)(f*65536.0f); }

/* o_intro / o_body are the record's two data slots and o_loop the flag that predicts the second;
 * both Xbox dialects pack that flag as a bit inside a wider word */
static const DareProfile g_profiles[] = {
    /* the PSP numbering with explicit member counts; §3 interleaves the container names, so a span
     * alone would read names as members */
    { "SCCT PC", 0x00120012u, '0', 0, 0x60, 0, PF_DESC_MEASURE | PF_S4_MULTI | PF_EVT_COUNTED | PF_S3_COUNTED,
      0x08, 0x10, 0x30, 0x38, 0x44, 0, 0x4C, 0x50, 0x54, 0x28, 1, 0, (1u<<3)|(1u<<4),
      { DK_PCM, DK_PCM, DK_NONE, DK_UBI_V, DK_VORBIS, DK_NONE, DK_NONE, DK_NONE },
      0x0C, { NK_NONE, NK_NONE, NK_SEQUENCE, NK_SWITCH, NK_RANDOM, NK_THEME, NK_NONE, NK_ROUTER,
              NK_SILENCE, NK_NONE, NK_NONE, NK_NONE, NK_NONE, NK_NONE, NK_NONE, NK_NONE },
      0, 0, 20, 0x10, 0x18, 0, 16 },
    /* the same authored content as SCCT PC in a repacked 0x4C record; no Vorbis exists on Xbox
     * and codec 0 is IMA, not PCM */
    { "SCCT Xbox", 0x00120012u, '2', 0, 0x4C, 0, PF_DESC_MEASURE | PF_S4_MULTI,
      0x08, 0x10, 0x1C, 0x24, 0x30, 0x2C, 0x38, 0x3C, 0x40, 0x18, 0x400, 0, (1u<<3),
      { DK_XBOX_IMA, DK_XBOX_IMA, DK_NONE, DK_UBI_V, DK_NONE, DK_NONE, DK_NONE, DK_NONE } },
    /* the Xbox record shifted +0x10 from +0x1C on, but the loop flag is +0x28 bit 0; codec 0 is DSP */
    { "SCCT GameCube", 0x00130001u, '3', 0, 0x54, 0,
      PF_DESC_MEASURE | PF_S4_MULTI | PF_BE,
      0x08, 0x10, 0x2C, 0x34, 0x40, 0x3C, 0x48, 0x4C, 0x50, 0x28, 1, 0, (1u<<3),
      { DK_DSP, DK_NONE, DK_NONE, DK_UBI_V, DK_VORBIS, DK_NONE, DK_NONE, DK_NONE } },
    /* the Xbox record verbatim, little-endian, loop bit +0x18 bit 4; codec 0 is a CWAV container, carved */
    { "SCCT 3DS", 0x00130001u, '5', 0, 0x4C, 0,
      PF_DESC_MEASURE | PF_S4_MULTI,
      0x08, 0x10, 0x1C, 0x24, 0x30, 0x2C, 0x38, 0x3C, 0x40, 0x18, 0x10, 0, (1u<<3),
      { DK_CWAV, DK_CWAV, DK_NONE, DK_UBI_V, DK_NONE, DK_NONE, DK_NONE, DK_NONE } },
    /* SCCT Xbox's record with 12 more bytes, and Chaos Theory's node numbering with float times; the
     * MultiTrack (6) is a stream leaf over its mus_*.SS2 track */
    { "SCDA v2 Xbox", 0x00160002u, '2', 0, 0x58, 0,
      PF_DESC_MEASURE | PF_S4_MULTI | PF_HDR_SCDA | PF_EVT_COUNTED | PF_S3_COUNTED | PF_MUS_TRACK,
      /* codec 1 lives in the tag-1 region with type-5: its §4 offsets run there (x01_coop_ice_d) */
      0x08, 0x10, 0x28, 0x30, 0x3C, 0x38, 0x44, 0x48, 0x4C, 0x20, 0x400, 0, (1u<<1)|(1u<<3),
      /* codec 1 is 16-bit PCM, not IMA: bytes = frames x 2 on all four */
      { DK_XBOX_IMA, DK_PCM, DK_NONE, DK_UBI_V, DK_NONE, DK_NONE, DK_NONE, DK_NONE },
      0x0C, { NK_NONE, NK_NONE, NK_SEQUENCE, NK_SWITCH, NK_RANDOM, NK_THEME, NK_STREAMREF, NK_ROUTER,
              NK_SILENCE, NK_NONE, NK_NONE, NK_NONE, NK_NONE, NK_NONE, NK_NONE, NK_NONE },
      0, 0, 16, 0x0C, 0x1C, 0, 12, 0x2C, 0x1C, 1, 1 },
    /* the Xbox record shifted +0x14 from +0x28 on, but the loop flag is +0x30 bit 0 */
    { "SCDA v2 GameCube", 0x00160002u, '3', 0, 0x6C, 0,
      PF_DESC_MEASURE | PF_S4_MULTI | PF_HDR_SCDA | PF_BE,
      0x08, 0x10, 0x3C, 0x44, 0x50, 0x4C, 0x58, 0x5C, 0x60, 0x30, 1, 0, (1u<<3),
      { DK_DSP, DK_PCM, DK_NONE, DK_UBI_V, DK_VORBIS, DK_NONE, DK_NONE, DK_NONE } },
    /* the same last-gen game as the GameCube row, one DARE minor up and on one disc instead of two;
     * the record is identical field for field */
    { "SCDA v2 Wii", 0x00180007u, '7', 0, 0x6C, 0,
      PF_DESC_MEASURE | PF_S4_MULTI | PF_HDR_SCDA | PF_BE,
      0x08, 0x10, 0x3C, 0x44, 0x50, 0x4C, 0x58, 0x5C, 0x60, 0x30, 1, 0, (1u<<3),
      { DK_DSP, DK_PCM, DK_NONE, DK_UBI_V, DK_VORBIS, DK_NONE, DK_NONE, DK_NONE } },
    /* codec 0 and 1 are both 16-bit PCM but live in different §4 regions, so the region tag is
     * read from the record at +0x34 rather than inferred */
    { "SCDA offline PC", 0x00180006u, '0', 0, 0x7C, 0,
      PF_DESC_MEASURE | PF_S4_MULTI | PF_HDR_SCDA,
      0x08, 0x10, 0x40, 0x48, 0x54, 0x50, 0x5C, 0x60, 0x64, 0x30, 1, 0x34, 0,
      { DK_PCM, DK_PCM, DK_NONE, DK_UBI_V, DK_NONE, DK_NONE, DK_NONE, DK_NONE } },
    /* offline's record minus its trailing word, and its region tag; Ogg replaces type-5 */
    { "SCDA online PC", 0x00180006u, '0', 0, 0x78, 0,
      PF_DESC_MEASURE | PF_S4_MULTI | PF_HDR_SCDA,
      0x08, 0x10, 0x40, 0x48, 0x54, 0x50, 0x5C, 0x60, 0x64, 0x30, 1, 0x34, 0,
      { DK_PCM, DK_PCM, DK_NONE, DK_NONE, DK_VORBIS, DK_NONE, DK_NONE, DK_NONE } },
    /* offline's record head, big-endian; codec 0 is raw XMA2 and 5 a self-describing XMA1, no ADPCM */
    { "SCDA 360", 0x00180006u, '4', 0, 0x78, 0,
      PF_DESC_MEASURE | PF_S4_MULTI | PF_HDR_SCDA | PF_BE,
      0x08, 0x10, 0x40, 0x48, 0x54, 0x50, 0x5C, 0x60, 0x64, 0x34, 1, 0, (1u<<1)|(1u<<5),
      { DK_XMA2, DK_PCM, DK_NONE, DK_NONE, DK_NONE, DK_XMA1, DK_NONE, DK_NONE } },
    /* the one row both Double Agent branches share unchanged; this record has no "bits" column */
    { "SCDA PS3", 0x00190005u, '6', 0, 0x70, 0,
      PF_DESC_MEASURE | PF_S4_MULTI | PF_HDR_SCDA | PF_BE,
      0x08, 0x10, 0x48, 0x50, 0x40, 0x44, 0x3C, 0x5C, 0x58, 0x30, 1, 0x2C, 0,
      { DK_NONE, DK_PCM, DK_PSADPCM, DK_UBI_V, DK_NONE, DK_NONE, DK_NONE, DK_ATRAC3 } },
    /* one row for the HD Trilogy's three PS3 ports; codec 6 is bare PS-ADPCM */
    { "HD Trilogy PS3", 0x001d0000u, '6', 0, 0x80, 0,
      PF_DESC_MEASURE | PF_S4_MULTI | PF_HDR_SCDA | PF_BE,
      0x08, 0x10, 0x54, 0x5C, 0x4C, 0x50, 0x44, 0x68, 0x64, 0x34, 1, 0, (1u<<1),
      { DK_NONE, DK_PCM, DK_NONE, DK_UBI_V, DK_VORBIS, DK_NONE, DK_PSADPCM, DK_ATRAC3 } },
    /* SCCT PC's offsets, but the record names its container like SC1 and §4 decides storage. SC1's
     * eType enum with its gaps closed; a 16-byte RANDOM member, a 20-byte THEME part (rLength +0x10) */
    { "SCE PSP", 0x0012000cu, '4', 0, 0x84, 0,
      PF_DESC_MEASURE | PF_S4_MULTI | PF_EXT_BY_NAME | PF_EXT_BY_S4 | PF_EVT_COUNTED
      | PF_MTT_WHOLE | PF_EVT_IDNAME | PF_C8_IMA,
      0x08, 0x10, 0x30, 0x38, 0x44, 0x40, 0x4C, 0x50, 0x54, 0x28, 1, 0, 0,
      { DK_PSADPCM, DK_PCM, DK_ADPCM8, DK_NONE, DK_NONE, DK_NONE, DK_NONE, DK_NONE },
      0x0C, { NK_NONE, NK_NONE, NK_SEQUENCE, NK_SWITCH, NK_RANDOM, NK_THEME, NK_STREAMREF, NK_ROUTER,
              NK_SILENCE, NK_NONE, NK_NONE, NK_NONE, NK_NONE, NK_NONE, NK_NONE, NK_NONE },
      0, 0x60, 20, 0x10, 0x18, 0x30, 16 },
    /* _tdstBlockResourceDisk with +0x24..+0x44 rearranged; explicit channels, codec 1 bare PS-ADPCM.
     * o_loop stays on the loop length: no PS2 record uses the slots (PS-ADPCM loops itself) */
    { "SC1 PS2", 7u, '1', 0, 0x70, 0,
      PF_DESC_MEASURE | PF_EXT_BY_NAME | PF_EXT_BY_S4 | PF_RATE_PITCH | PF_EVT_COUNTED,
      0x0C, 0x14, 0x34, 0x3C, 0x28, 0x30, 0x24, 0x6C, 0x44, 0x40, 1, 0, (1u<<2)|(1u<<4),
      { DK_NONE, DK_PSADPCM, DK_NONE, DK_NONE, DK_UBI_V, DK_NONE, DK_NONE, DK_NONE },
      0x10, { NK_NONE, NK_NONE, NK_NONE, NK_NONE, NK_SEQUENCE, NK_NONE, NK_NONE, NK_NONE,
              NK_SWITCH, NK_NONE, NK_RANDOM, NK_NONE, NK_THEME, NK_STREAMREF, NK_ROUTER, NK_SILENCE },
      0x5C, 0x64, 48, 0x18 },
    /* the Xbox 0x78 stride, not its record: +0x2c..+0x3c sits 4 bytes lower; codec 1 is DSP */
    { "SC1 GameCube", 7u, '3', 0, 0x78, 0,
      PF_DESC_MEASURE | PF_BE | PF_EXT_BY_NAME | PF_EXT_BY_S4 | PF_RATE_PITCH | PF_CH_FROM_RATE
      | PF_EVT_COUNTED,
      0x0C, 0x14, 0x2C, 0x34, 0x44, 0x40, 0, 0x4C, 0x50, 0x28, 1, 0, (1u<<2)|(1u<<4),
      { DK_NONE, DK_DSP, DK_NONE, DK_NONE, DK_UBI_V, DK_NONE, DK_NONE, DK_NONE } },
    /* Xbox's 0x78 record opens with PC's first 0x50 bytes, so eType and the §3 offset serve both */
    { "SC1", 7u, 0, 0x30, 0x80, 0x78,
      PF_EXT_BY_NAME | PF_RATE_PITCH | PF_CH_FROM_RATE | PF_EVT_COUNTED,
      0x0C, 0x14, 0x30, 0x38, 0x44, 0x40, 0, 0x4C, 0x50, 0x2C, 1, 0, (1u<<2)|(1u<<4),
      { DK_NONE, DK_PCM, DK_ADPCM8, DK_NONE, DK_UBI_V, DK_NONE, DK_NONE, DK_NONE },
      /* et15 is a timed silence with no §3 node of its own: s3_scan skips
       * it, so its +0x10 does not bound a neighbor's member span either */
      0x10, { NK_NONE, NK_NONE, NK_NONE, NK_NONE, NK_SEQUENCE, NK_NONE, NK_NONE, NK_NONE,
              NK_SWITCH, NK_NONE, NK_RANDOM, NK_NONE, NK_THEME, NK_STREAMREF, NK_ROUTER, NK_SILENCE } }
};

/* the extension's last char; 4 is Xbox 360 on Double Agent and PSP on Essentials */
static char plat_of(const char *path){
    size_t n=strlen(path);
    return (n>=4 && path[n-4]=='.') ? path[n-1] : 0;
}
static const char* platform_of(const char *path, int family){
    switch(plat_of(path)){
        case '0': return "PC";
        case '1': return "PS2";
        case '2': return "Xbox";
        case '3': return "GameCube";
        case '7': return "Wii";
        case '4': return family==GF_SCDA ? "Xbox 360" : "PSP";
        case '5': return "3DS";
        case '6': return "PS3";
    }
    return "";
}
static int any_bank_has(const char *const *marks, int nmarks,
                        const char names[][33], uint32_t count){
    for(uint32_t m=0;m<count;m++)
        for(int k=0;k<nmarks;k++)
            if(strstr(names[m],marks[k])) return 1;
    return 0;
}

static long align4(long n){ return (n+3)&~3L; }

/* matched against the bank's own region tags rather than by position, so the assignment survives
 * a reorder (maps.c s4_classtag) -- SCDA lists its two regions tag 1 first, SCDA v2 Xbox tag 0 */
static int s4_region_of(uint32_t want, const uint32_t *tag, int G){
    if(G<=1) return 0;
    for(int g=0;g<G;g++) if(tag[g]==want) return g;
    return 0;
}
/* SC1 plays a voice at freq scaled by its package's 16.16 pitch (§1 +0x10); an ambiguous package
 * plays at 1.0 */
static int pkg_rate(const uint8_t *s1, uint32_t grpCnt, long s1s, uint32_t Id, uint32_t freq,
                    DareRd32 rd){
    uint32_t pkg=Id>>16, pv=0; int amb=0;
    for(uint32_t g=0; g<grpCnt; g++){
        const uint8_t *ev=s1+(size_t)g*s1s;
        if((rd(ev,0)>>16)==pkg){ uint32_t v=rd(ev,0x10);
            if(v){ if(!pv) pv=v; else if(v!=pv) amb=1; } }
    }
    uint32_t pit=(pv && !amb)? pv : 0x10000u;
    long long r=((long long)freq*pit)/65536;
    return (int)(r>0? r : (freq? (long long)freq : 22050));
}
static int name_is_external(const char *nm){
    size_t L=strlen(nm);
    if(L<4) return 0;
    const char *e=nm+L-4;
    return !strcasecmp(e,".ss0")||!strcasecmp(e,".ls0")||!strcasecmp(e,".ss2")||!strcasecmp(e,".ls2");
}

typedef struct {
    uint8_t  kind, own, expanded, ok;
    int      parent, arch;
    int      kid0, kidn;            /* archive/bank: a run in nd[]; group and node: a run in gl[] */
    const char *name;
    uint32_t base, manif, nextbase, grpCnt, resCnt;   /* bank */
    int      leaf0, leafn;          /* bank: leaves in record order; group: the same as a run in gl[] */
    int      node0, noden;          /* bank: the DN_NODE run in nd[], in record order */
    uint32_t rec, id, etype, codec, ch, rate, frames, size, off, pkg;   /* leaf, node */
    uint32_t loop_start, loop_frames;
    uint8_t  ck;                    /* DK_*: the codec id resolved through the profile */
    uint8_t  nk;                    /* NK_*: a node's kind through the profile */
    uint8_t  fix;                   /* bank: descriptor type 1, the shared bank §1 refs reach by bit 31 */
    uint16_t seq, nsame;            /* leaf: which of the bank's nsame leaves sharing its fname this is */
    uint32_t silence;               /* NK_SILENCE: +0x1c, 16.16 seconds */
    uint32_t ubsplit;               /* CT / DA type-5 with an intro and a body: the intro slot's bytes -- two streams */
    int32_t  layvol[4];             /* DK_STREAM: the §3 descriptor's per-layer 16.16 dB words (3 on SC1, 4 on DA) */
    uint8_t  layers;                /* DK_STREAM: rows the §3 descriptor holds (3 on SC1), 0 unknown */
    uint8_t  unreached;             /* leaf, node: no event reaches it (its name was made up from what it plays) */
    const char *ev_stop, *ev_go;    /* event: its Stop / Go targets' names */
    const char *ev_stop_ref;        /* event: a cross-bank Stop's literal target, when ev_stop is its namesake instead */
    int      ev_res, ev_stopi, ev_goi;   /* event: the §2 record a Play plays, the §1 indices it stops / starts; -1 none */
    uint8_t  ev_xstop, ev_xgo;      /* event: the target is in the fix bank */
    uint8_t  ev_xdone;              /* event: its fix-bank targets have been named (xev_resolve) */
    int      ev0, evn;              /* bank: its DN_EVENT run in nd[], in §1 order */
    int      inlined;
    long     inl_abs;               /* absolute offset of an inline body in d, -1 if unresolved */
    char    *dir;                   /* DN_FOLDER: its own full path */
    char    *cont;                  /* external container file name, NULL if the record names none */
    char    *rname;                 /* PF_EXT_BY_NAME: the record's own name, inline ones included */
    char    *fname;                 /* DareNode.file: rname inline, the container's stem external */
} Node;

/* one open container's dialect-specific state; a folder root holds one per archive under it */
typedef struct {
    const DareProfile *p;
    DareRd32  rd;                   /* PF_BE picks the big-endian reader for the whole index */
    uint8_t  *d; long n;
    uint32_t  descOff, count;
    int       dstride, dname;       /* the descriptor's stride and where the bank name sits in it */
    char      cdir[1200];           /* the container's own folder: where its externals live */
    char      game[96];             /* "<title> (<platform>)", never empty */
    char      path[1400];
    int       bad;                  /* open failed once; do not report it again */
} Arch;

struct DareTree {
    Arch     *ar; int na, acap;
    DareUax  *ux;
    Node     *nd; int nn, ncap;
    int      *gl; int gn, gcap;
    uint32_t *gv;                   /* parallel to gl: a child's element value in its parent (dare_tree_child_values) */
    char      ecname[1400];         /* records cluster by container, so one slot removes the
                                     * per-record reload of a 40 MB file */
    uint8_t  *ecbuf; long ecn;
    char    **syn; int nsyn, syncap;   /* names the tree composed itself */
};
static Arch* arch_of(DareTree *t, int node){ return &t->ar[t->nd[node].arch]; }
static int   arch_load(Arch *a);
/* the image is droppable: a folder walk frees each container's bytes once it is done with it and
 * anything that needs them again reloads. Node offsets outlive the image, so nothing re-parses. */
static void  arch_drop(Arch *a){ free(a->d); a->d=NULL; }

/* SCDA names a record's §4 region in the record (its two PCM codecs share a class); the rest take
 * it from the codec class */
static uint32_t s4_want(const Arch *a, const uint8_t *r);
static int s3_scan(Arch *a, uint32_t base, DareS3 *out);
/* evpkg (may be NULL) rides along: the package of the event a name came from */
static void evname_flow(const DareS3 *cs, const char **evname, uint32_t *evpkg, uint32_t resCnt)
{
    for(int more=1, pass=0; more && pass<16; pass++){
        more=0;
        for(int j=0;j<cs->nnode;j++){
            const char *nm=evname[cs->node[j].rec];
            if(!nm) continue;
            for(int k=0;k<cs->node[j].members;k++){
                uint32_t tg=cs->mem[cs->node[j].member0+k].target;
                if(tg<resCnt && !evname[tg]){ evname[tg]=nm; if(evpkg) evpkg[tg]=evpkg[cs->node[j].rec]; more=1; }
            }
        }
    }
}

/* the game resolves stream names case-insensitively (Essentials spells Music_TVS.SS4 two ways), so a
 * case-sensitive filesystem needs this fallback */
#ifndef _WIN32
#include <dirent.h>
#include <strings.h>
static uint8_t* load_file_ci(const char *path, long *n){
    const char *s1=strrchr(path,'/'), *s2=strrchr(path,'\\');
    const char *slash = s1>s2? s1 : s2;
    char dir[1300]; const char *base;
    if(slash){ size_t L=(size_t)(slash-path); if(L>=sizeof dir) return NULL;
               memcpy(dir,path,L); dir[L]=0; base=slash+1; }
    else { snprintf(dir,sizeof dir,"."); base=path; }
    DIR *dp=opendir(dir[0]? dir : "/"); if(!dp) return NULL;
    struct dirent *de; char hit[1600]; hit[0]=0;
    while((de=readdir(dp))){
        if(!strcasecmp(de->d_name,base)){ snprintf(hit,sizeof hit,"%s/%s",dir,de->d_name); break; }
    }
    closedir(dp);
    return hit[0]? load_file(hit,n) : NULL;
}
#endif
static const uint8_t* ext_get(DareTree *t, const char *path, long *n){
    if(t->ecbuf && !strcmp(t->ecname,path)){ *n=t->ecn; return t->ecbuf; }
    free(t->ecbuf); t->ecbuf=NULL; t->ecn=0;
    t->ecbuf=load_file(path,&t->ecn);
#ifndef _WIN32
    if(!t->ecbuf) t->ecbuf=load_file_ci(path,&t->ecn);
#endif
    if(!t->ecbuf){ t->ecname[0]=0; return NULL; }
    snprintf(t->ecname,sizeof(t->ecname),"%s",path);
    *n=t->ecn; return t->ecbuf;
}
static void ext_drop(DareTree *t){ free(t->ecbuf); t->ecbuf=NULL; t->ecn=0; t->ecname[0]=0; }

static int nd_new(DareTree *t, int kind, int parent){
    if(t->nn==t->ncap){
        int c=t->ncap? t->ncap*2 : 256;
        Node *p=(Node*)realloc(t->nd,(size_t)c*sizeof(Node));
        if(!p) return -1;
        t->nd=p; t->ncap=c;
    }
    Node *e=&t->nd[t->nn]; memset(e,0,sizeof *e);
    e->kind=(uint8_t)kind; e->parent=parent; e->inl_abs=-1; e->name="";
    e->arch = parent>=0? t->nd[parent].arch : 0;
    return t->nn++;
}
static int ar_new(DareTree *t){
    if(t->na==t->acap){
        int c=t->acap? t->acap*2 : 8;
        Arch *p=(Arch*)realloc(t->ar,(size_t)c*sizeof(Arch));
        if(!p) return -1;
        t->ar=p; t->acap=c;
    }
    memset(&t->ar[t->na],0,sizeof(Arch));
    return t->na++;
}
static int gl_push_v(DareTree *t, int v, uint32_t val){
    if(t->gn==t->gcap){
        int c=t->gcap? t->gcap*2 : 256;
        int *p=(int*)realloc(t->gl,(size_t)c*sizeof(int));
        if(!p) return -1;
        t->gl=p;
        uint32_t *q=(uint32_t*)realloc(t->gv,(size_t)c*sizeof(uint32_t));
        if(!q) return -1;
        t->gv=q; t->gcap=c;
    }
    t->gv[t->gn]=val; t->gl[t->gn++]=v; return 0;
}
static int gl_push(DareTree *t, int v){ return gl_push_v(t,v,0xFFFFFFFFu); }
/* qsort has no context argument; nd[] is stable while a bank is being expanded */
static const Node *g_sort_nd;
static int fname_cmp(const void *x, const void *y)
{
    int i=*(const int*)x, j=*(const int*)y;
    const char *a=g_sort_nd[i].fname, *b=g_sort_nd[j].fname;
    int r = (a && b)? strcasecmp(a,b) : (a? -1 : (b? 1 : 0));
    return r? r : (i<j? -1 : (i>j? 1 : 0));
}
static int bank_of(const DareTree *t, int node){
    while(node>=0 && t->nd[node].kind!=DN_BANK) node=t->nd[node].parent;
    return node;
}

/* .SM0/.LM2/.SM4/... -- a map directory; loose .SS0/.LS0 stream containers are not carved alone */
static int name_is_map(const char *nm)
{
    size_t L=strlen(nm);
    if(L<4) return 0;
    const char *e=nm+L-4;
    return e[0]=='.' && (e[1]=='S'||e[1]=='s'||e[1]=='L'||e[1]=='l')
        && (e[2]=='M'||e[2]=='m') && e[3]>='0' && e[3]<='9';
}

/* nothing is opened here: an archive node carries only its path until its own first expansion,
 * which is what keeps opening a Sounds folder from reading 500 MB of MAPS */
static void expand_folder(DareTree *t, int fn)
{
    if(t->nd[fn].expanded) return;
    t->nd[fn].expanded=1;
    DirEnt *v=NULL;
    int n=dir_read(t->nd[fn].dir,&v), first=-1, cnt=0, nc=0;
    for(int i=0;i<n;i++){
        if(!v[i].isdir && !name_is_map(v[i].name)) continue;
        int ai=-1;
        if(!v[i].isdir && (ai=ar_new(t))<0) break;
        int k=nd_new(t, v[i].isdir? DN_FOLDER : DN_ARCHIVE, fn);
        if(k<0) break;
        if(first<0) first=k;
        cnt++;
        t->nd[k].name=strdup(v[i].name); t->nd[k].own=1; t->nd[k].ok=1;
        char full[1400]; snprintf(full,sizeof(full),"%s%c%s",t->nd[fn].dir,SEP,v[i].name);
        if(v[i].isdir) t->nd[k].dir=strdup(full);
        else { t->nd[k].arch=ai; snprintf(t->ar[ai].path,sizeof(t->ar[ai].path),"%s",full); nc++; }
    }
    for(int i=0;i<n;i++) free(v[i].name);
    free(v);
    t->nd[fn].kid0=first<0?0:first; t->nd[fn].kidn=cnt;
    /* only a folder that holds containers says so: a donor tree is hundreds of empty leaves */
    if(nc) dare_log(DARE_LOG_INFO,"%s -- %d container%s\n",t->nd[fn].name,nc,nc==1?"":"s");
}

static void expand_archive(DareTree *t, int an)
{
    if(t->nd[an].expanded) return;
    t->nd[an].expanded=1;
    Arch *a=arch_of(t,an);
    int fresh=!a->p;
    if(arch_load(a)) return;
    if(fresh) dare_log(DARE_LOG_INFO,"%s -- %s, %u bank%s\n",
                       t->nd[an].name,a->game,a->count,a->count==1?"":"s");
    int first=-1, cnt=0;
    for(uint32_t m=0;m<a->count;m++){
        size_t doo=a->descOff+(size_t)m*a->dstride;
        uint32_t base=a->rd(a->d,doo+0x08), manif=a->rd(a->d,doo+0x0C);
        char raw[64]; int ci=0;
        for(; ci<a->dstride-a->dname && ci<63; ci++){ char c=(char)a->d[doo+a->dname+ci]; if(!c) break; raw[ci]=c; }
        raw[ci]=0;
        char bname[64]; safe_name(raw,bname,sizeof(bname));
        int b=nd_new(t,DN_BANK,an);
        if(b<0) break;
        if(first<0) first=b;
        cnt++;
        t->nd[b].name=strdup(bname); t->nd[b].own=1;
        t->nd[b].base=base; t->nd[b].manif=manif; t->nd[b].fix=a->rd(a->d,doo)==1;
        t->nd[b].nextbase=(m+1<a->count)? a->rd(a->d,a->descOff+(size_t)(m+1)*a->dstride+0x08)
                                        : (uint32_t)a->n;
        t->nd[b].ok = !((uint64_t)base>=(uint64_t)a->n
                        || (uint64_t)base+(uint64_t)manif>(uint64_t)a->n);
    }
    t->nd[an].kid0=first<0?0:first; t->nd[an].kidn=cnt;
}

/* events in a package: by the name after its verb (Play_X, Stop_X, StopGo_X -> X), then Play,
 * Stop, StopGo, the rest; an unnamed ev_<id> after every named one */
static DareTree *g_sort_tree;
static const char* ev_base(const char *nm, int *verb){
    const char *d=strchr(nm,'.'); const char *s= d? d+1 : nm;
    *verb=3;
    if(!strncmp(s,"ev_",3)){ *verb=7; return s; }
    if(!strncmp(s,"Play_",5))   { *verb=0; return s+5; }
    if(!strncmp(s,"Stop_",5))   { *verb=1; return s+5; }
    if(!strncmp(s,"StopGo_",7)) { *verb=2; return s+7; }
    /* a theme's volume cues, in the order they act: Init, then VolIn, then VolOut */
    if(!strncmp(s,"Init_",5))   { *verb=3; return s+5; }
    if(!strncmp(s,"VolIn_",6))  { *verb=4; return s+6; }
    if(!strncmp(s,"VolOut_",7)) { *verb=5; return s+7; }
    *verb=6;
    const char *u=strchr(s,'_'); return u? u+1 : s;
}
static int ev_order(const void *A, const void *B){
    const Node *x=&g_sort_tree->nd[*(const int*)A], *y=&g_sort_tree->nd[*(const int*)B];
    int vx,vy; const char *bx=ev_base(x->name,&vx), *by=ev_base(y->name,&vy);
    if((vx==7)!=(vy==7)) return vx==7? 1 : -1;
    int c=strcasecmp(bx,by); if(c) return c;
    if(vx!=vy) return vx<vy? -1 : 1;
    return x->rec<y->rec? -1 : x->rec>y->rec? 1 : 0;
}
static void expand_bank(DareTree *t, int b)
{
    if(t->nd[b].expanded) return;
    t->nd[b].expanded=1;
    if(!t->nd[b].ok) return;     /* the descriptor's base/manif range already failed */
    t->nd[b].ok=0;

    Arch *a=arch_of(t,b);
    if(arch_load(a)) return;
    const DareProfile *p=a->p;
    uint32_t base=t->nd[b].base, manif=t->nd[b].manif;
    const uint8_t *blk=a->d+base;
    uint32_t grpOff=a->rd(blk,0x04), grpCnt=a->rd(blk,0x08);
    uint32_t resOff=a->rd(blk,0x0C), resCnt=a->rd(blk,0x10);
    uint32_t s4Off, s3Off, s3Size, s3Gap;
    blk_sections(blk,p->flags,a->rd,&s3Off,&s3Size,&s4Off,&s3Gap);
    if(!resCnt) return;
    if(s3Off+s3Size+s3Gap!=s4Off){
        dare_log(DARE_LOG_ERR,"  %-18s skipped: §3 ends at 0x%x but the data region starts at 0x%x"
                 " -- not the %s block header\n",t->nd[b].name,s3Off+s3Size+s3Gap,s4Off,p->name);
        return;
    }
    long s1s = grpCnt? ((long)resOff-(long)grpOff)/(long)grpCnt : 0;
    long s2s = ((long)s3Off-(long)resOff)/(long)resCnt;
    if(s2s!=p->s2_stride && s2s!=p->s2_alt){
        char exp[32];
        if(p->s2_alt) snprintf(exp,sizeof exp,"0x%lx or 0x%lx",p->s2_stride,p->s2_alt);
        else          snprintf(exp,sizeof exp,"0x%lx",p->s2_stride);
        dare_log(DARE_LOG_ERR,"  %-18s skipped: resource stride measures %ld, %s expects %s\n",
                 t->nd[b].name,s2s,p->name,exp);
        return;
    }
    const uint8_t *s1=blk+grpOff, *s2=blk+resOff, *s3=blk+s3Off, *s4=blk+s4Off;
    long s4len=(long)manif-(long)s4Off;
    /* DARE_DUMP_SECTIONS=<dir>: dump this bank's raw §1-§4 and a meta line, for measuring an
     * undecoded dialect */
    {   const char *dd=getenv("DARE_DUMP_SECTIONS");
        if(dd && *dd){
            char fn[1500]; FILE *f;
            static const char *sec[4]={"s1","s2","s3","s4"};
            const uint8_t *sp[4]={s1,s2,s3,s4};
            long sl[4]={(long)resOff-(long)grpOff,(long)s3Off-(long)resOff,(long)s3Size,s4len};
            for(int k=0;k<4;k++){
                snprintf(fn,sizeof fn,"%s%c%s.%s",dd,SEP,t->nd[b].name,sec[k]);
                if(sl[k]>0 && (f=fopen(fn,"wb"))){ fwrite(sp[k],1,(size_t)sl[k],f); fclose(f); }
            }
            snprintf(fn,sizeof fn,"%s%c%s.meta",dd,SEP,t->nd[b].name);
            if((f=fopen(fn,"w"))){
                fprintf(f,"base=0x%x manif=0x%x grpOff=0x%x grpCnt=%u resOff=0x%x resCnt=%u s3Off=0x%x"
                          " s3Size=0x%x s4Off=0x%x s1stride=%ld s2stride=%ld dialect=%s be=%d\n",
                        base,manif,grpOff,grpCnt,resOff,resCnt,s3Off,s3Size,s4Off,s1s,s2s,p->name,
                        (p->flags & PF_BE)?1:0);
                fclose(f);
            }
        }
    }
    long datalen=(long)t->nd[b].nextbase-(long)(base+manif);

    /* §4: N sub-block headers at the front, then each one's pair table and region rows */
    int *psub=(int*)malloc(sizeof(int)*resCnt); long *poff=(long*)malloc(sizeof(long)*resCnt);
    const char **evname=(const char**)calloc(resCnt,sizeof(char*));
    /* Chaos Theory gives most Samples an Id with no package (high half 0): such a record files
     * under the package of the event its name came from */
    uint32_t *evpkg=(uint32_t*)malloc(sizeof(uint32_t)*(resCnt?resCnt:1));
    if(!psub||!poff||!evname||!evpkg){ free(psub); free(poff); free(evname); free(evpkg); return; }
    for(uint32_t i=0;i<resCnt;i++) evpkg[i]=0xFFFFFFFFu;
    long substart[16]; int nsub=0;
    for(uint32_t i=0;i<resCnt;i++){ psub[i]=-1; poff[i]=0; }
    if((p->flags & PF_S4_MULTI) && s4len>=20){
        int nb=(int)(a->rd(s4,4)/20); if(nb<0||nb>16) nb=0;
        long acc=0;
        for(int k=0;k<nb;k++){
            uint32_t ps=a->rd(s4,(size_t)k*20+4), cnt=a->rd(s4,(size_t)k*20+8),
                     pe=a->rd(s4,(size_t)k*20+12), g=a->rd(s4,(size_t)k*20+16);
            if((long)pe>s4len || ps+cnt*8!=pe) break;
            int r0=nsub; uint32_t tag[16];
            for(uint32_t r=0;r<g && nsub<16;r++){
                tag[nsub-r0]=a->rd(s4,pe+(size_t)r*16);
                substart[nsub++]=acc;
                acc += (long)a->rd(s4,pe+(size_t)r*16+4);
            }
            int G=nsub-r0;
            if(!G){ if(nsub>=16) break; tag[0]=0; substart[nsub++]=acc; G=1; }
            for(uint32_t j=0;j<cnt;j++){
                uint32_t idx=a->rd(s4,ps+(size_t)j*8)&0x3FFFFFFFu, off=a->rd(s4,ps+(size_t)j*8+4);
                if(idx<resCnt){
                    psub[idx]=r0+s4_region_of(s4_want(a,s2+(size_t)idx*(size_t)s2s),tag,G);
                    poff[idx]=(long)off;
                }
            }
        }
    } else if(!(p->flags & PF_S4_MULTI) && s4len>=12){
        /* one pair table, then the region descriptors; a record's region is its codec class */
        uint32_t cnt=a->rd(s4,8);
        long pe=20+(long)cnt*8, gap=(s4len-16)-pe;
        int G=(s4len>=36 && pe+16<=s4len && gap>=0 && gap%16==0)?(int)(gap/16)+1:1;
        if(G>16) G=16;
        /* G is 1 when the descriptors do not measure, and pe can then be past §4 -- a tag read
         * there runs off the image, and s4_region_of ignores tag at G == 1 anyway */
        uint32_t tag[16];
        for(int g=0;g<G;g++) tag[g]=(pe+(long)g*16+4<=s4len)? a->rd(s4,pe+(size_t)g*16) : 0;
        substart[0]=0;
        for(int g=1;g<G;g++) substart[g]=substart[g-1]+(long)a->rd(s4,pe+(size_t)(g-1)*16+4);
        nsub=G;
        for(uint32_t k=0;k<cnt && 20+(long)k*8+8<=s4len;k++){
            uint32_t idx=a->rd(s4,20+(size_t)k*8)&0x3FFFFFFFu, off=a->rd(s4,20+(size_t)k*8+4);
            if(idx>=resCnt) continue;
            psub[idx]=s4_region_of(s4_want(a,s2+(size_t)idx*(size_t)s2s),tag,G);
            poff[idx]=(long)off;
        }
    }
    /* a resource is named through the event that fires it (§1 +0x08), never by Id: SC1 reuses event Ids
     * on resources that are not the event's target */
    if((t->ux || (p->flags & PF_EVT_IDNAME)) && s1s>0) for(uint32_t g=0; g<grpCnt; g++){
        const uint8_t *e=s1+(size_t)g*s1s;
        uint32_t ref=a->rd(e,0x08);
        if(p->flags & PF_EVT_COUNTED){
            /* 2 and 4 are Stops (+0x08 a §1 index), 10 a volume block. Bit 31 marks a fix-bank index;
             * an LM0 tags every ref with bit 30 instead */
            if(a->rd(e,4)!=1) continue;
            if(t->nd[b].fix ? !(ref & 0xC0000000u) : (ref & 0x80000000u)) continue;
            ref&=0x3FFFFFFFu;
        }
        if(ref<resCnt && !evname[ref]){ evname[ref]=dare_uax_name(t->ux,a->rd(e,0)); if(evname[ref]) evpkg[ref]=a->rd(e,0)>>16; }
        if(ref<resCnt && !evname[ref] && (p->flags & PF_EVT_IDNAME)){
            /* the Id is what a port maps onto its own UAX, so it is the name when none exists */
            char nm[16]; snprintf(nm,sizeof nm,"ev_%08x",a->rd(e,0));
            if(t->nsyn==t->syncap){ int c=t->syncap? t->syncap*2:32; char **q=(char**)realloc(t->syn,(size_t)c*sizeof(char*)); if(!q) break; t->syn=q; t->syncap=c; }
            char *own=strdup(nm); if(!own) break;
            t->syn[t->nsyn++]=own; evname[ref]=own; evpkg[ref]=a->rd(e,0)>>16;
        }
    }
    /* a name flows down the member edges, so every take a RANDOM picks between carries the event
     * that reaches it; chains are three deep and a pass that changes nothing ends it */
    DareS3 cs; memset(&cs,0,sizeof cs);
    if(p->o_s3off) s3_scan(a,base,&cs);
    evname_flow(&cs,evname,evpkg,resCnt);
    /* what the events reach, before the made-up names below fill the gaps */
    uint8_t *reached= p->o_s3off? (uint8_t*)calloc(resCnt?resCnt:1,1) : NULL;   /* undecoded §3: reach is unknown */
    if(reached) for(uint32_t i=0;i<resCnt;i++) reached[i]= evname[i]!=NULL;
    /* a node nothing fires is named from what it plays (retail Gun's burst RANDOMs, which no
     * §1 event and no node reaches), and its members then inherit that */
    if(t->ux && cs.nnode){
        const char *stem=NULL; uint32_t stempkg=0; int have=0;
        for(int j=0;j<cs.nnode;j++){
            uint32_t rec=cs.node[j].rec;
            if(evname[rec] || !cs.node[j].members) continue;
            uint32_t pkg=cs.node[j].id>>16;
            if(!have || pkg!=stempkg){ stem=dare_uax_package(t->ux,pkg,t->nd[b].name); stempkg=pkg; have=1; }
            char parts[12][96]; int np=0;
            for(int k=0;k<cs.node[j].members && np<12;k++){
                uint32_t tg=cs.mem[cs.node[j].member0+k].target;
                if(tg>=resCnt) continue;
                char part[96];
                if(evname[tg]) snprintf(part,sizeof part,"%s",evname[tg]);
                else {
                    /* its sample stem, take number dropped: AK47BS_1.wav -> AK47BS */
                    const uint8_t *r=s2+(size_t)tg*(size_t)s2s;
                    if(a->rd(r,4)!=1 || !(p->flags & PF_EXT_BY_NAME)) continue;
                    int L=0; for(;L<0x28 && r[0x50+L]>=0x20 && r[0x50+L]<0x7f;L++) part[L]=(char)r[0x50+L];
                    part[L]=0; if(!L) continue;
                    char *dot=strrchr(part,'.'); if(dot) *dot=0;
                    char *us=strrchr(part,'_');
                    if(us && us[1]){ int dig=1; for(const char *c=us+1;*c;c++) if(*c<'0'||*c>'9') dig=0; if(dig) *us=0; }
                }
                /* a member's own package prefix is the node's too; drop it */
                if(stem){ size_t sl=strlen(stem); if(!strncmp(part,stem,sl) && part[sl]=='.') memmove(part,part+sl+1,strlen(part+sl+1)+1); }
                int dup=0; for(int m=0;m<np && !dup;m++) dup=!strcmp(parts[m],part);
                if(!dup) snprintf(parts[np++],96,"%s",part);
            }
            char nm[400]; int n;
            if(stem) n=snprintf(nm,sizeof nm,"%s.",stem);
            else     n=snprintf(nm,sizeof nm,"0x%04x.",pkg);
            for(int m=0;m<np && n<(int)sizeof nm-1;m++) n+=snprintf(nm+n,sizeof nm-(size_t)n,"%s%s",m?"+":"",parts[m]);
            if(!np) continue;
            if(t->nsyn==t->syncap){ int c=t->syncap? t->syncap*2:32; char **q=(char**)realloc(t->syn,(size_t)c*sizeof(char*)); if(!q) break; t->syn=q; t->syncap=c; }
            char *own=strdup(nm); if(!own) break;
            t->syn[t->nsyn++]=own; evname[rec]=own; evpkg[rec]=pkg;
        }
        evname_flow(&cs,evname,evpkg,resCnt);
    }

    int leaf0=-1, leafn=0, nloop=0; long cur=0;
    for(uint32_t i=0;i<resCnt;i++){
        const uint8_t *r=s2+(size_t)i*(size_t)s2s;
        uint32_t et=a->rd(r,4);
        int stream = et<16 && p->nkind[et]==NK_STREAMREF;
        if(et!=1 && !stream) continue;
        int L=nd_new(t,DN_LEAF,b);
        if(L<0) break;
        if(leaf0<0) leaf0=L;
        leafn++;
        Node *e=&t->nd[L];
        e->rec=i; e->id=a->rd(r,0); e->etype=et;
        e->size=a->rd(r,p->o_size); e->off=a->rd(r,p->o_data);
        e->pkg=e->id>>16;
        if((p->flags & PF_S3_COUNTED) && !e->pkg && evpkg[i]!=0xFFFFFFFFu) e->pkg=evpkg[i];
        e->name = evname[i]? evname[i] : "-";
        e->unreached = reached? !reached[i] : 0;
        if(stream && (p->flags & PF_MUS_TRACK)){
            /* DA v2 Xbox: the record's offset is a placeholder; the track is in a mus_*.SS2 found by layer
             * count and size. §3 rows: 48 bytes per layer (rate, bits, channels, 3, 16.16 dB, frames) */
            int nl=(int)a->rd(r,0x20); uint32_t tsz=a->rd(r,0x2C);
            e->ck=DK_STREAM; e->ch=2; e->rate=28000; e->size=tsz; e->off=0;
            char fn[96]; long toff=0;
            if(nl>=1 && nl<=8 && !dare_da_mus_find(a->cdir,nl,tsz,fn,sizeof fn,&toff)){
                e->cont=strdup(fn); e->rname=strdup(fn); e->off=(uint32_t)toff; }
            uint32_t so=a->rd(r,(size_t)p->o_s3off);
            for(int k=0;k<nl && k<4;k++){
                if(so+(uint32_t)(k+1)*48>s3Size) break;
                const uint8_t *row=s3+so+(uint32_t)k*48;
                if(!k){ uint32_t f=a->rd(row,0), fr=a->rd(row,20);
                        if(f>=8000 && f<=48000) e->rate=f;
                        if(fr<(1u<<28)) e->frames=fr; }
                e->layvol[k]=(int32_t)a->rd(row,16);
                e->layers=(uint8_t)(k+1);
            }
            continue;
        }
        if(stream){
            /* szFileName (+0x34) is blank on PC retail, STREAM.SS0 by convention; PS2 names <level>Amb.SS1
             * and fills the tool's own offset / size. The rate is the §3 descriptor's word 0. */
            if(p->o_mtt_off)  e->off =a->rd(r,(size_t)p->o_mtt_off);
            if(p->o_mtt_size) e->size=a->rd(r,(size_t)p->o_mtt_size);
            /* Essentials' record keeps a stale sample arm in the generic pair; the stream is the
             * whole of the file it names, and +0x60 is that file's length */
            if(p->flags & PF_MTT_WHOLE) e->off=0;
            int no=p->o_mtt_name? p->o_mtt_name : 0x34;
            char nm[0x19]; int Ln=0;
            for(; Ln<0x18; Ln++){ char c=(char)r[no+Ln]; if(!c) break; if(c<0x20||c>0x7e){ Ln=0; break; } nm[Ln]=c; }
            nm[Ln]=0;
            e->cont=strdup(Ln? nm : "STREAM.SS0");
            e->rname=strdup(e->cont);
            e->ck=DK_STREAM; e->ch=2; e->rate=36000;
            uint32_t so=a->rd(r,(size_t)p->o_s3off);
            if(so+24<=s3Size){
                uint32_t f=a->rd(s3,so), fr=a->rd(s3,so+20);
                if(f>=8000 && f<=48000) e->rate=f;
                /* the first layer row's size word is its frame count */
                if(fr<(1u<<28)) e->frames=fr;
                /* the descriptor is 3 rows of 24 bytes, one per track, differing only in
                 * the signed 16.16 dB word at +0x0C */
                for(int k=0;k<3;k++){
                    if(so+(uint32_t)(k+1)*24>s3Size) break;
                    /* PSP's row is rate, bits, channels, codec, 0, frames: +0x0C is the codec
                     * (1, PCM, on all 35), not a level, so its layers sit at 0 dB */
                    e->layvol[k]=(p->flags & PF_MTT_WHOLE)? 0 : (int32_t)a->rd(s3,so+(uint32_t)k*24+12);
                    e->layers=(uint8_t)(k+1);
                }
                if(p->flags & PF_MTT_WHOLE){ uint32_t c=a->rd(s3,so+8); if(c==1||c==2) e->ch=c; }
            }
            continue;
        }
        e->codec=a->rd(r,p->o_codec);
        e->ck = e->codec<8 ? p->kind[e->codec] : DK_NONE;
        if(e->ck==DK_PCM && s2s==p->s2_alt) e->ck=DK_XBOX_IMA;
        uint32_t freq=a->rd(r,p->o_rate);
        e->ch = (p->flags & PF_CH_FROM_RATE) ? (freq? (a->rd(r,p->o_brate)+freq)/(freq*2) : 1)
                                             : a->rd(r,p->o_ch);
        if(e->ch<1||e->ch>2) e->ch=1;
        e->rate = (p->flags & PF_RATE_PITCH)
                    ? (uint32_t)pkg_rate(s1,grpCnt,s1s,e->id,freq,a->rd) : freq;
        /* the two slots are an intro and a looping body, and a record can carry either or
         * both; the flag is read only to contradict that */
        uint32_t fi=a->rd(r,p->o_intro);
        e->loop_frames=a->rd(r,p->o_body);
        if((p->flags & PF_S3_COUNTED) && e->ck==DK_UBI_V && fi && e->loop_frames) e->ubsplit=a->rd(r,(size_t)p->o_intro+4);
        e->frames=fi+e->loop_frames;
        e->loop_start=e->loop_frames? fi : 0;
        if(!(a->rd(r,p->o_loop)&p->loop_mask) != !e->loop_frames) nloop++;
        if(p->flags & PF_EXT_BY_NAME){
            char nm[0x2D]; int Ln=0;
            for(; Ln<0x2C; Ln++){ char c=(char)r[p->o_name+Ln]; if(!c) break; nm[Ln]=c; }
            nm[Ln]=0;
            if(Ln) e->rname=strdup(nm);
            e->inlined=(p->flags & PF_EXT_BY_S4)? psub[i]>=0 : !name_is_external(nm);
            if(e->inlined){
                /* records with no §4 pair entry follow the previous blob, 4-byte aligned */
                long pos=(psub[i]>=0)? substart[psub[i]]+poff[i] : cur;
                if(pos>=0 && pos+(long)e->size<=datalen) e->inl_abs=(long)(base+manif)+pos;
                cur+=align4((long)e->size);
            } else if(Ln) e->cont=strdup(nm);
        } else {
        e->inlined=psub[i]>=0;
        if(e->inlined){
            long pos=substart[psub[i]]+poff[i];
            if(pos>=0 && pos+(long)e->size<=datalen) e->inl_abs=(long)(base+manif)+pos;
        } else if(a->rd(r,p->o_name)<s3Size){
            /* +0x54 is a §3 offset to this record's container file name -- the engine's own
             * routing, so nothing here is inferred from event names or payload scanning */
            const char *nm=(const char*)s3+a->rd(r,p->o_name);
            size_t Ln=0; while(Ln<127 && nm[Ln] && (size_t)(a->rd(r,p->o_name)+Ln)<(size_t)s3Size) Ln++;
            while(Ln && (nm[Ln-1]==' '||nm[Ln-1]=='\t')) Ln--;
            if(Ln){ e->cont=(char*)malloc(Ln+1); if(e->cont){ memcpy(e->cont,nm,Ln); e->cont[Ln]=0; } }
        }
        }
    }
    free(psub); free(poff);
    if(nloop) dare_log(DARE_LOG_ERR,"  %-18s %d record(s) whose loop flag disagrees with the"
                       " body slot\n",t->nd[b].name,nloop);

    /* a bank plays a container many times over, so each leaf knows how many share its file name and
     * which one it is */
    for(int k=0;k<leafn;k++){
        Node *e=&t->nd[leaf0+k];
        const char *src = e->inlined? e->rname : e->cont;
        if(!src) continue;
        if(e->inlined) e->fname=e->rname;
        else {
            /* a scripted line's event names its source file: S1_1_2Voice.Play_11_28_09 streams
             * from 1_1_2.LS0, and the file was 11_28_09 */
            const char *ev=e->name, *dot=strchr(ev,'.'); int scripted=0;
            if(dot && ev[0]=='S' && ev[1]>='0' && ev[1]<='9' && dot-ev>5 && !strncmp(dot-5,"Voice",5)
               && !strncmp(dot+1,"Play_",5) && dot[6]){
                scripted=1; for(const char *c=dot+6;*c;c++) if(!((*c>='0'&&*c<='9')||*c=='_')) scripted=0;
            }
            e->fname=strdup(scripted? dot+6 : src);
            if(!scripted){ char *d2=e->fname? strrchr(e->fname,'.') : NULL; if(d2) *d2=0; }
        }
    }
    if(leafn>1){
        int *ix=(int*)malloc(sizeof(int)*(size_t)leafn);
        if(ix){
            for(int k=0;k<leafn;k++) ix[k]=leaf0+k;
            g_sort_nd=t->nd;
            qsort(ix,(size_t)leafn,sizeof(int),fname_cmp);
            for(int k=0;k<leafn;){
                int j=k;
                while(j<leafn && t->nd[ix[j]].fname && t->nd[ix[k]].fname
                      && !strcasecmp(t->nd[ix[j]].fname,t->nd[ix[k]].fname)) j++;
                if(j==k) j++;
                for(int m=k;m<j;m++){ t->nd[ix[m]].seq=(uint16_t)(m-k); t->nd[ix[m]].nsame=(uint16_t)(j-k); }
                k=j;
            }
            free(ix);
        }
    }

    /* every non-leaf §2 record is a node, named or not. It keeps the bank as parent since nodes can
     * reference each other; a leaf's parent is the first node that reaches it. */
    int node0=-1, noden=0, *recnd=NULL; uint8_t *refd=NULL;
    if(p->o_s3off && (recnd=(int*)malloc(sizeof(int)*resCnt)) && (refd=(uint8_t*)calloc(resCnt,1))){
        for(uint32_t i=0;i<resCnt;i++) recnd[i]=-1;
        for(int k=0;k<leafn;k++) recnd[t->nd[leaf0+k].rec]=leaf0+k;
        for(uint32_t i=0;i<resCnt;i++){
            const uint8_t *r=s2+(size_t)i*(size_t)s2s;
            uint32_t et=a->rd(r,4);
            if(recnd[i]>=0) continue;
            int N=nd_new(t,DN_NODE,b);
            if(N<0) break;
            if(node0<0) node0=N;
            noden++;
            Node *e=&t->nd[N];
            e->rec=i; e->id=a->rd(r,0); e->etype=et; e->pkg=e->id>>16;
            if((p->flags & PF_S3_COUNTED) && !e->pkg && evpkg[i]!=0xFFFFFFFFu) e->pkg=evpkg[i];
            e->nk = et<16? p->nkind[et] : NK_NONE;
            e->name = evname[i]? evname[i] : "-";
        e->unreached = reached? !reached[i] : 0;
            if(e->nk==NK_SILENCE){ e->silence=a->rd(r,(size_t)(p->o_silence? p->o_silence : 0x1c)); if(p->float_times) e->silence=f2fx(e->silence); }
            e->expanded=1; e->ok=1;
            recnd[i]=N;
        }
        for(int j=0;j<cs.nnode;j++){
            int N=recnd[cs.node[j].rec];
            if(N<0) continue;
            t->nd[N].kid0=t->gn;
            int c=0;
            for(int k=0;k<cs.node[j].members;k++){
                uint32_t tg=cs.mem[cs.node[j].member0+k].target;
                if(tg>=resCnt || recnd[tg]<0) continue;
                /* CT: bit 31 on a map bank's member names a fix-bank resource, not one of this bank's */
                if((p->flags & PF_S3_COUNTED) && !t->nd[b].fix && (cs.mem[cs.node[j].member0+k].flags & 0x80000000u)) continue;
                /* a SEQUENCE lists a ring eleven times: one child, whatever the count */
                int seen=0;
                for(int m=0;m<c && !seen;m++) seen = t->gl[t->nd[N].kid0+m]==recnd[tg];
                if(seen) continue;
                if(gl_push_v(t,recnd[tg],cs.mem[cs.node[j].member0+k].value)==0) c++;
                if(!refd[tg] && t->nd[recnd[tg]].kind==DN_LEAF) t->nd[recnd[tg]].parent=N;
                refd[tg]=1;
            }
            t->nd[N].kidn=c;
        }
    }
    dare_s3_free(&cs);
    free(evname); free(evpkg); free(reached);

    /* the events (§1), every kind. A StopGo stops +0x08 then starts +0x0C; bit 31 on a map bank's ref
     * (its absence on the fix bank's own, bit 30 on an LM0) puts the target in the fix bank */
    if(!recnd && leafn>0 && (recnd=(int*)malloc(sizeof(int)*resCnt))){
        for(uint32_t i=0;i<resCnt;i++) recnd[i]=-1;
        for(int k=0;k<leafn;k++) recnd[t->nd[leaf0+k].rec]=leaf0+k;
    }
    int ev0=-1, evn=0;
    uint8_t *evplayed=(uint8_t*)calloc(resCnt?resCnt:1,1);
    if(s1s>0) for(uint32_t g=0; g<grpCnt; g++){
        const uint8_t *e=s1+(size_t)g*s1s;
        int E=nd_new(t,DN_EVENT,b);
        if(E<0) break;
        if(ev0<0) ev0=E;
        evn++;
        Node *x=&t->nd[E];
        x->rec=g; x->id=a->rd(e,0); x->pkg=x->id>>16;
        x->etype=(p->flags & PF_EVT_COUNTED)? a->rd(e,4) : DARE_EV_PLAY;
        x->ev_res=x->ev_stopi=x->ev_goi=-1;
        x->expanded=1; x->ok=1;
        const char *nm=t->ux? dare_uax_name(t->ux,x->id) : NULL;
        if(nm) x->name=nm;
        else { char tmp[24]; snprintf(tmp,sizeof tmp,"ev_%08x",x->id); x->name=strdup(tmp); x->own=1; }
        #define EV_X(r) (t->nd[b].fix ? !((r) & 0xC0000000u) : ((r) & 0x80000000u))
        uint32_t r0=a->rd(e,0x08);
        if(x->etype==DARE_EV_PLAY){
            if(!(p->flags & PF_EVT_COUNTED) || !EV_X(r0)){ uint32_t ri=r0&0x3FFFFFFFu; if(ri<resCnt){ x->ev_res=(int)ri; evplayed[ri]=1; } }
        } else if(x->etype==DARE_EV_STOP || x->etype==DARE_EV_STOPGO){
            /* 0xFFFFFFFF is no event: Chaos Theory's StopGo that only starts, or only stops */
            if(r0<0xFFFFFFFEu){ x->ev_xstop=EV_X(r0)?1:0; x->ev_stopi=(int)(r0&0x3FFFFFFFu); }
            if(x->etype==DARE_EV_STOPGO && s1s>=0x10){ uint32_t r1=a->rd(e,0x0C);
                if(r1<0xFFFFFFFEu){ x->ev_xgo=EV_X(r1)?1:0; x->ev_goi=(int)(r1&0x3FFFFFFFu); } }
        }
        #undef EV_X
    }
    /* a Stop's targets by name, now that every event has one */
    for(int k=0;k<evn;k++){
        Node *x=&t->nd[ev0+k];
        for(int w=0;w<2;w++){
            int ti= w? x->ev_goi : x->ev_stopi; int xb= w? x->ev_xgo : x->ev_xstop;
            if(ti<0) continue;
            /* a fix-bank target is named on first use (xev_resolve): that bank may not be
             * expanded yet, and expanding it here would move nd[] under this loop */
            if(xb || ti>=evn) continue;
            if(w) x->ev_go=t->nd[ev0+ti].name; else x->ev_stop=t->nd[ev0+ti].name;
        }
        /* a Play's one child: the resource it plays */
        x->kid0=t->gn; x->kidn=0;
        if(x->ev_res>=0 && recnd && recnd[x->ev_res]>=0 && gl_push(t,recnd[x->ev_res])==0) x->kidn=1;
    }

    /* packages are not contiguous in record order, so the group view is a sort; writes keep record
     * order. A package holds what nothing references; the rest hang under the node reaching them. */
    int g0=-1, gcnt=0; uint32_t last=0; int havelast=0;
    int *evord=(int*)malloc(sizeof(int)*(size_t)(evn>0?evn:1));
    for(;;){
        uint32_t best=0; int found=0;
        for(int k=0;k<leafn+noden+evn;k++){
            int ni= k<leafn? leaf0+k : k<leafn+noden? node0+k-leafn : ev0+k-leafn-noden;
            uint32_t p=t->nd[ni].pkg;
            if(havelast && p<=last) continue;
            if(!found || p<best){ best=p; found=1; }
        }
        if(!found) break;
        int g=nd_new(t,DN_GROUP,b);
        if(g<0) break;
        if(g0<0) g0=g;
        gcnt++;
        char nm[96]; const char *stem=dare_uax_package(t->ux,best,t->nd[b].name);
        if(stem) snprintf(nm,sizeof(nm),"%s (0x%04x)",stem,best);
        else     snprintf(nm,sizeof(nm),"package 0x%04x",best);
        t->nd[g].name=strdup(nm); t->nd[g].own=1; t->nd[g].pkg=best;
        t->nd[g].expanded=1; t->nd[g].ok=1;
        int c=0;
        t->nd[g].leaf0=t->gn;
        for(int k=0;k<leafn;k++) if(t->nd[leaf0+k].pkg==best && gl_push(t,leaf0+k)==0) c++;
        t->nd[g].leafn=c;
        /* the package's events, a name's Play / Stop / StopGo side by side (ev_order) */
        int ne=0;
        for(int k=0;k<evn;k++) if(t->nd[ev0+k].pkg==best && evord){ evord[ne++]=ev0+k; t->nd[ev0+k].parent=g; }
        g_sort_tree=t; if(ne>1) qsort(evord,(size_t)ne,sizeof(int),ev_order);
        c=0;
        t->nd[g].kid0=t->gn;
        for(int k=0;k<ne;k++) if(gl_push(t,evord[k])==0) c++;
        /* then what no event plays and no resource holds: the unreached */
        for(int j=0;j<noden;j++){
            Node *e=&t->nd[node0+j];
            if(e->pkg==best && !refd[e->rec] && !evplayed[e->rec] && gl_push(t,node0+j)==0) c++;
        }
        for(int k=0;k<leafn;k++){
            Node *e=&t->nd[leaf0+k];
            if(e->pkg!=best || (refd && refd[e->rec]) || evplayed[e->rec]) continue;
            if(gl_push(t,leaf0+k)==0) c++;
            e->parent=g;
        }
        t->nd[g].kidn=c;
        last=best; havelast=1;
    }
    free(evord); free(evplayed);
    free(recnd); free(refd);

    t->nd[b].ev0=ev0<0?0:ev0; t->nd[b].evn=evn;
    t->nd[b].grpCnt=grpCnt; t->nd[b].resCnt=resCnt;
    t->nd[b].leaf0=leaf0<0?0:leaf0; t->nd[b].leafn=leafn;
    t->nd[b].node0=node0<0?0:node0; t->nd[b].noden=noden;
    t->nd[b].kid0=g0<0?0:g0; t->nd[b].kidn=gcnt;
    t->nd[b].ok=1;
}

static uint32_t s4_want(const Arch *a, const uint8_t *r)
{
    const DareProfile *p=a->p;
    if(p->o_s4tag) return a->rd(r,p->o_s4tag);
    uint32_t cd=a->rd(r,p->o_codec);
    return (cd<32 && (p->s4_class1>>cd & 1u)) ? 1u : 0u;
}

static const uint8_t* leaf_body(DareTree *t, int L, long *out_n)
{
    Arch *a=arch_of(t,L);
    const Node *e=&t->nd[L];
    const uint8_t *body=NULL; long bodyn=0;
    if(e->inlined){
        if(e->inl_abs>=0 && !arch_load(a)){ body=a->d+e->inl_abs; bodyn=(long)e->size; }
    } else if(e->cont){
        char cpath[1400], ppath[1400]; snprintf(cpath,sizeof(cpath),"%s%c%s",a->cdir,SEP,e->cont);
        /* a map folder's container (EnhancedSCCT's Sounds\<Map>\) reads the stock streams of the Sounds folder above it;
         * the parent's copy already cached is taken first, so the one-file cache is not reloaded per leaf */
        snprintf(ppath,sizeof(ppath),"%s%c..%c%s",a->cdir,SEP,SEP,e->cont);
        long extn=0; const uint8_t *ext=ext_get(t,(t->ecbuf && !strcmp(t->ecname,ppath))? ppath : cpath,&extn);
        if(!ext) ext=ext_get(t,ppath,&extn);
        if(ext && (long)e->off+(long)e->size<=extn){ body=ext+e->off; bodyn=(long)e->size; }
    }
    /* type-5 and Vorbis both carry a header, so a bad placement is detectable; PCM has no
     * such check and is trusted */
    if(body && e->ck==DK_UBI_V && !dare_is_ubi_v(body,bodyn)) body=NULL;
    if(body && e->ck==DK_VORBIS && (bodyn<4 || memcmp(body,"OggS",4))) body=NULL;
    if(body && e->ck==DK_STREAM && !dare_stream_layers(body,bodyn,0)) body=NULL;
    *out_n = body? bodyn : 0;
    return body;
}

/* retail bank names separate the titles once no format field does; a DLC container matches none,
 * hence the SC1 family's two-game fallback */
static void identify(const uint8_t *d, long n, uint32_t descOff, uint32_t count, int dstride,
                     int dname, const char *path, const DareGameId *g, char *out, size_t cap)
{
    static const char *SCPT[] = { "_EMBASSY","_LAB","_MARKET","_village","_Dock","_TV","_LAX","HandCuff" };
    static const char *SC1[]  = { "Tbilisi","Kalinatek","CaspianOilRefinery","DefenseMinistry",
                                  "ChineseEmbassy","Abattoir","PresidentialPalace","CIA" };
    /* only the HD PS3 build puts Chaos Theory in the SC1 family, so these are read there alone */
    static const char *SCCT[] = { "_Lighthouse","_CargoShip","_Penthouse","_Bathhouse",
                                  "_KokuboSosho","_Hokkaido","_Battery","_SeoulOne" };
    const char *title = g? g->title : "unrecognized container";
    int family = g? g->family : GF_NONE;
    uint32_t nb = count > 64 ? 64 : count;
    char names[64][33];
    if(dstride<=0) nb=0;
    for(uint32_t m=0;m<nb;m++){
        size_t o=descOff+(size_t)m*dstride+dname;
        int c=0;
        for(; c<32 && o+(size_t)c<(size_t)n; c++){ char ch=(char)d[o+c]; if(!ch) break; names[m][c]=ch; }
        names[m][c]=0;
    }
    if(family==GF_SC1){
        /* the console descriptor separates the pair where the bank names cannot -- both consoles
         * renumber their banks, but only Pandora Tomorrow moved the name to +0x18 */
        if     (dname==0x18)                   title="Splinter Cell: Pandora Tomorrow";
        else if(any_bank_has(SCPT,8,names,nb)) title="Splinter Cell: Pandora Tomorrow";
        else if(any_bank_has(SC1, 8,names,nb)) title="Splinter Cell";
        else if(any_bank_has(SCCT,8,names,nb)) title="Splinter Cell: Chaos Theory";
    } else if(family==GF_SCDA){
        /* the online branch is versus-only and every one of its maps is suffixed _VS */
        for(uint32_t m=0;m<nb;m++){
            size_t L=strlen(names[m]);
            if(L>=3 && !strcasecmp(names[m]+L-3,"_VS")){ title="Splinter Cell: Double Agent Online"; break; }
        }
    }
    const char *plat=platform_of(path,family);
    if(*plat) snprintf(out,cap,"%s (%s)",title,plat);
    else      snprintf(out,cap,"%s",title);
}

/* the §2 stride of the first bank that parses; rows sharing a build and platform share the header
 * shape, so any candidate's flags read it */
static long s2_stride_of(const uint8_t *d, long n, uint32_t descOff, uint32_t count,
                         int dstride, unsigned flags, DareRd32 rd)
{
    for(uint32_t m=0;m<count;m++){
        size_t o=descOff+(size_t)m*dstride;
        uint32_t base=rd(d,o+0x08), manif=rd(d,o+0x0C);
        if((uint64_t)base+0x2c>(uint64_t)n || (uint64_t)base+(uint64_t)manif>(uint64_t)n) continue;
        const uint8_t *blk=d+base;
        uint32_t resOff=rd(blk,0x0C), resCnt=rd(blk,0x10), s3Off, s3Size, s4Off, s3Gap;
        blk_sections(blk,flags,rd,&s3Off,&s3Size,&s4Off,&s3Gap);
        if(!resCnt || s3Off<=resOff || s3Off+s3Size+s3Gap!=s4Off) continue;
        return ((long)s3Off-(long)resOff)/(long)resCnt;
    }
    return 0;
}

/* an exact platform match beats an every-platform row; SCDA's two PC branches differ only in their
 * §2 stride (0x7C offline, 0x78 online) */
static const DareProfile* profile_for(const uint8_t *d, long n, uint32_t ver, char plat, int be,
                                      DareRd32 rd)
{
    const DareProfile *hit[4]; int nh=0;
    for(int pass=0; pass<2; pass++)
        for(size_t i=0;i<sizeof(g_profiles)/sizeof(g_profiles[0]);i++){
            const DareProfile *q=&g_profiles[i];
            if(q->magic!=ver || !!(q->flags & PF_BE)!=!!be) continue;
            if(pass==0 ? (q->plat!=plat) : (q->plat!=0)) continue;
            if(nh<(int)(sizeof(hit)/sizeof(hit[0]))) hit[nh++]=q;
        }
    if(nh<2) return nh? hit[0] : NULL;
    uint32_t descOff=rd(d,4), count=rd(d,8);
    if((long)descOff<n && count && count<=4096){
        int ds=desc_stride_of(d,n,descOff,count,rd,NULL);
        long s2=ds? s2_stride_of(d,n,descOff,count,ds,hit[0]->flags,rd) : 0;
        for(int i=0;i<nh && s2;i++)
            if(s2==hit[i]->s2_stride || (hit[i]->s2_alt && s2==hit[i]->s2_alt)) return hit[i];
    }
    return hit[0];
}

/* a folder root has no game of its own, so it reports the first container opened under it */
const char* dare_tree_game(const DareTree *t)
{
    if(t) for(int i=0;i<t->na;i++) if(t->ar[i].p) return t->ar[i].game;
    return "";
}

/* fills one Arch from the container its path names. Every message is the extract verb's own text. */
static int arch_open(Arch *a)
{
    const char *path=a->path;
    long n; uint8_t *d=load_file(path,&n);
    if(!d){ dare_log(DARE_LOG_ERR,"extract: cannot open %s\n",path); return 1; }
    if(n<16){ dare_log(DARE_LOG_ERR,"extract: %s is too small\n",path); free(d); return 1; }
    char plat=plat_of(path);
    DareRd32 rd=rd32;
    uint32_t ver=rd32(d,0);
    const DareProfile *prof=profile_for(d,n,ver,plat,0,rd32);
    const DareGameId *game=NULL;
    if(!prof){
        uint32_t vbe=rd32be(d,0);
        const DareProfile *q=profile_for(d,n,vbe,plat,1,rd32be);
        /* with no row either way, a big-endian build would be reported by its swapped word and
         * its directory read at the wrong endianness; the game table is what tells them apart */
        if(q)                                  { prof=q; rd=rd32be; ver=vbe; }
        else if(!game_of(ver) && game_of(vbe)) { rd=rd32be; ver=vbe; }
    }
    uint32_t descOff=rd(d,4), count=rd(d,8);
    game=game_of(ver);
    int dname=0x10;
    int dstride = (!prof || (prof->flags & PF_DESC_MEASURE))
                    ? desc_stride_of(d,n,descOff,count,rd,&dname) : prof->desc_stride;
    char label[96];
    identify(d,n,descOff,count,dstride,dname,path,game,label,sizeof(label));
    if(!prof){
        if(game) dare_log(DARE_LOG_ERR,"extract: %s: %s is not supported yet (container version 0x%08x)\n",
                          path,label,ver);
        else     dare_log(DARE_LOG_ERR,"extract: %s: unsupported container version 0x%08x\n",path,ver);
        free(d); return 1;
    }
    if((long)descOff>=n || !count || count>4096){
        dare_log(DARE_LOG_ERR,"extract: %s: bad directory (descOff=%u count=%u)\n",path,descOff,count);
        free(d); return 1;
    }
    if(!dstride){
        dare_log(DARE_LOG_ERR,"extract: %s: cannot determine the descriptor stride\n",path);
        free(d); return 1;
    }
    a->p=prof; a->rd=rd; a->d=d; a->n=n; a->descOff=descOff; a->count=count; a->dstride=dstride; a->dname=dname;
    snprintf(a->cdir,sizeof(a->cdir),"%s",path);
    { char *s=strrchr(a->cdir,'\\'), *s2=strrchr(a->cdir,'/'); if(s2>s) s=s2; if(s) *s=0;
      else snprintf(a->cdir,sizeof(a->cdir),"."); }
    snprintf(a->game,sizeof(a->game),"%s",label);
    return 0;
}

static int arch_load(Arch *a)
{
    if(a->d) return 0;
    if(a->bad || !a->path[0]) return 1;
    if(a->p){ a->d=load_file(a->path,&a->n); if(a->d) return 0; }
    else if(!arch_open(a)) return 0;
    a->bad=1;
    return 1;
}

DareTree* dare_tree_open(const char *path, const char *uax_dir)
{
    int folder=is_dir(path);
    Arch a0; memset(&a0,0,sizeof a0);
    snprintf(a0.path,sizeof(a0.path),"%s",path);
    if(!folder && arch_open(&a0)) return NULL;
    char root[1400]; snprintf(root,sizeof(root),"%s",path);
    for(size_t L=strlen(root); folder && L>1 && (root[L-1]=='\\'||root[L-1]=='/'); L--) root[L-1]=0;
    DareTree *t=(DareTree*)calloc(1,sizeof *t);
    if(!t){ free(a0.d); return NULL; }
    /* the .uax sit beside the containers, so a folder, or a container's own folder, is the default
     * symbol directory */
    char fdir[1400]="";
    if(!folder){ snprintf(fdir,sizeof fdir,"%s",root); char *s=strrchr(fdir,'\\'), *s2=strrchr(fdir,'/'); if(s2>s) s=s2; if(s) *s=0; else fdir[0]=0; }
    t->ux=dare_uax_open(uax_dir? uax_dir : folder? root : (fdir[0]? fdir : NULL));
    if(nd_new(t, folder? DN_FOLDER : DN_ARCHIVE, -1)<0){ free(a0.d); dare_tree_close(t); return NULL; }
    { const char *s=strrchr(root,'\\'), *s2=strrchr(root,'/'); if(s2>s) s=s2;
      t->nd[0].name=strdup(s? s+1 : root); t->nd[0].own=1; t->nd[0].ok=1; }
    if(folder){ t->nd[0].dir=strdup(root); return t; }
    int ai=ar_new(t);
    if(ai<0){ free(a0.d); dare_tree_close(t); return NULL; }
    t->ar[ai]=a0; t->nd[0].arch=ai;
    dare_log(DARE_LOG_INFO,"%s -- %s, %u bank%s\n",
             t->nd[0].name,a0.game,a0.count,a0.count==1?"":"s");
    return t;
}

void dare_tree_close(DareTree *t)
{
    if(!t) return;
    for(int i=0;i<t->nn;i++){
        if(t->nd[i].own) free((void*)t->nd[i].name);
        free(t->nd[i].dir);
        free(t->nd[i].cont);
        if(t->nd[i].fname!=t->nd[i].rname) free(t->nd[i].fname);
        free(t->nd[i].rname);
    }
    for(int i=0;i<t->nsyn;i++) free(t->syn[i]);
    free(t->syn);
    ext_drop(t);
    dare_uax_close(t->ux);
    for(int i=0;i<t->na;i++) free(t->ar[i].d);
    free(t->ar); free(t->nd); free(t->gl); free(t->gv); free(t);
}

int dare_tree_children(DareTree *t, int node, int *out, int cap)
{
    if(!t || node<0 || node>=t->nn) return -1;
    if(t->nd[node].kind==DN_FOLDER) expand_folder(t,node);
    else if(t->nd[node].kind==DN_ARCHIVE) expand_archive(t,node);
    else if(t->nd[node].kind==DN_BANK) expand_bank(t,node);
    int n=t->nd[node].kidn, k0=t->nd[node].kid0, kind=t->nd[node].kind;
    if(out) for(int i=0;i<n && i<cap;i++)
        out[i] = (kind==DN_GROUP || kind==DN_NODE || kind==DN_EVENT)? t->gl[k0+i] : k0+i;
    return n;
}
int dare_tree_child_values(DareTree *t, int node, uint32_t *out, int cap)
{
    if(!t || node<0 || node>=t->nn) return -1;
    int n=dare_tree_children(t,node,NULL,0); if(n<0) return n;
    int k0=t->nd[node].kid0, kind=t->nd[node].kind;
    if(out) for(int i=0;i<n && i<cap;i++) out[i]= (kind==DN_NODE && t->gv)? t->gv[k0+i] : 0xFFFFFFFFu;
    return n;
}

static int int_cmp(const void *a, const void *b)
{
    int x=*(const int*)a, y=*(const int*)b;
    return x<y? -1 : (x>y? 1 : 0);
}
static int lv_push(int **v, int *n, int *cap, int x)
{
    if(*n==*cap){
        int c=*cap? *cap*2 : 64;
        int *q=(int*)realloc(*v,(size_t)c*sizeof(int));
        if(!q) return 1;
        *v=q; *cap=c;
    }
    (*v)[(*n)++]=x; return 0;
}
/* members chain and can meet, so the run is sorted and uniqued; the depth bound guards against two
 * nodes that reference each other */
static void node_leaves(DareTree *t, int node, int **v, int *n, int *cap, int depth)
{
    const Node *e=&t->nd[node];
    if(depth>16) return;
    for(int i=0;i<e->kidn;i++){
        int k=t->gl[e->kid0+i];
        if(t->nd[k].kind==DN_LEAF) lv_push(v,n,cap,k);
        else node_leaves(t,k,v,n,cap,depth+1);
    }
}
int dare_tree_leaves(DareTree *t, int node, int *out, int cap)
{
    if(!t || node<0 || node>=t->nn) return -1;
    int kind=t->nd[node].kind, n=0;
    if(kind==DN_LEAF){ if(out && cap>0) out[0]=node; return 1; }
    if(kind==DN_FOLDER) return 0;
    if(kind==DN_ARCHIVE){
        expand_archive(t,node);
        for(int i=0;i<t->nd[node].kidn;i++){
            int c=dare_tree_leaves(t,t->nd[node].kid0+i,out? out+n : NULL,cap>n? cap-n : 0);
            if(c>0) n+=c;
        }
        return n;
    }
    if(kind==DN_BANK){
        expand_bank(t,node);
        n=t->nd[node].leafn;
        if(out) for(int i=0;i<n && i<cap;i++) out[i]=t->nd[node].leaf0+i;
        return n;
    }
    if(kind==DN_GROUP){
        n=t->nd[node].leafn;
        if(out) for(int i=0;i<n && i<cap;i++) out[i]=t->gl[t->nd[node].leaf0+i];
        return n;
    }
    int *v=NULL, vc=0;
    node_leaves(t,node,&v,&n,&vc,0);
    if(n>1){
        qsort(v,(size_t)n,sizeof(int),int_cmp);
        int u=0; for(int i=0;i<n;i++) if(!i || v[i]!=v[i-1]) v[u++]=v[i];
        n=u;
    }
    if(out) for(int i=0;i<n && i<cap;i++) out[i]=v[i];
    free(v);
    return n;
}

int dare_tree_parent(const DareTree *t, int node)
{
    if(!t || node<0 || node>=t->nn) return -1;
    return t->nd[node].parent;
}

/* an event whose Stop / Go target lives in the fix bank: name it from that bank's own §1, which
 * is expanded for the purpose (the container's bank flagged bMapFix; retail's is "fix") */
static void xev_resolve(DareTree *t, int node)
{
    t->nd[node].ev_xdone=1;
    int b=bank_of(t,node); if(b<0) return;
    int ar=t->nd[b].parent; if(ar<0) return;
    int fb=-1;
    for(int i=0;i<t->nd[ar].kidn;i++){ int k=t->nd[ar].kid0+i; if(t->nd[k].kind==DN_BANK && t->nd[k].fix && k!=b){ fb=k; break; } }
    if(fb<0) return;
    expand_bank(t,fb);                       /* may move nd[]: index from here on */
    for(int w=0;w<2;w++){
        int ti= w? t->nd[node].ev_goi : t->nd[node].ev_stopi;
        int xb= w? t->nd[node].ev_xgo : t->nd[node].ev_xstop;
        if(!xb || ti<0 || ti>=t->nd[fb].evn) continue;
        const char *nm=t->nd[t->nd[fb].ev0+ti].name;
        if(w) t->nd[node].ev_go=nm; else t->nd[node].ev_stop=nm;
    }
    /* retail map banks store fix §1[0] for a cross-bank Stop, so a Stop_X is shown against the fix
     * bank's Play_X with the literal target kept beside it */
    if(t->nd[node].ev_xstop && t->nd[node].ev_stop){
        const char *me=t->nd[node].name, *dot=strchr(me,'.'), *s0= dot? dot+1 : me;
        const char *base= !strncmp(s0,"StopGo_",7)? s0+7 : !strncmp(s0,"Stop_",5)? s0+5 : NULL;
        if(base){
            size_t pl= dot? (size_t)(dot-me) : 0;
            for(int k=0;k<t->nd[fb].evn;k++){
                const char *nm=t->nd[t->nd[fb].ev0+k].name;
                if(pl && strncmp(nm,me,pl+1)) continue;
                const char *q= pl? nm+pl+1 : nm;
                if(!strncmp(q,"Play_",5) && !strcmp(q+5,base)){
                    if(nm!=t->nd[node].ev_stop){ t->nd[node].ev_stop_ref=t->nd[node].ev_stop; t->nd[node].ev_stop=nm; }
                    break;
                }
            }
        }
    }
}

int dare_tree_get(DareTree *t, int node, DareNode *out)
{
    if(!t || node<0 || node>=t->nn || !out) return 1;
    if(t->nd[node].kind==DN_EVENT && (t->nd[node].ev_xstop || t->nd[node].ev_xgo) && !t->nd[node].ev_xdone) xev_resolve(t,node);
    const Node *e=&t->nd[node];
    memset(out,0,sizeof *out);
    out->kind=(DareNodeKind)e->kind;
    out->name=e->name;
    out->id=e->id; out->etype=e->etype; out->codec=e->codec; out->ch=e->ch;
    out->rate=e->rate; out->frames=e->frames; out->size=e->size; out->pkg=e->pkg;
    out->rec=e->rec; out->off=e->off; out->events=e->grpCnt; out->resources=e->resCnt;
    out->loop_start=e->loop_start; out->loop_frames=e->loop_frames;
    out->codec_kind=(DareCodecKind)e->ck; out->s3kind=(DareS3Kind)e->nk; out->unreached=e->unreached;
    out->ev_stop=e->ev_stop; out->ev_go=e->ev_go;
    out->ev_xstop=e->ev_xstop; out->ev_xgo=e->ev_xgo; out->ev_stop_ref=e->ev_stop_ref;
    out->file = e->fname? e->fname : "-"; out->silence=e->silence;
    out->inlined=e->inlined;
    out->layers=e->layers; for(int k=0;k<4;k++) out->layer_vol[k]=e->layvol[k];
    if(e->kind==DN_LEAF)
        out->source = e->inlined ? (e->inl_abs>=0? "maps":"-") : (e->cont? e->cont : "-");
    return 0;
}

int dare_tree_bytes(DareTree *t, int node, const uint8_t **out, long *out_n)
{
    if(!t || node<0 || node>=t->nn || t->nd[node].kind!=DN_LEAF || !out || !out_n) return 1;
    long n=0; const uint8_t *b=leaf_body(t,node,&n);
    if(!b) return 1;
    *out=b; *out_n=n;
    return 0;
}

int dare_tree_decode(DareTree *t, int node, int16_t **pcm, int *nsamp, int *ch, int *rate)
{
    return dare_tree_decode_layer(t,node,-1,pcm,nsamp,ch,rate);
}

int dare_tree_stream_layers(DareTree *t, int node)
{
    if(!t || node<0 || node>=t->nn || t->nd[node].kind!=DN_LEAF || t->nd[node].ck!=DK_STREAM) return 0;
    long bodyn=0; const uint8_t *body=leaf_body(t,node,&bodyn);
    return body? dare_stream_layers(body,bodyn,0) : 0;
}

int dare_tree_decode_layer(DareTree *t, int node, int layer, int16_t **pcm, int *nsamp, int *ch, int *rate)
{
    if(!t || node<0 || node>=t->nn || t->nd[node].kind!=DN_LEAF || !pcm || !nsamp) return 1;
    const Node *e=&t->nd[node];
    long bodyn=0; const uint8_t *body=leaf_body(t,node,&bodyn);
    if(!body) return 1;
    int ns=0, c=1, r=(int)(e->rate? e->rate : 22050); int16_t *p=NULL;
    if(e->ck==DK_PCM){
        c=(int)e->ch; ns=(int)(bodyn/2);
        p=(int16_t*)malloc((size_t)(ns>0?ns:1)*sizeof(int16_t));
        if(!p) return 1;
        memcpy(p,body,(size_t)ns*sizeof(int16_t));
    } else if(e->ck==DK_UBI_V){
        p=dare_decode_ubi_v_slots(body,bodyn,(long)e->ubsplit,(long)e->loop_start,&ns,&c);
        if(!p || ns<=0){ free(p); return 1; }
        if(e->frames && (long)e->frames*c < ns) ns=(int)e->frames*c;
        if(c<1) c=1;
    } else if(e->ck==DK_XBOX_IMA){
        c=(int)e->ch;
        p=dare_decode_xbox_ima(body,(size_t)bodyn,c,(size_t)e->frames,&ns);
        if(!p || ns<=0){ free(p); return 1; }
    } else if(e->ck==DK_PSADPCM){
        c=(int)e->ch;
        /* Essentials wraps its blocks in a 0x30-byte VAG container and PS3's codec 2 is bare, so
         * the magic gates the skip */
        if(bodyn>0x30 && !memcmp(body,"VAGp",4)){ body+=0x30; bodyn-=0x30; }
        p=dare_decode_ps_adpcm(body,(size_t)bodyn,c,&ns);
        if(!p || ns<=0){ free(p); return 1; }
        /* a VAG run ends in a 0x07 terminator block and padding; decoding those is an audible
         * click, so the record's own frame count is what bounds it */
        if(e->frames && (long)e->frames*c < ns) ns=(int)e->frames*c;
    } else if(e->ck==DK_STREAM){
        p=dare_decode_stream_layer(body,bodyn,0,layer,&ns,&c,&r);
        if(!p || ns<=0){ free(p); return 1; }
        if(c<1) c=1;
    } else if(e->ck==DK_ADPCM8){
        DareBank *bk=NULL; int bc=0;
        /* Essentials prepends a float and a subtype word to the codec-8 header, so its marker sits
         * at +0x08 where every other build has it at +0x00 */
        int psp = bodyn>0x48 && rd32(body,0)!=8 && rd32(body,8)==8;
        if(psp){ body+=8; bodyn-=8; }
        psp |= (arch_of(t,node)->p->flags & PF_C8_IMA)!=0;
        /* ...and under that framing its kernel is IMA, not the PC filter */
        if((psp? codec8_decode_each_ima(body,(size_t)bodyn,&bk,&bc)
               : codec8_decode_each(body,(size_t)bodyn,&bk,&bc)) || bc<=0){ dare_free_banks(bk,bc); return 1; }
        size_t tot=0; for(int i=0;i<bc;i++) tot+=bk[i].nsamp;
        p=(int16_t*)malloc(tot? tot*sizeof(int16_t) : sizeof(int16_t));
        if(!p){ dare_free_banks(bk,bc); return 1; }
        size_t w=0;
        c=bk[0].channels<1?1:bk[0].channels;
        if(bk[0].sample_rate>0) r=bk[0].sample_rate;
        for(int i=0;i<bc;i++){ memcpy(p+w,bk[i].pcm,bk[i].nsamp*sizeof(int16_t)); w+=bk[i].nsamp; }
        ns=(int)w;
        dare_free_banks(bk,bc);
        if(ns<=0){ free(p); return 1; }
    } else return 1;             /* DK_VORBIS, DK_ATRAC3 and the XMA kinds are written, not decoded */
    *pcm=p; *nsamp=ns; if(ch) *ch=c; if(rate) *rate=r;
    return 0;
}

/* SC1 stores no member count: a node ends where the next begins, so every node offset in the bank,
 * opaque kinds included, is collected */
static int u32_cmp(const void *a, const void *b)
{
    uint32_t x=*(const uint32_t*)a, y=*(const uint32_t*)b;
    return x<y? -1 : (x>y? 1 : 0);
}
/* THEME is the one member whose width moved between dialects, so it comes from the profile and
 * every other kind stays a constant of the engine */
static int s3_stride(const DareProfile *p, DareS3Kind k)
{
    if(k==NK_THEME) return p->s3_theme_stride? p->s3_theme_stride : 52;
    if(k==NK_RANDOM) return p->s3_random_stride? p->s3_random_stride : 12;
    return k==NK_SWITCH?8 : k==NK_SEQUENCE?4 : 0;
}
/* the value a member carries: rProb for RANDOM, hIndice for SWITCH, _tdstThemePart.rLength for
 * THEME. SEQUENCE has none -- its order is the data. */
static int s3_valoff(const DareProfile *p, DareS3Kind k)
{
    if(k==NK_THEME) return p->s3_theme_valoff? p->s3_theme_valoff : 28;
    return (k==NK_RANDOM||k==NK_SWITCH)? 4 : -1;
}

/* the walk itself, over a bank whose header expand_bank has already accepted. Names are left to
 * dare_s3_read: the tree's DN_NODE entries carry them once the bank is expanded. */
static int s3_scan(Arch *a, uint32_t base, DareS3 *out)
{
    const DareProfile *p=a->p;
    memset(out,0,sizeof *out);
    if(!p->o_s3off) return 1;            /* the dialect's eType numbering is not decoded */

    const uint8_t *blk=a->d+base;
    uint32_t resOff=a->rd(blk,0x0C), resCnt=a->rd(blk,0x10), s4Off, s3Off, s3Size, s3Gap;
    blk_sections(blk,p->flags,a->rd,&s3Off,&s3Size,&s4Off,&s3Gap);
    if(!resCnt || s3Off<=resOff || s3Off+s3Size+s3Gap!=s4Off) return 1;
    long s2s=((long)s3Off-(long)resOff)/(long)resCnt;
    const uint8_t *s2=blk+resOff, *s3=blk+s3Off;

    uint32_t *offs=(uint32_t*)malloc((size_t)resCnt*sizeof(uint32_t));
    if(!offs) return 1;
    int no=0;
    for(uint32_t i=0;i<resCnt;i++){
        const uint8_t *r=s2+(size_t)i*(size_t)s2s;
        uint32_t et=a->rd(r,4), o=a->rd(r,(size_t)p->o_s3off);
        if(et<16 && p->nkind[et] && p->nkind[et]!=NK_SILENCE && o<s3Size) offs[no++]=o;
    }
    if(p->flags & PF_S3_COUNTED){
        offs=(uint32_t*)realloc(offs,(size_t)resCnt*2*sizeof(uint32_t)+4);
        if(!offs) return 1;
        for(uint32_t i=0;i<resCnt;i++){ const uint8_t *r=s2+(size_t)i*(size_t)s2s; uint32_t so=a->rd(r,(size_t)p->o_name);
            if(so<s3Size && (!p->name_samples_only || a->rd(r,4)==1 || a->rd(r,4)==6)) offs[no++]=so; }
    }
    int nn=(int)resCnt;
    qsort(offs,(size_t)no,sizeof(uint32_t),u32_cmp);
    { int u=0; for(int i=0;i<no;i++) if(!i || offs[i]!=offs[i-1]) offs[u++]=offs[i]; no=u; }

    DareS3Node *nd=(DareS3Node*)calloc((size_t)(nn?nn:1),sizeof(DareS3Node));
    if(!nd){ free(offs); return 1; }
    int cn=0; long tot=0;
    for(uint32_t i=0;i<resCnt;i++){
        const uint8_t *r=s2+(size_t)i*(size_t)s2s;
        uint32_t et=a->rd(r,4), o=a->rd(r,(size_t)p->o_s3off);
        if(et>=16 || !p->nkind[et] || p->nkind[et]==NK_SILENCE || o>=s3Size) continue;
        DareS3Node *e=&nd[cn++];
        e->rec=i; e->id=a->rd(r,0); e->etype=et; e->off=o;
        e->kind=(DareS3Kind)p->nkind[et];
        e->name="-";
        int st=s3_stride(p,e->kind);
        /* a router's word 0 is the one record it routes to; the rest is an opaque DSP table */
        if(e->kind==NK_ROUTER && o+4<=s3Size){
            /* with the count in the record, every layer's word 0 (a 28-byte layer, SC1's): DA has
             * MultiLayers of two */
            int nl=1;
            if(p->flags & PF_S3_COUNTED){ uint32_t c=a->rd(r,(size_t)(p->o_cnt_sw? p->o_cnt_sw : 0x18));
                if(c>=1 && c<=16 && (uint64_t)o+(uint64_t)c*28<=s3Size) nl=(int)c; }
            e->member0=(int)tot; e->members=nl; tot+=nl; continue; }
        if(!st) continue;                /* opaque: it bounded a neighbor and that is all */
        uint32_t end=s3Size;
        for(int k=0;k<no;k++) if(offs[k]==o){ end=(k+1<no)? offs[k+1] : s3Size; break; }
        e->member0=(int)tot;
        e->members=(int)((end-o)/(uint32_t)st);
        if(p->flags & PF_S3_COUNTED){
            uint32_t c=a->rd(r,(e->kind==NK_SEQUENCE||e->kind==NK_THEME)? (p->o_cnt_seq? p->o_cnt_seq : 0x28) : (p->o_cnt_sw? p->o_cnt_sw : 0x18));
            if(c<(uint32_t)e->members) e->members=(int)c; }
        tot+=e->members;
    }

    DareS3Member *mm=(DareS3Member*)calloc((size_t)(tot?tot:1),sizeof(DareS3Member));
    if(!mm){ free(nd); free(offs); return 1; }
    for(int j=0;j<cn;j++){
        const DareS3Node *e=&nd[j];
        int st=s3_stride(p,e->kind), vo=s3_valoff(p,e->kind);
        if(e->kind==NK_ROUTER) st= (p->flags & PF_S3_COUNTED)? 28 : 4;
        for(int k=0;k<e->members;k++){
            const uint8_t *m=s3+e->off+(size_t)k*(size_t)st;
            uint32_t w0=a->rd(m,0);
            DareS3Member *v=&mm[e->member0+k];
            /* the top two bits are engine flags, so the reference is the low 30 bits */
            v->target=w0&0x3FFFFFFFu;
            v->flags =w0&0xC0000000u;
            v->value =(vo>=0)? a->rd(m,(size_t)vo) : (uint32_t)k;
            if(p->float_times && e->kind==NK_THEME && vo>=0) v->value=f2fx(v->value);
            if(e->kind==NK_ROUTER) v->value=0;   /* a layer has no value (the model's 0) */
        }
    }
    free(offs);
    out->node=nd; out->nnode=cn; out->mem=mm; out->nmem=(int)tot;
    return 0;
}

int dare_s3_read(DareTree *t, int bank, DareS3 *out)
{
    if(!t || bank<0 || bank>=t->nn || !out) return 1;
    memset(out,0,sizeof *out);
    if(t->nd[bank].kind!=DN_BANK) return 1;
    expand_bank(t,bank);
    if(!t->nd[bank].ok) return 1;
    Arch *a=arch_of(t,bank);
    if(arch_load(a) || s3_scan(a,t->nd[bank].base,out)) return 1;
    /* the tree's node for the same record resolved its event already; both runs are in record order */
    const Node *b=&t->nd[bank];
    for(int i=0, j=0; i<out->nnode; i++){
        while(j<b->noden && t->nd[b->node0+j].rec<out->node[i].rec) j++;
        if(j<b->noden && t->nd[b->node0+j].rec==out->node[i].rec) out->node[i].name=t->nd[b->node0+j].name;
    }
    return 0;
}

void dare_s3_free(DareS3 *s)
{
    if(!s) return;
    free(s->node); free(s->mem);
    s->node=NULL; s->mem=NULL; s->nnode=s->nmem=0;
}

typedef struct { long out, res, fail; } Tally;

static void leaf_write(DareTree *t, int L, const char *bdir, const char *bname,
                       FILE *mf, Tally *c)
{
    const Node *e=&t->nd[L];
    c->res++;
    long bodyn=0; const uint8_t *body=leaf_body(t,L,&bodyn);
    const char *ev=e->name;
    const char *src = e->inlined ? (e->inl_abs>=0? "maps":"-") : (e->cont? e->cont : "-");
    char outrel[160]="-";
    if(body){
        char rn[64]="";
        if(e->rname){ snprintf(rn,sizeof(rn),"%s",e->rname); char *dot=strrchr(rn,'.'); if(dot)*dot=0; }
        char stem[200];
        /* a record that names itself is written under that name, numbered where the bank plays
         * one container many times; every other dialect keeps the Id-and-event stem */
        if(e->fname){
            char fn[64]; snprintf(fn,sizeof fn,"%s",e->fname); { char *d2=strrchr(fn,'.'); if(d2) *d2=0; }
            int w=2; for(unsigned q=e->nsame; q>=100; q/=10) w++;   /* 1_1_01, never 1_1_1 beside 1_1_2 */
            if(e->nsame>1) snprintf(stem,sizeof(stem),"%s_%0*u",fn,w,(unsigned)e->seq+1);
            else           snprintf(stem,sizeof(stem),"%s",fn);
        } else
            snprintf(stem,sizeof(stem),"%08x_%s",e->id,(*ev!='-')?ev:(rn[0]?rn:bname));
        char safe[200]; safe_name(stem,safe,sizeof(safe));
        char opath[1500];
        if(e->ck==DK_VORBIS || e->ck==DK_XMA1 || e->ck==DK_DSP || e->ck==DK_CWAV){
            const char *ext = e->ck==DK_VORBIS? "ogg" :
                              e->ck==DK_DSP?    "dsp" :
                              e->ck==DK_CWAV?   "bcwav" : "xma";
            snprintf(opath,sizeof(opath),"%s%c%s.%s",bdir,SEP,safe,ext);
            FILE *o=fopen(opath,"wb");
            if(o && fwrite(body,1,(size_t)bodyn,o)==(size_t)bodyn && !fclose(o)){
                snprintf(outrel,sizeof(outrel),"%s.%s",safe,ext); c->out++;
            } else { if(o) fclose(o); c->fail++; }
        } else if(e->ck==DK_XMA2){
            snprintf(opath,sizeof(opath),"%s%c%s.xma",bdir,SEP,safe);
            if(dare_write_xma(opath,body,(uint32_t)bodyn,(int)e->ch,
                              (int)(e->rate? e->rate:22050),e->frames)){
                snprintf(outrel,sizeof(outrel),"%s.xma",safe); c->out++;
            } else c->fail++;
        } else if(e->ck==DK_ATRAC3){
            snprintf(opath,sizeof(opath),"%s%c%s.at3",bdir,SEP,safe);
            if(!dare_write_at3(opath,body,(uint32_t)bodyn,(int)e->ch,
                               (int)(e->rate? e->rate:22050),e->frames)){
                snprintf(outrel,sizeof(outrel),"%s.at3",safe); c->out++;
            } else c->fail++;
        } else if(e->ck==DK_PCM){
            snprintf(opath,sizeof(opath),"%s%c%s.wav",bdir,SEP,safe);
            if(!dare_write_wav(opath,(const int16_t*)body,(size_t)(bodyn/2),
                               (int)e->ch,(int)(e->rate? e->rate:22050))){
                snprintf(outrel,sizeof(outrel),"%s.wav",safe); c->out++;
            } else c->fail++;
        } else if(e->ck==DK_UBI_V || e->ck==DK_XBOX_IMA || e->ck==DK_ADPCM8 || e->ck==DK_PSADPCM
                  || e->ck==DK_STREAM){
            int ns=0,c2=1,r2=0; int16_t *pcm=NULL;
            /* a whole-file or Double Agent MultiTrack writes every layer: they are concurrent tiers
             * the game crossfades, and a port has to rebuild the container from all of them */
            int whole = e->ck==DK_STREAM && (arch_of(t,L)->p->flags & (PF_MTT_WHOLE|PF_MUS_TRACK));
            int nlay = whole? dare_tree_stream_layers(t,L) : 0;
            if(whole && nlay>1){
                int okc=0;
                for(int ly=0; ly<nlay; ly++){
                    if(dare_tree_decode_layer(t,L,ly,&pcm,&ns,&c2,&r2)){ c->fail++; continue; }
                    snprintf(opath,sizeof(opath),"%s%c%s_L%d.wav",bdir,SEP,safe,ly);
                    if(!dare_write_wav(opath,pcm,(size_t)ns,c2,r2)){ okc++; c->out++; } else c->fail++;
                    free(pcm); pcm=NULL;
                }
                if(okc) snprintf(outrel,sizeof(outrel),"%s_L0.wav",safe);
            } else
            if(!dare_tree_decode(t,L,&pcm,&ns,&c2,&r2)){
                snprintf(opath,sizeof(opath),"%s%c%s.wav",bdir,SEP,safe);
                if(!dare_write_wav(opath,pcm,(size_t)ns,c2,r2)){
                    snprintf(outrel,sizeof(outrel),"%s.wav",safe); c->out++;
                } else c->fail++;
            } else c->fail++;
            free(pcm);
        } else c->fail++;
    } else c->fail++;
    if(mf) fprintf(mf,"%s\t%u\t0x%08x\t%u\t%u\t%u\t%u\t%u\t%u\t%s\t%s\t0x%x\t%s\t%s\t%u\t%u\t%s\n",
                   bname,e->rec,e->id,e->etype,e->codec,e->ch,e->rate,e->frames,e->size,
                   e->inlined?"inline":"external",src,e->off,ev,outrel,
                   e->loop_start,e->loop_frames,e->fname? e->fname : "-");
}

/* events.tsv (§1) and nodes.tsv (one row per §3 member, SILENCE rows with their length), for a port
 * rebuilding the bank; only where the node layer is decoded */
static const char* nk_name(int k){
    static const char *n[8]={"OTHER","RANDOM","SWITCH","THEME","SEQUENCE","MULTITRACK","MULTILAYER","SILENCE"};
    return (k>=0 && k<8)? n[k] : "OTHER";
}
static void struct_write(DareTree *t, int b, FILE *ef, FILE *nf)
{
    Arch *a=arch_of(t,b); const DareProfile *p=a->p;
    if(!p->o_s3off || !t->nd[b].ok || arch_load(a)) return;
    uint32_t base=t->nd[b].base;
    const uint8_t *blk=a->d+base;
    uint32_t grpOff=a->rd(blk,0x04), grpCnt=a->rd(blk,0x08), resOff=a->rd(blk,0x0C), resCnt=a->rd(blk,0x10);
    uint32_t s4Off, s3Off, s3Size, s3Gap;
    blk_sections(blk,p->flags,a->rd,&s3Off,&s3Size,&s4Off,&s3Gap);
    if(!resCnt || !grpCnt) return;
    long s1s=((long)resOff-(long)grpOff)/(long)grpCnt, s2s=((long)s3Off-(long)resOff)/(long)resCnt;
    const uint8_t *s1=blk+grpOff, *s2=blk+resOff;
    const char *bn=t->nd[b].name;
    /* the tree already resolved a name per record; reuse it rather than re-deriving */
    const char **nm=(const char**)calloc(resCnt,sizeof(char*));
    if(!nm) return;
    for(int k=0;k<t->nd[b].leafn;k++){ const Node *e=&t->nd[t->nd[b].leaf0+k]; if(e->rec<resCnt) nm[e->rec]=e->name; }
    for(int k=0;k<t->nd[b].noden;k++){ const Node *e=&t->nd[t->nd[b].node0+k]; if(e->rec<resCnt) nm[e->rec]=e->name; }
    #define ETN(et) ((et)==1? "SAMPLE" : ((et)<16? nk_name(p->nkind[et]) : "OTHER"))
    for(uint32_t g=0; g<grpCnt && ef; g++){
        const uint8_t *e=s1+(size_t)g*(size_t)s1s;
        uint32_t id=a->rd(e,0), kind=a->rd(e,4), ref=a->rd(e,8), r=ref&0x3FFFFFFFu;
        if(kind==1 || !(p->flags & PF_EVT_COUNTED)){
            uint32_t et= r<resCnt? a->rd(s2+(size_t)r*(size_t)s2s,4) : 0;
            const char *en=t->ux? dare_uax_name(t->ux,id) : NULL;
            fprintf(ef,"%s\t%u\t0x%08x\tplay\t%u\t0x%08x\t%s\t0x%x\t%s\t-\t-\n",bn,g,id,r,
                    r<resCnt? a->rd(s2+(size_t)r*(size_t)s2s,0) : 0, r<resCnt? ETN(et) : "-",
                    ref&0xC0000000u, en? en : (r<resCnt && nm[r])? nm[r] : "-");
        } else {
            /* 2 stops the event at a §1 index; 4 is StopGo, which then starts the one at +0x0C; 10 sets
             * a volume */
            const char *kn = kind==2? "stop" : kind==3? "stopall" : kind==4? "stopgo" : kind==10? "volume" : "other";
            uint32_t tid = r<grpCnt? a->rd(s1+(size_t)r*(size_t)s1s,0) : 0;
            const char *en=t->ux? dare_uax_name(t->ux,id) : NULL;
            char go[40]="-\t-";
            if(kind==4 && s1s>=0x10){ uint32_t gr=a->rd(e,0x0C)&0x3FFFFFFFu; snprintf(go,sizeof go,"%u\t0x%08x",gr,gr<grpCnt? a->rd(s1+(size_t)gr*(size_t)s1s,0) : 0); }
            fprintf(ef,"%s\t%u\t0x%08x\t%s\t%u\t0x%08x\tEVENT\t0x%x\t%s\t%s\n",bn,g,id,kn,r,tid,ref&0xC0000000u,en? en : "-",go);
        }
    }
    if(nf){
        DareS3 cs; memset(&cs,0,sizeof cs);
        s3_scan(a,base,&cs);
        for(int j=0;j<cs.nnode;j++){
            const DareS3Node *n=&cs.node[j];
            const char *ev=(n->rec<resCnt && nm[n->rec])? nm[n->rec] : "-";
            for(int k=0;k<n->members;k++){
                const DareS3Member *m=&cs.mem[n->member0+k];
                uint32_t tg=m->target, tet= tg<resCnt? a->rd(s2+(size_t)tg*(size_t)s2s,4) : 0;
                char vt[48];
                switch(n->kind){
                    case NK_RANDOM: snprintf(vt,sizeof vt,"%.2f%%",m->value*100.0/65536.0); break;
                    case NK_THEME:  snprintf(vt,sizeof vt,"%.3fs",(int32_t)m->value/65536.0); break;
                    case NK_SWITCH: snprintf(vt,sizeof vt,"case %u",m->value); break;
                    case NK_SEQUENCE: snprintf(vt,sizeof vt,"step %d",k); break;
                    default: snprintf(vt,sizeof vt,"-"); break;
                }
                fprintf(nf,"%s\t%u\t0x%08x\t%u\t%s\t%d\t%d\t%u\t0x%08x\t%s\t%u\t%s\t0x%x\t%s\n",
                        bn,n->rec,n->id,n->etype,nk_name(n->kind),n->members,k,tg,
                        tg<resCnt? a->rd(s2+(size_t)tg*(size_t)s2s,0) : 0, tg<resCnt? ETN(tet) : "-",
                        m->value,vt,m->flags,ev);
            }
        }
        dare_s3_free(&cs);
        /* SILENCE has no §3 body: one row with its length */
        int os=p->o_silence? p->o_silence : 0x1c;
        for(uint32_t i=0;i<resCnt;i++){
            const uint8_t *r=s2+(size_t)i*(size_t)s2s; uint32_t et=a->rd(r,4);
            if(et>=16 || p->nkind[et]!=NK_SILENCE) continue;
            uint32_t v=a->rd(r,(size_t)os);
            fprintf(nf,"%s\t%u\t0x%08x\t%u\tSILENCE\t0\t-\t-\t-\t-\t%u\t%.3fs\t0x0\t%s\n",
                    bn,i,a->rd(r,0),et,v,v/65536.0,nm[i]? nm[i] : "-");
        }
    }
    #undef ETN
    free(nm);
}

static void bank_write(DareTree *t, int b, const char *out_dir, FILE *mf, Tally *c, FILE *ef, FILE *nf)
{
    expand_bank(t,b);
    if(!t->nd[b].ok) return;
    struct_write(t,b,ef,nf);
    char bdir[1300]; snprintf(bdir,sizeof(bdir),"%s%c%s",out_dir,SEP,t->nd[b].name);
    mkdir_p(bdir);
    Tally k={0,0,0};
    for(int i=0;i<t->nd[b].leafn;i++) leaf_write(t,t->nd[b].leaf0+i,bdir,t->nd[b].name,mf,&k);
    dare_log(DARE_LOG_INFO,"  %-18s events=%-4u resources=%-5u -> %ld file%s\n",
             t->nd[b].name,t->nd[b].grpCnt,t->nd[b].resCnt,k.out,k.out==1?"":"s");
    c->out+=k.out; c->res+=k.res; c->fail+=k.fail;
}

int dare_tree_write(DareTree *t, int node, const char *out_dir)
{
    if(!t || node<0 || node>=t->nn || !out_dir) return 1;
    int kind=t->nd[node].kind;
    /* N archive extracts into N subdirectories, each with its own manifest.tsv: the same files
     * an archive extract writes, so the bank column keeps one meaning */
    if(kind==DN_FOLDER){
        expand_folder(t,node);
        int k0=t->nd[node].kid0, kn=t->nd[node].kidn, any=0, bad=0;
        for(int i=0;i<kn;i++){
            int k=k0+i;
            if(t->nd[k].kind==DN_FOLDER) expand_folder(t,k); else expand_archive(t,k);
            /* a container that reported its own error still counts, so a folder of nothing but
             * those does not exit 0 */
            if(!t->nd[k].kidn){ bad += t->nd[k].kind==DN_ARCHIVE; continue; }
            char sub[1300]; snprintf(sub,sizeof(sub),"%s%c%s",out_dir,SEP,t->nd[k].name);
            if(dare_tree_write(t,k,sub)) bad++; else any=1;
            if(t->nd[k].kind==DN_ARCHIVE) arch_drop(arch_of(t,k));
        }
        return (any || !bad)? 0 : 1;
    }
    mkdir_p(out_dir);
    if(kind==DN_LEAF){
        int b=bank_of(t,node);
        Tally k={0,0,0};
        leaf_write(t,node,out_dir,b>=0? t->nd[b].name : "leaf",NULL,&k);
        return k.out? 0 : 1;
    }
    char mpath[1300]; snprintf(mpath,sizeof(mpath),"%s%cmanifest.tsv",out_dir,SEP);
    FILE *mf=fopen(mpath,"w");
    if(!mf){ dare_log(DARE_LOG_ERR,"extract: cannot write %s\n",mpath); return 1; }
    fprintf(mf,"bank\trec\tid\tetype\tcodec\tch\trate\tframes\tsize\tstorage\tsource"
               "\toffset\tevent\tout\tloop_start\tloop_frames\tname\n");
    Tally c={0,0,0};
    if(kind==DN_GROUP || kind==DN_NODE || kind==DN_EVENT){
        int b=bank_of(t,node);
        const char *bname = b>=0? t->nd[b].name : "leaf";
        int n=dare_tree_leaves(t,node,NULL,0);
        int *lv=(int*)malloc(sizeof(int)*(size_t)(n>0?n:1));
        if(lv){
            n=dare_tree_leaves(t,node,lv,n);
            for(int i=0;i<n;i++) leaf_write(t,lv[i],out_dir,bname,mf,&c);
            free(lv);
        }
    } else {
        /* the composition files only where the dialect's node layer is decoded */
        FILE *ef=NULL, *nf=NULL;
        if(arch_of(t,node)->p && arch_of(t,node)->p->o_s3off){
            char ep[1300], np[1300];
            snprintf(ep,sizeof ep,"%s%cevents.tsv",out_dir,SEP); snprintf(np,sizeof np,"%s%cnodes.tsv",out_dir,SEP);
            if((ef=fopen(ep,"w"))) fprintf(ef,"bank\tindex\tid\taction\ttarget\ttarget_id\ttarget_kind\tflags\tevent\tgo\tgo_id\n");
            if((nf=fopen(np,"w"))) fprintf(nf,"bank\trec\tid\tetype\tkind\tmembers\tmember\ttarget\ttarget_id"
                                              "\ttarget_kind\tvalue\tvalue_text\tflags\tevent\n");
        }
        if(kind==DN_BANK) bank_write(t,node,out_dir,mf,&c,ef,nf);
        else {
            expand_archive(t,node);
            int k0=t->nd[node].kid0, kn=t->nd[node].kidn;
            for(int i=0;i<kn;i++) bank_write(t,k0+i,out_dir,mf,&c,ef,nf);
        }
        if(ef) fclose(ef);
        if(nf) fclose(nf);
    }
    fclose(mf);
    ext_drop(t);
    dare_log(DARE_LOG_INFO,"extracted %ld of %ld leaves (%ld unresolved) -> %s\n",
             c.out,c.res,c.fail,out_dir);
    return 0;
}
