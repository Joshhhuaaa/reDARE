/* reDARE CLI: verb dispatch and the encode/decode front-ends. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>
#include "dare.h"
#include "proj.h"
#include "ops.h"

#ifdef _WIN32
  #include <windows.h>
  #define PATHSEP '\\'
#else
  #include <dirent.h>
  #define PATHSEP '/'
#endif

static uint16_t wav_g16(const unsigned char *p){ return (uint16_t)(p[0]|(p[1]<<8)); }
static uint32_t wav_g32(const unsigned char *p){ return (uint32_t)(p[0]|(p[1]<<8)|(p[2]<<16)|((uint32_t)p[3]<<24)); }

static int read_wav_pcm16(const char *path, int16_t **pcm, long *frames, int *channels, int *rate)
{
    FILE *f = fopen(path, "rb"); if (!f){ fprintf(stderr,"encode: cannot open %s\n",path); return 1; }
    fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
    if (n<44){ fclose(f); fprintf(stderr,"encode: %s too small for WAV\n",path); return 1; }
    unsigned char *d=(unsigned char*)malloc((size_t)n);
    if (!d || fread(d,1,(size_t)n,f)!=(size_t)n){ fclose(f); free(d); fprintf(stderr,"encode: read %s failed\n",path); return 1; }
    fclose(f);
    if (memcmp(d,"RIFF",4)||memcmp(d+8,"WAVE",4)){ free(d); fprintf(stderr,"encode: %s is not a WAV\n",path); return 1; }
    long o=12; int ch=0,rt=0,bits=0; long doff=0,dlen=0;
    while (o+8<=n){
        unsigned long sz=wav_g32(d+o+4); long body=o+8;
        if (!memcmp(d+o,"fmt ",4) && body+16<=n){
            unsigned fmt=wav_g16(d+body); ch=(int)wav_g16(d+body+2);
            rt=(int)wav_g32(d+body+4); bits=(int)wav_g16(d+body+14);
            if (fmt!=1){ free(d); fprintf(stderr,"encode: only PCM WAV supported (fmt=%u)\n",fmt); return 1; }
        } else if (!memcmp(d+o,"data",4)){ doff=body; dlen= (unsigned long long)sz>(unsigned long long)(n-body)? n-body : (long)sz; }
        if ((unsigned long long)sz+(sz&1)>(unsigned long long)(n-body)) break;
        o=body+(long)sz+((long)sz&1);
    }
    if (bits!=16||!doff||ch<1||ch>2){ free(d); fprintf(stderr,"encode: need 16-bit mono/stereo PCM\n"); return 1; }
    if (doff+dlen>n) dlen=n-doff;
    long fr=dlen/(2*ch);
    int16_t *buf=(int16_t*)malloc((size_t)fr*ch*2); if(!buf){ free(d); return 1; }
    memcpy(buf,d+doff,(size_t)fr*ch*2); free(d);
    *pcm=buf; *frames=fr; *channels=ch; *rate=rt;
    return 0;
}

typedef enum { P_MUSIC_SS0, P_DIALOGUE_LS0, P_MUSIC_LS0, P_STREAM_SS0 } Profile;

static long long g_meta1c   = -1;     /* dialogue-ls0: +0x1C metadata word */
static const char *g_tmpl   = NULL;   /* music-ls0: -template src.LS0      */
static uint8_t       *g_tmpl_buf   = NULL;  /* loaded template bytes              */
static const uint8_t **g_tmpl_hdrs = NULL;  /* per-bank 28-byte header pointers    */
static int            g_tmpl_count = 0;
static int g_layers         = 3;      /* stream-ss0: layers per container (list mode) */
static int g_layers_set     = 0;      /* user passed -layers explicitly (folder-mode assert) */
static int g_wav            = 0;      /* extract: -wav, convert carved .xma/.ogg through ffmpeg */
static const char *g_parts  = NULL;   /* theme: -parts 1,2,3,4 (MultiTrack numbers in play order) */
static const char *g_levels = NULL;   /* theme: -levels t0,t1,t2 (dB, every MultiTrack) */
static const char *g_stream = "STREAM.SS0";   /* theme: -stream <file beside the container> */
static int g_nocues         = 0;      /* theme: -nocues */

/* music-ls0 -template: each bank's 28-byte header from a source .LS0, so the voice encoder can copy
 * the decoder-ignored soft bytes (byte-exact rebuild) */
static int load_template(const char *path){
    FILE *f=fopen(path,"rb"); if(!f){ fprintf(stderr,"music-ls0: cannot open template %s\n",path); return 1; }
    fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
    if(n<=0){ fclose(f); return 1; }
    g_tmpl_buf=(uint8_t*)malloc((size_t)n);
    if(!g_tmpl_buf || fread(g_tmpl_buf,1,(size_t)n,f)!=(size_t)n){ fclose(f); free(g_tmpl_buf); g_tmpl_buf=NULL; return 1; }
    fclose(f);
    int cap=64; g_tmpl_hdrs=(const uint8_t**)malloc(sizeof(uint8_t*)*cap); g_tmpl_count=0;
    for(long p=0; p+28<=n; ){
        if(dare_is_ubi_v(g_tmpl_buf+p, n-p)){
            int be=(g_tmpl_buf[p]==3);
            int nes = be ? ((g_tmpl_buf[p+14]<<8)|g_tmpl_buf[p+15]) : (g_tmpl_buf[p+14]|(g_tmpl_buf[p+15]<<8));
            float g; memcpy(&g, g_tmpl_buf+p+4, 4);
            if(nes>0 && nes<=64 && g>=1.0e-4f && g<16.0f){
                if(g_tmpl_count==cap){ cap*=2; g_tmpl_hdrs=(const uint8_t**)realloc(g_tmpl_hdrs,sizeof(uint8_t*)*cap); }
                g_tmpl_hdrs[g_tmpl_count++]=g_tmpl_buf+p; p+=28; continue;
            }
        }
        p++;
    }
    printf("music-ls0: template %s -> %d bank header(s)\n", path, g_tmpl_count);
    return 0;
}
static void free_template(void){ free(g_tmpl_buf); free((void*)g_tmpl_hdrs); g_tmpl_buf=NULL; g_tmpl_hdrs=NULL; g_tmpl_count=0; }

static int encode_one_bank(FILE *o, Profile prof, const char *in, int idx)
{
    int16_t *pcm=NULL; long frames=0; int ch=0,rate=0;
    if (read_wav_pcm16(in,&pcm,&frames,&ch,&rate)) return 1;
    uint8_t *bank=NULL; size_t bn=0; int rc;
    if (prof==P_MUSIC_LS0){
        const uint8_t *tmpl = (idx < g_tmpl_count) ? g_tmpl_hdrs[idx] : NULL;
        rc=stream_encode_voice_bank(pcm,frames,ch,tmpl,&bank,&bn);
    } else if (prof==P_DIALOGUE_LS0){
        uint32_t mm=(g_meta1c>=0)?(uint32_t)g_meta1c:0u;
        rc=codec8_encode_bank_voice(pcm,frames,ch,rate,mm,&bank,&bn);
    } else { /* P_MUSIC_SS0 */
        rc=codec8_encode_bank(pcm,frames,ch,rate,&bank,&bn);
    }
    free(pcm);
    if (rc||!bank){ fprintf(stderr,"encode: failed on %s\n",in); free(bank); return 1; }
    size_t wn=fwrite(bank,1,bn,o); free(bank);
    if (wn!=bn){ fprintf(stderr,"encode: short write on %s\n",in); return 1; }
    printf("  bank %02d: %ld frames ch=%d %d Hz (%zu bytes) <- %s\n",idx,frames,ch,rate,bn,in);
    return 0;
}

static int name_is_wav(const char *name){
    const char *dot=strrchr(name,'.'); if(!dot) return 0;
    return !strcasecmp(dot,".wav");
}
static int cmp_str(const void*a,const void*b){ return strcmp(*(const char* const*)a,*(const char* const*)b); }

static int list_wavs(const char *dir, char ***out, int *count){
    char **names=NULL; int nn=0,cap=0;
#ifdef _WIN32
    char pat[1024]; snprintf(pat,sizeof(pat),"%s\\*.wav",dir);
    WIN32_FIND_DATAA fd; HANDLE h=FindFirstFileA(pat,&fd);
    if(h!=INVALID_HANDLE_VALUE){ do{
        char p[1100]; snprintf(p,sizeof(p),"%s\\%s",dir,fd.cFileName);
        if(nn>=cap){cap=cap?cap*2:32; names=(char**)realloc(names,(size_t)cap*sizeof(char*));}
        names[nn++]=strdup(p);
    }while(FindNextFileA(h,&fd)); FindClose(h); }
#else
    DIR *dp=opendir(dir); if(!dp) return 1; struct dirent *de;
    while((de=readdir(dp))){ if(!name_is_wav(de->d_name)) continue;
        char p[1100]; snprintf(p,sizeof(p),"%s/%s",dir,de->d_name);
        if(nn>=cap){cap=cap?cap*2:32; names=(char**)realloc(names,(size_t)cap*sizeof(char*));}
        names[nn++]=strdup(p);
    } closedir(dp);
#endif
    if(nn==0){ free(names); return 1; }
    qsort(names,(size_t)nn,sizeof(char*),cmp_str);
    *out=names; *count=nn; return 0;
}

/* inputs: one folder (filename order = bank order) or an explicit WAV list */
static int encode_bank_list(Profile prof, const char **inputs, int ninputs, const char *out){
    char **owned=NULL; const char **files=inputs; int nf=ninputs;
    if (ninputs==1 && !name_is_wav(inputs[0])){      /* a folder */
        if (list_wavs(inputs[0],&owned,&nf)){ fprintf(stderr,"encode: no *.wav in %s\n",inputs[0]); return 1; }
        files=(const char**)owned;
    }
    if (prof==P_MUSIC_LS0 && g_tmpl && load_template(g_tmpl)){
        if(owned){ for(int i=0;i<nf;i++) free(owned[i]); free(owned); }
        return 1;
    }
    FILE *o=fopen(out,"wb"); if(!o){ fprintf(stderr,"encode: cannot write %s\n",out); free_template(); return 1; }
    int err=0; for(int i=0;i<nf;i++) if(encode_one_bank(o,prof,files[i],i)){ err=1; break; }
    fclose(o);
    if(owned){ for(int i=0;i<nf;i++) free(owned[i]); free(owned); }
    free_template();
    if(err){ remove(out); return 1; }
    printf("encoded %d bank%s -> %s\n",nf,nf==1?"":"s",out);
    return 0;
}

static int write_one_container(FILE *o, const char **layer_paths, int nl, int cidx){
    if(nl<1||nl>8){ fprintf(stderr,"stream-ss0: container %d has %d layers (need 1..8)\n",cidx,nl); return 1; }
    int16_t *pcm[8]={0}; long frm[8]={0}; int chs[8]={0}; int err=0;
    for(int L=0;L<nl;L++){ int rt; if(read_wav_pcm16(layer_paths[L],&pcm[L],&frm[L],&chs[L],&rt)){ err=1; break; } }
    if(!err){
        uint8_t *buf=NULL; size_t bn=0;
        int rc=stream_encode_container((const int16_t* const*)pcm,frm,chs,nl,&buf,&bn);
        if(!rc&&buf){
            size_t wn=fwrite(buf,1,bn,o);
            uint8_t pad[4]={0}; long padn=((4-(long)(bn&3))&3); if(padn) fwrite(pad,1,(size_t)padn,o);
            if(wn!=bn){ err=1; } else printf("  container %03d: %ld frames x %d layers (%zu bytes +%ld pad)\n",cidx,frm[0],nl,bn,padn);
            free(buf);
        } else { fprintf(stderr,"stream-ss0: encode failed on container %d\n",cidx); err=1; }
    }
    for(int L=0;L<nl;L++) free(pcm[L]);
    return err;
}

static int encode_stream_list(const char **inputs, int ninputs, const char *out){
    int nl=g_layers;
    if(nl<1||nl>8){ fprintf(stderr,"stream-ss0: bad layer count %d\n",nl); return 1; }
    if(ninputs%nl){ fprintf(stderr,"stream-ss0: %d inputs not a multiple of %d layers (use a folder, or set -layers)\n",ninputs,nl); return 1; }
    int ncont=ninputs/nl;
    FILE *o=fopen(out,"wb"); if(!o){ fprintf(stderr,"stream-ss0: cannot write %s\n",out); return 1; }
    int err=0;
    for(int c=0;c<ncont&&!err;c++) err=write_one_container(o,&inputs[c*nl],nl,c);
    fclose(o);
    if(err){ remove(out); return 1; }
    printf("encoded %d container%s (%d layers each) -> %s\n",ncont,ncont==1?"":"s",nl,out);
    return 0;
}

/* cXXX_lX basename convention: c003_l1.wav -> (3,1); numbers need not be zero-padded */
static int parse_clayer(const char *path, long *cc, long *ll){
    const char *base=path; for(const char*s=path;*s;s++) if(*s=='/'||*s=='\\') base=s+1;
    for(const char *p=base; *p; p++){
        if((*p=='c'||*p=='C') && p[1]>='0' && p[1]<='9'){
            const char *q=p+1; long c=0; while(*q>='0'&&*q<='9'){ c=c*10+(*q-'0'); q++; }
            if(*q=='_' && (q[1]=='l'||q[1]=='L') && q[2]>='0' && q[2]<='9'){
                const char *r=q+2; long l=0; while(*r>='0'&&*r<='9'){ l=l*10+(*r-'0'); r++; }
                *cc=c; *ll=l; return 1;
            }
        }
    }
    return 0;
}

typedef struct { long c, l; char *path; } SLayer;
static int cmp_slayer(const void *a, const void *b){
    const SLayer *x=a, *y=b;
    if(x->c!=y->c) return x->c<y->c? -1:1;
    if(x->l!=y->l) return x->l<y->l? -1:1;
    return 0;
}

/* layers per container come from the names; -layers, if given, is only asserted */
static int encode_stream_folder(const char *dir, const char *out){
    char **names=NULL; int nf=0;
    if(list_wavs(dir,&names,&nf)){ fprintf(stderr,"stream-ss0: no *.wav in %s\n",dir); return 1; }
    SLayer *S=(SLayer*)malloc((size_t)nf*sizeof(SLayer)); int ns=0, skipped=0;
    for(int i=0;i<nf;i++){
        long c,l;
        if(parse_clayer(names[i],&c,&l)){ S[ns].c=c; S[ns].l=l; S[ns].path=names[i]; ns++; }
        else { fprintf(stderr,"stream-ss0: skip (no cXXX_lX) %s\n",names[i]); free(names[i]); skipped++; }
    }
    free(names);
    if(ns==0){ free(S); fprintf(stderr,"stream-ss0: nothing in %s matches the cXXX_lX convention\n",dir); return 1; }
    qsort(S,(size_t)ns,sizeof(SLayer),cmp_slayer);

    FILE *o=fopen(out,"wb");
    if(!o){ fprintf(stderr,"stream-ss0: cannot write %s\n",out); for(int i=0;i<ns;i++) free(S[i].path); free(S); return 1; }
    int err=0, ncont=0, i=0;
    while(i<ns && !err){
        long cur=S[i].c; const char *lp[8]; int nl=0; int j=i;
        while(j<ns && S[j].c==cur){
            if(nl>=8){ fprintf(stderr,"stream-ss0: container %ld: >8 layers, extra ignored\n",cur); j++; continue; }
            if(S[j].l!=nl) fprintf(stderr,"stream-ss0: container %ld: layer %ld out of sequence (expected l%d)\n",cur,S[j].l,nl);
            lp[nl++]=S[j].path; j++;
        }
        if(g_layers_set && nl!=g_layers)
            fprintf(stderr,"stream-ss0: container %ld has %d layers but -layers %d was given\n",cur,nl,g_layers);
        err=write_one_container(o,lp,nl,ncont);
        ncont++; i=j;
    }
    fclose(o);
    for(int k=0;k<ns;k++) free(S[k].path);
    free(S);
    if(err){ remove(out); return 1; }
    printf("encoded %d container%s from %s (%d file%s skipped) -> %s\n",
           ncont,ncont==1?"":"s",dir,skipped,skipped==1?"":"s",out);
    return 0;
}

static uint8_t *read_all_mus(const char *p, long *n){
    FILE *f=fopen(p,"rb"); if(!f) return NULL;
    fseek(f,0,SEEK_END); long z=ftell(f); fseek(f,0,SEEK_SET);
    uint8_t *b=(uint8_t*)malloc(z>0?(size_t)z:1);
    if(b && fread(b,1,(size_t)z,f)!=(size_t)z){ free(b); b=NULL; }
    fclose(f); *n=z; return b;
}
/* DA v2 Xbox mus_*.SS2: every layered track (one WAV per layer) and every stinger between them.
 * -1: not a music file (no track in it). */
static int do_decode_da_mus(const char *in, const char *outbase, int rate){
    long n=0; uint8_t *b=read_all_mus(in,&n); if(!b) return -1;
    DareMusTrack t[16]; int nt=dare_da_mus_scan(b,n,t,16);
    if(nt<1){ free(b); return -1; }
    int bad=0, nst=0, nl_all=0;
    for(int k=0;k<nt;k++){
        DareBank *bk=NULL; int nl=0;
        if(dare_decode_da_mus(b+t[k].off,n-t[k].off,rate,&bk,&nl)){
            fprintf(stderr,"decode: %s: music track at 0x%lx damaged\n",in,t[k].off); bad=1; continue; }
        for(int i=0;i<nl;i++){ char path[1100];
            if(nt==1) snprintf(path,sizeof(path),"%s_layer%d.wav",outbase,i+1);
            else      snprintf(path,sizeof(path),"%s_track%d_layer%d.wav",outbase,k+1,i+1);
            dare_write_wav(path,bk[i].pcm,bk[i].nsamp,bk[i].channels,bk[i].sample_rate);
            free(bk[i].pcm); }
        free(bk); nl_all+=nl;
    }
    /* stingers: type-5 streams on 0x800 outside the tracks, each up to the next start */
    long starts[512]; int ns=0;
    for(long o=0;o+28<=n && ns<512;o+=0x800){
        int in_track=0;
        for(int k=0;k<nt;k++) if(o>=t[k].off && o<t[k].off+(long)t[k].size) in_track=1;
        if(!in_track && dare_is_ubi_v(b+o,n-o)) starts[ns++]=o;
    }
    for(int j=0;j<ns;j++){
        long e=(j+1<ns)?starts[j+1]:n;
        for(int k=0;k<nt;k++) if(t[k].off>starts[j] && t[k].off<e) e=t[k].off;
        while(e>starts[j]+28 && b[e-1]==0) e--;
        int nsm=0,ch=0; int16_t *pc=dare_decode_ubi_v(b+starts[j],e-starts[j],&nsm,&ch);
        if(!pc) continue;
        char path[1100]; snprintf(path,sizeof(path),"%s_stinger%d.wav",outbase,++nst);
        dare_write_wav(path,pc,(size_t)nsm,ch,rate>0?rate:32000); free(pc);
    }
    free(b);
    printf("decoded DA music: %d track%s (%d layers), %d stinger%s -> %s_*.wav\n",
           nt,nt==1?"":"s",nl_all,nst,nst==1?"":"s",outbase);
    return bad?1:0;
}
static int do_decode(const char *in, const char *outbase, int rate){
    FILE *f=fopen(in,"rb"); if(!f){ fprintf(stderr,"decode: cannot open %s\n",in); return 1; }
    unsigned char h[4]={0}; size_t g=fread(h,1,4,f); fclose(f);
    if(g>=4 && h[0]==2 && h[1]==0){ return dare_extract_stream(in,outbase); }     /* STREAM.SS0 */
    if(g>=4 && (h[0]==7 || h[0]==5) && h[1]==0 && h[2]==0 && h[3]==0){
        int r=do_decode_da_mus(in,outbase,rate); if(r>=0) return r;
    }
    if(g>=4 && h[0]==7 && h[1]==0 && h[2]==0 && h[3]==0){
        fprintf(stderr,"decode: %s is a MAPS.SM0/LM0 directory -- use `extract` instead.\n",in); return 1;
    }
    DareResult res;
    int rc=dare_decode_file(in,rate,&res);
    if(rc){ fprintf(stderr,"decode: failed (%d) on %s\n",rc,in); return 1; }
    for(int i=0;i<res.count;i++){
        char path[1100];
        if(res.count==1) snprintf(path,sizeof(path),"%s.wav",outbase);
        else             snprintf(path,sizeof(path),"%s_bank%02d.wav",outbase,i);
        dare_write_wav(path,res.banks[i].pcm,res.banks[i].nsamp,res.banks[i].channels,
                       res.banks[i].sample_rate?res.banks[i].sample_rate:36000);
    }
    printf("decoded %d bank%s -> %s\n",res.count,res.count==1?"":"s",outbase);
    dare_free(&res);
    return 0;
}

/* -wav shells out to ffmpeg when present (no XMA/Ogg/ATRAC3 decoder here); the carved originals
 * are kept. XMA's leading 576 samples are encoder priming. */
#define XMA_PRIMING 576
#ifdef _WIN32
  #define DEVNULL "NUL"
#else
  #define DEVNULL "/dev/null"
#endif

static int have_ffmpeg(void)
{
#ifdef _WIN32
    return system("ffmpeg -version >NUL 2>&1") == 0;
#else
    return system("ffmpeg -version >/dev/null 2>&1") == 0;
#endif
}

static int wavify(const char *out_dir)
{
    char mp[1400]; snprintf(mp,sizeof(mp),"%s%cmanifest.tsv",out_dir,PATHSEP);
    FILE *f=fopen(mp,"r");
    if(!f){ fprintf(stderr,"-wav: no manifest.tsv in %s\n",out_dir); return 1; }
    if(!have_ffmpeg()){
        fclose(f);
        fprintf(stderr,"-wav: ffmpeg is not on PATH; the .xma/.ogg/.at3 leaves are written but not converted\n");
        return 1;
    }
    char line[2048]; long done=0, fail=0, raw=0;
    if(!fgets(line,sizeof(line),f)){ fclose(f); return 1; }
    while(fgets(line,sizeof(line),f)){
        char *col[16]; int nc=0;
        for(char *q=line; nc<16; ){
            col[nc++]=q;
            char *t=strchr(q,'\t');
            if(!t) break;
            *t=0; q=t+1;
        }
        if(nc<14) continue;
        char *nl=strchr(col[13],'\n'); if(nl) *nl=0;
        const char *bank=col[0], *out=col[13];
        size_t L=strlen(out);
        if(L<5) continue;
        int isx=!strcasecmp(out+L-4,".xma"), iso=!strcasecmp(out+L-4,".ogg"),
            isa=!strcasecmp(out+L-4,".at3");
        if(!isx && !iso && !isa) continue;
        long frames=strtol(col[7],NULL,10);
        char in[1500], wv[1500], cmd[3400];
        snprintf(in,sizeof(in),"%s%c%s%c%s",out_dir,PATHSEP,bank,PATHSEP,out);
        /* a self-describing XMA1 stream is carved verbatim and has no RIFF wrapper; ffmpeg cannot
         * open one, so it is left as the raw rip rather than attempted and counted as a failure */
        if(isx){
            char sig[4]={0}; FILE *sf=fopen(in,"rb");
            if(sf){ if(fread(sig,1,4,sf)!=4) sig[0]=0; fclose(sf); }
            if(memcmp(sig,"RIFF",4)){ raw++; continue; }
        }
        snprintf(wv,sizeof(wv),"%s%c%s%c%.*s.wav",out_dir,PATHSEP,bank,PATHSEP,(int)(L-4),out);
        if(isx && frames>0)
            snprintf(cmd,sizeof(cmd),
                "ffmpeg -v error -y -i \"%s\" -af atrim=start_sample=%d:end_sample=%ld"
                " -c:a pcm_s16le \"%s\" 2>%s",in,XMA_PRIMING,(long)XMA_PRIMING+frames,wv,DEVNULL);
        else
            snprintf(cmd,sizeof(cmd),"ffmpeg -v error -y -i \"%s\" -c:a pcm_s16le \"%s\" 2>%s",
                     in,wv,DEVNULL);
        if(system(cmd)==0) done++; else fail++;
    }
    fclose(f);
    if(raw) dare_log(DARE_LOG_INFO,"-wav: converted %ld %s (%ld failed, %ld left as raw XMA1)\n",
                     done,done==1?"Sample":"Samples",fail,raw);
    else    dare_log(DARE_LOG_INFO,"-wav: converted %ld %s (%ld failed)\n",
                     done,done==1?"Sample":"Samples",fail);
    return fail? 1 : 0;
}

static int usage(void){
    fprintf(stderr,
"reDARE-cli -- Splinter Cell DARE audio toolkit (SC1, Pandora Tomorrow, Chaos Theory, Double Agent v2 Xbox)  [build " DARE_BUILD_TAG "]\n\n"
"projects (one .redare file: the container it was made from, every edit, the undo history):\n"
"  reDARE-cli new     <MAPS.SM0|LM0> <out.redare> [uax_dir] [-bank <a>[,<b>...]]\n"
"             (all of the container, or just the named banks -- the DLC shape)\n"
"  reDARE-cli export  <project.redare> <out.SM0|LM0>\n"
"             (the container written, byte-compared to the one the project was made from, and\n"
"              checked; exit 0 when identical and clean, 2 when clean but changed, 1 on failure)\n"
"  reDARE-cli info    <project.redare>                (its source, banks and undo history)\n"
"  reDARE-cli mint    <MapName> <map_dir> [-lm0] [-nofix]\n"
"             (a new map's empty container, <map_dir>\\MAPS.SM0 or <map_dir>\\English\\MAPS.LM0, with\n"
"              its project beside it; the SM0's fix bank comes from <map_dir>\\..\\MAPS.SM0 unless -nofix.\n"
"              When that MAPS.SM0 is Chaos Theory's: <map_dir>\\int\\MAPS.LM0, and the map's bank alone)\n"
"  reDARE-cli addbank <project.redare> <container|-> <bank>   (a sound map of another container, or - for an empty one)\n"
"  reDARE-cli area    <project.redare> <bank> <Area> [ambiance.wav ...] [+ randomfx.wav ...]\n"
"             (Chaos Theory: Amb_<bank>_<Area>.SS0, up to four looping Ambiance Sounds and a Random of Random FX Sounds,\n"
"              named in SCX_Amb_<bank>.uax)\n"
"  reDARE-cli music   <project.redare> <bank> explo=a.ogg [explo=b.ogg ...] [stress= stresshigh= fight= ...]\n"
"             [endstress= endstresshigh= endfight=]   (Chaos Theory EMusic Themes in Mus_<bank>.SS0, named in\n"
"              SCX_Mus_<bank>.uax; a .wav segment is encoded by System\\oggenc.exe)\n"
"  reDARE-cli voice   <project.redare> <bank> [rate=24000] [kbps=64] [db=-12] line.wav|line.ogg ...\n"
"             (Chaos Theory dialogue lines in int\\SCX_Voice_<bank>.LS0, each Play_<file name> in SCX_Voice_<bank>.uax)\n"
"  reDARE-cli undo    <project.redare>   /   reDARE-cli redo <project.redare>\n"
"  reDARE-cli forget  <project.redare>   (drop the undo history and save: what only it kept leaves the file)\n"
"  reDARE-cli setword <project.redare> <bank> ev|res <id|#index> <+offset> <value>   (Chaos Theory, Double Agent v2)\n"
"             (one word of an event's or resource's record, hex; Id is the record's +0x00. Without a\n"
"              value it prints the record's words, which are locked and what the named ones are)\n"
"  reDARE-cli replace <project.redare> <bank> <id|#index> <in.wav|in.ogg>   (a CT / DA Sample's audio, in its own codec)\n"
"  reDARE-cli relink  <project.redare> <bank> <id|#index>   (SC1: a Theme's or MultiTrack's segments re-pointed at the\n"
"             stream file beside the container -- for a theme minted against another STREAM.SS0)\n"
"  reDARE-cli newevent <project.redare> <bank> <Name> <id|#index>   (a new name in the resource's package, and a Play of it)\n"
"  reDARE-cli surfaces <project.redare> <bank> [Sounds dir]   (SC1: every surface at every tier as Plays 0x03B0/1/2,\n"
"             the ids EnhancedSC's Special.Play_Switch_*_Custom names, and the fence ricochet; only what is missing)\n"
"  reDARE-cli build    <Sounds\\<Map> | its project.redare> [Sounds dir]   (Build All; exit 0 clean, 2 warnings, 1 errors)\n"
"  reDARE-cli sync     <Sounds\\<Map> | its project.redare> [Sounds dir]   (sync any sounds the map is missing)\n"
"  reDARE-cli import   <project.redare> <bank> <Package> <in.wav> ...   (each WAV as Play_<name> in the package, made if new)\n"
"  reDARE-cli theme    <project.redare> <bank> <Package> <Name> <t0.wav>[,<t1.wav>[,<t2.wav>]] ...\n"
"             [-parts 1,2,3,4,2,3,1,4] [-levels -6,-2,-10] [-stream STREAM.SS0] [-nocues]\n"
"             (a theme of the map's own: each WAV list is one MultiTrack, an empty track silent. Play_ / Stop_<Name>\n"
"              and Init / VolIn / VolOut_<Name>Track0-2 are named into the package, made if new)\n"
"  reDARE-cli lipsync  <file.uax> [Lipsynch\\int dir]   (every Play_<line> bound to \\<Package>\\<line>.bin where it exists)\n"
"audio:\n"
"  reDARE-cli decode <file> <outbase> [rate]     (DA v2 Xbox mus_*.SS2: each track's layers and the stingers)\n"
"  reDARE-cli encode music-ss0    <in.wav|folder> [more.wav ...] <out.SS0>\n"
"  reDARE-cli encode dialogue-ls0 <in.wav|folder> [more.wav ...] <out.LS0>  [-meta1c <hex>]\n"
"  reDARE-cli encode music-ls0    <in.wav|folder> [more.wav ...] <out.LS0>  [-template <src.LS0>]\n"
"  reDARE-cli encode stream-ss0   <folder | l0.wav l1.wav ...>  <out.SS0>  [-layers <N>]\n"
"             (folder mode groups *.wav by the cXXX_lX name: container c, layer l)\n"
"  reDARE-cli extract <MAPS.SM0|LM0|SM2|LM2|SM4|LM4|SM6|LM6|folder> <out_dir> [uax_dir] [-wav]\n"
"             (read-only walk: per-bank audio + manifest.tsv. A folder walks every map container\n"
"             under it into <out_dir>\\<container>\\, each with its own manifest -- -wav needs one\n"
"             container, since it reads a single manifest. SC1 PC and Xbox, SCPT, Chaos Theory\n"
"             PC and Xbox, Double Agent Xbox / PC offline and online / Xbox 360 / PS3. uax_dir\n"
"             names the events and is what resolves each resource's external stream container;\n"
"             it defaults to the container's own folder. -wav also converts the carved .xma,\n"
"             .ogg and .at3 leaves to .wav using ffmpeg if it is on PATH, keeping the originals)\n"
"  reDARE-cli scda    <MAPS.SM4|MAPS.LM4> <out_dir>            (Splinter Cell: Double Agent, Xbox 360)\n"
"             (per-resource extract -> <out_dir>\\<MapName>\\<Id>_<rate>hz.{wav|xma} + manifest.tsv;\n"
"              type-5 ADPCM is decoded here, XMA2 is emitted as RIFF .xma for ffmpeg >= 6.1 to convert)\n"
"UAX:\n"
"  reDARE-cli uaxlist <file.uax>                               (every Sound export: id, name, class)\n"
"  reDARE-cli uaxadd  <file.uax> <Name>[=<0xID>] ...  [-template <Export>] [-o <out.uax>]\n"
"             (name a DARE id from the .uax so the engine can reach the event. With no =<0xID>\n"
"              the next free id in the package is used; -o writes elsewhere. The first write over\n"
"              an existing file keeps it as <name>.uax.bak; later writes make no other backup)\n"
"  reDARE-cli uaxset  <file.uax> <Name>=<0xID> ...  [-o <out.uax>]   (an existing export's id, e.g. an UnrealEd stub's)\n"
"containers:\n"
"  reDARE-cli verify  <MAPS.SM0|LM0> [uax_dir]   (read, written back, byte-compared)\n"
"  reDARE-cli check   <MAPS.SM0|LM0> [uax_dir]   (uax_dir: also V9, how many of the bank's own Ambiance /\n"
"             Voice exports have no event here, and V12, the level's surface lookups in Special.uax)\n"
"profiles: music-ss0/dialogue-ls0 = codec-8 ; music-ls0/stream-ss0 = type-3 IMA\n");
    return 1;
}

static int same_bytes(const char *a, const char *b){
    FILE *x=fopen(a,"rb"), *y=fopen(b,"rb"); int same= x && y;
    static unsigned char bx[1<<16], by[1<<16];
    while(same){ size_t na=fread(bx,1,sizeof bx,x), nb=fread(by,1,sizeof by,y);
        if(na!=nb || memcmp(bx,by,na)) same=0;
        if(!na) break; }
    if(x) fclose(x); if(y) fclose(y);
    return same;
}
static DareProj* open_project(const char *path){
    char err[600]=""; DareProj *p=dp_open(path,err,sizeof err);
    if(!p) fprintf(stderr,"cannot open %s: %s\n",path,err);
    return p;
}
static int save_project(DareProj *p){
    if(dp_save(p)){ fprintf(stderr,"cannot save %s: %s\n",dp_path(p),dp_error(p)); dp_close(p); return 1; }
    dp_close(p); return 0;
}
/* a bank by name and, in it, a resource by its Id (hex) or #index; 1 after saying which is missing */
static int bank_res(const char *verb, DareProj *p, const char *bank, const char *res, int *b, int *k){
    DmModel *m=dp_model(p); *b=-1; *k=-1;
    for(int i=0;i<m->nb;i++) if(!strcasecmp(m->b[i].name,bank)) *b=i;
    if(*b<0){ fprintf(stderr,"%s: no bank %s\n",verb,bank); return 1; }
    const DmBank *B=&m->b[*b];
    if(res[0]=='#') *k=atoi(res+1);
    else { uint32_t id=(uint32_t)strtoul(res,NULL,16); for(int i=0;i<B->nrs && *k<0;i++) if(dm_rd(B->rs[i].rec,0)==id) *k=i; }
    if(*k<0||*k>=B->nrs){ fprintf(stderr,"%s: no resource %s in %s\n",verb,res,B->name); return 1; }
    return 0;
}

int main(int argc, char **argv){
    if(argc<2) return usage();
    const char *cmd=argv[1];

    const char *pos[256]; int np=0;
    const char *bank=NULL; int lm0=0, nofix=0;
    for(int i=2;i<argc;i++){
        if(!strcmp(argv[i],"-meta1c") && i+1<argc){ g_meta1c=strtoll(argv[++i],NULL,0); }
        else if(!strcmp(argv[i],"-template") && i+1<argc && strcmp(cmd,"uaxadd")){ g_tmpl=argv[++i]; }
        else if(!strcmp(argv[i],"-layers") && i+1<argc){ g_layers=(int)strtol(argv[++i],NULL,0); g_layers_set=1; }
        else if(!strcmp(argv[i],"-bank") && i+1<argc){ bank=argv[++i]; }
        else if(!strcmp(argv[i],"-lm0")){ lm0=1; }
        else if(!strcmp(argv[i],"-nofix")){ nofix=1; }
        else if(!strcmp(argv[i],"-wav")){ g_wav=1; }
        else if(!strcmp(argv[i],"-parts") && i+1<argc){ g_parts=argv[++i]; }
        else if(!strcmp(argv[i],"-levels") && i+1<argc){ g_levels=argv[++i]; }
        else if(!strcmp(argv[i],"-stream") && i+1<argc){ g_stream=argv[++i]; }
        else if(!strcmp(argv[i],"-nocues")){ g_nocues=1; }
        else if(np<256){ pos[np++]=argv[i]; }
    }

    if(!strcmp(cmd,"decode")){
        if(np<2) return usage();
        int rate=(np>=3)?(int)strtol(pos[2],NULL,0):0;
        return do_decode(pos[0],pos[1],rate);
    }
    if(!strcmp(cmd,"encode")){
        if(np<3) return usage();
        const char *prof=pos[0], *out=pos[np-1];
        const char **ins=&pos[1]; int nin=np-2;
        if(!strcmp(prof,"music-ss0"))    return encode_bank_list(P_MUSIC_SS0,ins,nin,out);
        if(!strcmp(prof,"dialogue-ls0")) return encode_bank_list(P_DIALOGUE_LS0,ins,nin,out);
        if(!strcmp(prof,"music-ls0"))    return encode_bank_list(P_MUSIC_LS0,ins,nin,out);
        if(!strcmp(prof,"stream-ss0")){
            if(nin==1 && !name_is_wav(ins[0])) return encode_stream_folder(ins[0],out);
            return encode_stream_list(ins,nin,out);
        }
        fprintf(stderr,"encode: unknown profile '%s'\n",prof); return usage();
    }

    if(!strcmp(cmd,"new")){
        if(np<2) return usage();
        char err[600]="";
        DareProj *p=op_new_project(pos[0],np>=3?pos[2]:NULL,pos[1],bank,err,sizeof err);
        if(!p){ fprintf(stderr,"new: %s\n",err); return 1; }
        printf("new: %s -- %d bank(s) of %s\n",pos[1],dp_model(p)->nb,dp_source_name(p));
        dp_close(p); return 0;
    }
    if(!strcmp(cmd,"export")){
        if(np<2) return usage();
        DareProj *p=open_project(pos[0]); if(!p) return 1;
        if(dp_export(p,pos[1])){ fprintf(stderr,"export: %s\n",dp_error(p)); dp_close(p); return 1; }
        int same=same_bytes(pos[1],dp_source_path(p));
        const char *uax=dp_uax_dir(p);
        int crc=dare_maps_check(pos[1],uax&&*uax? uax : NULL);
        printf("export: %s -- %s the source, check %s\n",pos[1],same? "BYTE-EXACT with" : "differs from",crc? "FAILED" : "clean");
        if(dp_export_files(p)>0) printf("export: %d external file cop%s with the replaced Samples written beside it\n",dp_export_files(p),dp_export_files(p)==1?"y":"ies");
        dp_close(p);
        return crc? 1 : same? 0 : 2;
    }
    if(!strcmp(cmd,"info")){
        if(np<1) return usage();
        DareProj *p=open_project(pos[0]); if(!p) return 1;
        DmModel *m=dp_model(p);
        printf("%s\n  made from %s (%s)\n  UAX names: %s (%d)\n",dp_path(p),dp_source_name(p),dp_source_path(p),
               dp_uax_dir(p)&&*dp_uax_dir(p)? dp_uax_dir(p) : "none",dp_nsym(p));
        for(int b=0;b<m->nb;b++) printf("  bank %-28s %4d event(s) %5d resource(s)\n",m->b[b].name,m->b[b].nev,m->b[b].nrs);
        printf("  undo: %d step(s)%s%s%s\n",dp_undo_depth(p),dp_can_undo(p)? ", last \"" : "",dp_can_undo(p)? dp_undo_label(p) : "",dp_can_undo(p)? "\"" : "");
        dp_close(p); return 0;
    }
    if(!strcmp(cmd,"mint")){
        if(np<2) return usage();
        char out[1400];
        if(op_mint_map(pos[0],lm0,!nofix,-1,pos[1],out,(int)sizeof out)){ fprintf(stderr,"mint: %s\n",op_error()); return 1; }
        char path[1500], err[600]=""; snprintf(path,sizeof path,"%s.redare",out);
        DareProj *p=op_new_project(out,NULL,path,NULL,err,sizeof err);
        if(!p){ fprintf(stderr,"mint: %s\n",err); return 1; }
        printf("mint: %s and its project %s\n",out,path);
        dp_close(p); return 0;
    }
    if(!strcmp(cmd,"addbank")){
        if(np<3) return usage();
        DareProj *p=open_project(pos[0]); if(!p) return 1;
        int rc= !strcmp(pos[1],"-")? op_new_bank(p,pos[2]) : op_add_bank_from(p,pos[1],pos[2]);
        if(rc){ fprintf(stderr,"addbank: %s\n",op_error()); dp_close(p); return 1; }
        printf("addbank: %s added to %s\n",pos[2],pos[0]);
        return save_project(p);
    }
    if(!strcmp(cmd,"undo")||!strcmp(cmd,"redo")){
        if(np<1) return usage();
        DareProj *p=open_project(pos[0]); if(!p) return 1;
        int u=!strcmp(cmd,"undo");
        char what[128]; snprintf(what,sizeof what,"%s",u? dp_undo_label(p) : dp_redo_label(p));
        if(u? dp_undo(p) : dp_redo(p)){ fprintf(stderr,"%s: nothing to %s\n",cmd,cmd); dp_close(p); return 1; }
        printf("%s: %s\n",cmd,what);
        return save_project(p);
    }

    if(!strcmp(cmd,"setword")){
        if(np<5) return usage();
        DareProj *p=open_project(pos[0]); if(!p) return 1;
        DmModel *m=dp_model(p); int b=-1;
        for(int i=0;i<m->nb;i++) if(!strcasecmp(m->b[i].name,pos[1])) b=i;
        if(b<0){ fprintf(stderr,"setword: no bank %s\n",pos[1]); dp_close(p); return 1; }
        DmBank *B=&m->b[b]; int ev=!strcmp(pos[2],"ev");
        if(!ev && strcmp(pos[2],"res")){ dp_close(p); return usage(); }
        int n= ev? B->nev : B->nrs, k=-1;
        if(pos[3][0]=='#') k=atoi(pos[3]+1);
        else { uint32_t id=(uint32_t)strtoul(pos[3],NULL,16);
            for(int i=0;i<n && k<0;i++) if(dm_rd(ev? B->ev[i].rec : B->rs[i].rec,0)==id) k=i; }
        if(k<0||k>=n){ fprintf(stderr,"setword: no %s %s in %s\n",ev?"event":"resource",pos[3],B->name); dp_close(p); return 1; }
        const uint8_t *rec= ev? B->ev[k].rec : B->rs[k].rec; uint32_t uid= ev? B->ev[k].uid : B->rs[k].uid;
        int off=(int)strtol(pos[4][0]=='+'? pos[4]+1 : pos[4],NULL,16);
        if(np<6){
            for(int o=0;o<(int)(ev? dm_ev_size(B) : dm_res_size(B));o+=4){ const char *lk=op_ct_word_locked(B,ev,rec,o);
                printf("  +0x%02X  %08x  %-20s%s%s\n",o,dm_rd(rec,(size_t)o),op_ct_word_name(B,ev,rec,o),lk?"  locked: ":"",lk?lk:""); }
            dp_close(p); return 0; }
        uint32_t v=(uint32_t)strtoul(pos[5],NULL,16);
        uint32_t was=dm_rd(rec,(size_t)off);
        if(op_ct_set_word(p,b,ev,uid,off,v)){ fprintf(stderr,"setword: %s\n",op_error()); dp_close(p); return 1; }
        printf("setword: %s %s +0x%02X  %08x -> %08x\n",B->name,pos[3],(unsigned)off,was,v);
        return save_project(p);
    }

    if(!strcmp(cmd,"newevent")){
        if(np<4) return usage();
        DareProj *p=open_project(pos[0]); if(!p) return 1;
        int b,k; if(bank_res("newevent",p,pos[1],pos[3],&b,&k)){ dp_close(p); return 1; }
        DmBank *B=&dp_model(p)->b[b];
        uint32_t pkg=dm_rd(B->rs[k].rec,0)>>16, id=0, ru=B->rs[k].uid; char wr[1500];
        if(op_ct_mint_event(p,pkg,B->name,pos[2],&id,wr,sizeof wr)){ fprintf(stderr,"newevent: %s\n",op_error()); dp_close(p); return 1; }
        printf("newevent: %s written with %s (0x%08x)\n",wr,pos[2],id);
        if(op_add_play(p,b,id,ru,NULL)){ fprintf(stderr,"newevent: %s\n",op_error()); dp_close(p); return 1; }
        printf("newevent: Play 0x%08x in %s (%s)\n",id,B->name,op_ct_template_note());
        return save_project(p);
    }
    if(!strcmp(cmd,"area")){
        if(np<4) return usage();
        DareProj *p=open_project(pos[0]); if(!p) return 1;
        DmModel *m=dp_model(p); int b=-1;
        for(int i=0;i<m->nb;i++) if(!strcasecmp(m->b[i].name,pos[1])) b=i;
        if(b<0){ fprintf(stderr,"area: no bank %s\n",pos[1]); dp_close(p); return 1; }
        const char *bed[4], *one[64]; int nb=0, no=0, rnd=0;
        for(int i=3;i<np;i++){ if(!strcmp(pos[i],"+")){ rnd=1; continue; }
            if(rnd){ if(no<64) one[no++]=pos[i]; } else if(nb<4) bed[nb++]=pos[i]; }
        char msg[400];
        if(op_ct_add_area(p,b,pos[2],bed,nb,one,no,msg,sizeof msg)){ fprintf(stderr,"area: %s\n",op_error()); dp_close(p); return 1; }
        printf("area: %s\n",msg);
        return save_project(p);
    }
    if(!strcmp(cmd,"music")){
        if(np<3) return usage();
        DareProj *p=open_project(pos[0]); if(!p) return 1;
        DmModel *m=dp_model(p); int b=-1;
        for(int i=0;i<m->nb;i++) if(!strcasecmp(m->b[i].name,pos[1])) b=i;
        if(b<0){ fprintf(stderr,"music: no bank %s\n",pos[1]); dp_close(p); return 1; }
        static const char *const KEY[4]={ "explo","stress","stresshigh","fight" };
        static const char *sp[4][64]; const char *const *seg[4]={ sp[0],sp[1],sp[2],sp[3] }; int ns[4]={0}; const char *end[4]={0};
        for(int i=2;i<np;i++){ const char *eq=strchr(pos[i],'='); int k=-1, e=0; if(!eq) continue;
            size_t L=(size_t)(eq-pos[i]); const char *key=pos[i];
            if(L>3 && !strncasecmp(key,"end",3)){ e=1; key+=3; L-=3; }
            for(int s=0;s<4;s++) if(strlen(KEY[s])==L && !strncasecmp(key,KEY[s],L)) k=s;
            if(k<0){ fprintf(stderr,"music: %s is not explo= / stress= / stresshigh= / fight= / end<state>=\n",pos[i]); dp_close(p); return 1; }
            if(e) end[k]=eq+1; else if(ns[k]<64) sp[k][ns[k]++]=eq+1; }
        char msg[400];
        if(op_ct_add_music(p,b,seg,ns,end,msg,sizeof msg)){ fprintf(stderr,"music: %s\n",op_error()); dp_close(p); return 1; }
        printf("music: %s\n",msg);
        return save_project(p);
    }
    if(!strcmp(cmd,"voice")){
        if(np<3) return usage();
        DareProj *p=open_project(pos[0]); if(!p) return 1;
        DmModel *m=dp_model(p); int b=-1;
        for(int i=0;i<m->nb;i++) if(!strcasecmp(m->b[i].name,pos[1])) b=i;
        if(b<0){ fprintf(stderr,"voice: no bank %s\n",pos[1]); dp_close(p); return 1; }
        static const char *f[256]; int n=0, rate=24000, kbps=64; double db=-12.0;
        for(int i=2;i<np;i++){
            if(!strncasecmp(pos[i],"rate=",5)) rate=atoi(pos[i]+5);
            else if(!strncasecmp(pos[i],"kbps=",5)) kbps=atoi(pos[i]+5);
            else if(!strncasecmp(pos[i],"db=",3)) db=atof(pos[i]+3);
            else if(n<256) f[n++]=pos[i]; }
        char msg[400];
        if(op_ct_add_voice(p,b,f,n,rate,kbps,(int32_t)(db*65536.0),msg,sizeof msg)){ fprintf(stderr,"voice: %s\n",op_error()); dp_close(p); return 1; }
        printf("voice: %s\n",msg);
        return save_project(p);
    }
    if(!strcmp(cmd,"surfaces")){
        if(np<2) return usage();
        DareProj *p=open_project(pos[0]); if(!p) return 1;
        DmModel *m=dp_model(p); int b=-1;
        for(int i=0;i<m->nb;i++) if(!strcasecmp(m->b[i].name,pos[1])) b=i;
        if(b<0){ fprintf(stderr,"surfaces: no bank %s\n",pos[1]); dp_close(p); return 1; }
        int nr=0;
        if(op_surface_universal(p,b,np>2? pos[2] : NULL,&nr)){ fprintf(stderr,"surfaces: %s\n",op_error()); dp_close(p); return 1; }
        printf("surfaces: %s now answers every surface (%d resources)\n",dp_model(p)->b[b].name,nr);
        return save_project(p);
    }
    if(!strcmp(cmd,"import")){
        if(np<4) return usage();
        DareProj *p=open_project(pos[0]); if(!p) return 1;
        DmModel *m=dp_model(p); int b=-1;
        for(int i=0;i<m->nb;i++) if(!strcasecmp(m->b[i].name,pos[1])) b=i;
        if(b<0){ fprintf(stderr,"import: no bank %s\n",pos[1]); dp_close(p); return 1; }
        int added=0, skipped=0;
        if(op_import_sounds(p,b,pos[2],pos+3,NULL,np-3,0,0,&added,&skipped)){ fprintf(stderr,"import: %s\n",op_error()); dp_close(p); return 1; }
        printf("import: %d sound(s) imported into %s, %d already there\n",added,pos[2],skipped);
        return save_project(p);
    }
    if(!strcmp(cmd,"theme")){
        if(np<5) return usage();
        DareProj *p=open_project(pos[0]); if(!p) return 1;
        DmModel *m=dp_model(p); int b=-1;
        for(int i=0;i<m->nb;i++) if(!strcasecmp(m->b[i].name,pos[1])) b=i;
        if(b<0){ fprintf(stderr,"theme: no bank %s\n",pos[1]); dp_close(p); return 1; }
        static char mts[64][3][1024]; int32_t lv[64][3], l3[3]={0,0,0}; int nmt=0;
        if(g_levels){ const char *q=g_levels; for(int L=0;L<3;L++){ char *e; l3[L]=(int32_t)(strtod(q,&e)*65536.0); q= *e==','? e+1 : e; } }
        for(int k=4;k<np && nmt<64;k++,nmt++){ const char *q=pos[k];
            for(int L=0;L<3;L++){ const char *c=strchr(q,','); size_t n= c? (size_t)(c-q) : strlen(q); if(n>1023) n=1023;
                memcpy(mts[nmt][L],q,n); mts[nmt][L][n]=0; q= c? c+1 : q+n; lv[nmt][L]=l3[L]; } }
        int parts[256], npart=0;
        for(const char *q=g_parts; q && *q && npart<256;){ char *e; long v=strtol(q,&e,10); if(e==q) break; parts[npart++]=(int)v-1; q= *e? e+1 : e; }
        DareThemeCue cues[9]; int nc= g_nocues? 0 : op_theme_cue_set(cues);
        uint32_t play=0;
        if(op_import_theme(p,b,pos[2],pos[3],g_stream,(const char (*)[3][1024])mts,g_levels? (const int32_t (*)[3])lv : NULL,nmt,
                           npart? parts : NULL,npart,1,0,cues,nc,&play)){ fprintf(stderr,"theme: %s\n",op_error()); dp_close(p); return 1; }
        printf("theme: %s.Play_%s (0x%08x), %d MultiTrack(s), %d volume cue(s) in %s; %s is written beside the container at export\n",
               pos[2],pos[3],play,nmt,nc,dp_model(p)->b[b].name,g_stream);
        return save_project(p);
    }
    if(!strcmp(cmd,"lipsync")){
        if(np<1) return usage();
        DareLipScan ls;
        if(op_lipsync_scan(pos[0],np>1? pos[1] : NULL,&ls)){ fprintf(stderr,"lipsync: %s\n",op_error()); return 1; }
        printf("lipsync: %d line(s): %d bound now, %d already bound, %d without a .bin%s\n",
               ls.lines,ls.bound,ls.kept,ls.none+ls.stale,ls.stale? " (some still name a .bin that is gone)" : "");
        if(ls.bak[0]) printf("lipsync: the previous package is kept as %s\n",ls.bak);
        return 0;
    }
    if(!strcmp(cmd,"build") || !strcmp(cmd,"sync")){
        if(np<1) return usage();
        /* a level folder, or either of its projects */
        char dir[1100]; snprintf(dir,sizeof dir,"%s",pos[0]);
        { size_t L=strlen(dir);
          if(L>7 && !strcasecmp(dir+L-7,".redare")){
              char *s=strrchr(dir,'\\'), *s2=strrchr(dir,'/'); if(s2>s) s=s2; if(s) *s=0; else snprintf(dir,sizeof dir,".");
              s=strrchr(dir,'\\'); s2=strrchr(dir,'/'); if(s2>s) s=s2;
              if(!strcasecmp(s? s+1 : dir,"English")){ if(s) *s=0; } } }
        char sounds[1200];
        if(np>1) snprintf(sounds,sizeof sounds,"%s",pos[1]);
        else snprintf(sounds,sizeof sounds,"%s%c..",dir,strchr(dir,'\\')? '\\' : '/');
        static DareBuildReport rep;
        const int rc= !strcmp(cmd,"build")? op_build_level(dir,sounds,NULL,&rep) : op_sync_level(dir,sounds,NULL,&rep);
        if(rc && !rep.text[0]) fprintf(stderr,"%s: %s\n",cmd,op_error());
        fputs(rep.text,stdout);
        return rc? 1 : rep.warnings? 2 : 0;
    }
    if(!strcmp(cmd,"replace")){
        if(np<4) return usage();
        DareProj *p=open_project(pos[0]); if(!p) return 1;
        int b,k; if(bank_res("replace",p,pos[1],pos[2],&b,&k)){ dp_close(p); return 1; }
        DmBank *B=&dp_model(p)->b[b];
        char msg[400];
        if(op_ct_replace_sample(p,b,B->rs[k].uid,pos[3],msg,sizeof msg)){ fprintf(stderr,"replace: %s\n",op_error()); dp_close(p); return 1; }
        printf("replace: %s #%d %s\n",B->name,k,msg);
        return save_project(p);
    }

    if(!strcmp(cmd,"relink")){
        if(np<3) return usage();
        DareProj *p=open_project(pos[0]); if(!p) return 1;
        int b,k; if(bank_res("relink",p,pos[1],pos[2],&b,&k)){ dp_close(p); return 1; }
        DmBank *B=&dp_model(p)->b[b];
        char msg[400]; int n=0;
        if(op_relink_streams(p,b,B->rs[k].uid,&n,msg,sizeof msg)){ fprintf(stderr,"relink: %s\n",op_error()); dp_close(p); return 1; }
        printf("relink: %s #%d: %s\n",B->name,k,msg);
        return save_project(p);
    }

    if(!strcmp(cmd,"forget")){
        if(np<1) return usage();
        DareProj *p=open_project(pos[0]); if(!p) return 1;
        int n=dp_undo_depth(p); dp_clear_history(p);
        if(save_project(p)) return 1;
        FILE *f=fopen(pos[0],"rb"); long L=0; if(f){ fseek(f,0,SEEK_END); L=ftell(f); fclose(f); }
        printf("forget: %d undo step(s) dropped; %s is %.1f MB\n",n,pos[0],L/1048576.0);
        return 0;
    }

    if(!strcmp(cmd,"extract")){
        if(np<2) return usage();
        int rc=dare_extract(pos[0],pos[1],np>=3?pos[2]:NULL);
        if(!rc && g_wav) wavify(pos[1]);
        return rc;
    }
    if(!strcmp(cmd,"scda")){   if(np<2) return usage(); return dare_extract_map_scda(pos[0],pos[1])?0:1; }
    if(!strcmp(cmd,"uaxlist")){
        if(np<1) return usage();
        DareUaxPkg *u=dare_uaxpkg_open(pos[0]);
        if(!u){ fprintf(stderr,"uaxlist: %s\n",dare_uaxpkg_error()); return 1; }
        int n=dare_uaxpkg_count(u);
        printf("%s: %d export(s)\n",pos[0],n);
        for(int i=0;i<n;i++){
            char nm[128], cl[64]; uint32_t id=0;
            dare_uaxpkg_get(u,i,nm,sizeof nm,&id,cl,sizeof cl);
            printf("  %3d  0x%08x  %-8s %s\n",i+1,id,cl,nm);
        }
        { uint32_t nx=dare_uaxpkg_next_free(u);
          if(nx) printf("next free id: 0x%08x\n",nx);
          else   printf("next free id: -- %s\n",dare_uaxpkg_error()); }
        dare_uaxpkg_close(u);
        return 0;
    }
    if(!strcmp(cmd,"uaxadd")){
        /* uaxadd <file.uax> <Name>[=<0xID>] ... [-template <Export>] [-o <out.uax>] */
        const char *src=NULL, *out=NULL, *tmpl=NULL;
        const char *adds[64]; int nadds=0;
        for(int a=2;a<argc;a++){
            if(!strcmp(argv[a],"-template") && a+1<argc){ tmpl=argv[++a]; continue; }
            if(!strcmp(argv[a],"-o") && a+1<argc){ out=argv[++a]; continue; }
            if(!src){ src=argv[a]; continue; }
            if(nadds<64) adds[nadds++]=argv[a];
        }
        if(!src||nadds<1) return usage();
        DareUaxPkg *u=dare_uaxpkg_open(src);
        if(!u){ fprintf(stderr,"uaxadd: %s\n",dare_uaxpkg_error()); return 1; }
        int rc=0;
        for(int i=0;i<nadds && !rc;i++){
            char nm[160]; snprintf(nm,sizeof nm,"%s",adds[i]);
            uint32_t id=0; char *eq=strchr(nm,'=');
            if(eq){ *eq=0; id=(uint32_t)strtoul(eq+1,NULL,0); }
            else {
                id=dare_uaxpkg_next_free(u);
                if(!id){ fprintf(stderr,"uaxadd: %s\n",dare_uaxpkg_error()); rc=1; break; }
            }
            if(dare_uaxpkg_add_sound(u,nm,id,tmpl)){ fprintf(stderr,"uaxadd: %s\n",dare_uaxpkg_error()); rc=1; break; }
            printf("uaxadd:   + %-40s 0x%08x\n",nm,id);
        }
        if(!rc){
            char bak[1400]="";
            if(dare_uaxpkg_save(u,out?out:src,bak,sizeof bak)){ fprintf(stderr,"uaxadd: %s\n",dare_uaxpkg_error()); rc=1; }
            else {
                if(bak[0]) printf("uaxadd: kept the previous file as %s\n",bak);
                printf("uaxadd: wrote %s (%d export(s))\n",out?out:src,dare_uaxpkg_count(u));
            }
        }
        dare_uaxpkg_close(u);
        return rc;
    }
    if(!strcmp(cmd,"uaxset")){
        /* uaxset <file.uax> <Name>=<0xID> ... [-o <out.uax>] */
        const char *src=NULL, *out=NULL;
        const char *sets[64]; int nsets=0;
        for(int a=2;a<argc;a++){
            if(!strcmp(argv[a],"-o") && a+1<argc){ out=argv[++a]; continue; }
            if(!src){ src=argv[a]; continue; }
            if(nsets<64) sets[nsets++]=argv[a];
        }
        if(!src||nsets<1) return usage();
        DareUaxPkg *u=dare_uaxpkg_open(src);
        if(!u){ fprintf(stderr,"uaxset: %s\n",dare_uaxpkg_error()); return 1; }
        int rc=0;
        for(int i=0;i<nsets && !rc;i++){
            char nm[160]; snprintf(nm,sizeof nm,"%s",sets[i]);
            char *eq=strchr(nm,'=');
            if(!eq){ fprintf(stderr,"uaxset: %s needs =<0xID>\n",nm); rc=1; break; }
            *eq=0; uint32_t id=(uint32_t)strtoul(eq+1,NULL,0);
            if(dare_uaxpkg_set_id(u,nm,id)){ fprintf(stderr,"uaxset: %s\n",dare_uaxpkg_error()); rc=1; break; }
            printf("uaxset:   %-40s 0x%08x\n",nm,id);
        }
        if(!rc){
            char bak[1400]="";
            if(dare_uaxpkg_save(u,out?out:src,bak,sizeof bak)){ fprintf(stderr,"uaxset: %s\n",dare_uaxpkg_error()); rc=1; }
            else {
                if(bak[0]) printf("uaxset: kept the previous file as %s\n",bak);
                printf("uaxset: wrote %s\n",out?out:src);
            }
        }
        dare_uaxpkg_close(u);
        return rc;
    }
    if(!strcmp(cmd,"verify")){  if(np<1) return usage(); return dare_maps_verify(pos[0],np>=2?pos[1]:NULL); }
    if(!strcmp(cmd,"check")){   if(np<1) return usage(); return dare_maps_check(pos[0],np>=2?pos[1]:NULL); }

    return usage();
}
