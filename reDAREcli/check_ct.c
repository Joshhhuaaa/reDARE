/* check for a Chaos Theory or Double Agent v2 Xbox container: SC1's V-codes (maps.c), each rule read through the
 * dialect's own record sizes, §3 name offsets and §4 layout (CT sub-blocks, DA one table with 0x800-padded regions) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dare.h"
#include "model.h"

#define rd32 dm_rd
static uint32_t al4(uint32_t n){ return (n+3u)&~3u; }

static const char* ct_type(uint32_t et){
    switch(et){ case 1: return "Sample"; case 2: return "Sequence"; case 3: return "Switch"; case 4: return "Random";
                case 5: return "Theme"; case 7: return "MultiLayer"; case 8: return "Silence"; default: return "resource"; }
}
/* a MultiLayer's element is a 28-byte layer whose word 0 is its resource; dia 1 CT, 2 DA */
static int ct_stride(int dia, uint32_t et){
    if(dia==2) return et==2?4 : et==3?8 : et==4?12 : et==5?16 : et==7?28 : 0;
    return et==2?4 : et==3?8 : et==4?16 : et==5?20 : et==7?28 : 0; }
static int ct_cnt(int dia, uint32_t et){ if(dia==2) return (et==2||et==5)? 0x2C : 0x1C; return (et==2||et==5)? 0x28 : 0x18; }
static uint32_t a800(uint32_t n){ return (n+0x7FFu)&~0x7FFu; }

typedef struct { const uint8_t *blk; uint32_t ne, nr, s3n; const uint8_t *s1, *s2, *s3; } CtB;

int dare_maps_check_ct(const uint8_t *d, long n, const char *path, const char *uax_dir, long *out_warn){
    (void)uax_dir;
    uint32_t descOff=rd32(d,4), count=rd32(d,8);
    const int dia= rd32(d,0)==DM_DA2X_MAGIC? 2 : 1;
    const uint32_t S1= dia==2? DM_DA2X_S1 : DM_CT_S1, S2= dia==2? DM_DA2X_S2 : DM_CT_S2, NO= dia==2? 0x4C : 0x54, H= dia==2? 0x2C : 0x24;
    const char *ext=strrchr(path,'.'); int lm= ext && (ext[1]=='l'||ext[1]=='L');
    long failures=0, warnings=0, banks_ok=0;
    if((uint64_t)descOff+(uint64_t)count*DM_CT_DESC>(uint64_t)n){ dare_log(DARE_LOG_ERR,"%s: descriptor table out of range\n",path); return 1; }
    dare_log(DARE_LOG_INFO,"CHECK %s  (%u banks, %s)\n",path,count,dia==2? "Double Agent v2 Xbox" : "Chaos Theory");
    int fx=-1; CtB F; memset(&F,0,sizeof F);
    for(uint32_t m=0;m<count;m++) if(rd32(d,descOff+m*DM_CT_DESC)==1){ fx=(int)m; break; }
    if(fx>=0){ uint32_t base=rd32(d,descOff+(uint32_t)fx*DM_CT_DESC+8);
        if((uint64_t)base+H<=(uint64_t)n){ F.blk=d+base; F.ne=rd32(F.blk,8); F.nr=rd32(F.blk,0x10); } }

    for(uint32_t m=0;m<count;m++){
        size_t doo=descOff+(size_t)m*DM_CT_DESC;
        uint32_t dtype=rd32(d,doo), base=rd32(d,doo+8), manif=rd32(d,doo+12);
        char name[37]; int k=0; for(;k<36;k++){ char c=(char)d[doo+0x10+k]; if(!c) break; name[k]=c; } name[k]=0;
        uint32_t next= m+1<count? rd32(d,doo+DM_CT_DESC+8) : (uint32_t)n;
        int bank_fail=0;
        #define FAIL(code,fmt,...) do{ dare_log(DARE_LOG_INFO,"  [FAIL %-3s] %-14s " fmt "\n", code, name, ##__VA_ARGS__); failures++; bank_fail=1; }while(0)
        #define WARN(code,fmt,...) do{ dare_log(DARE_LOG_INFO,"  [warn %-3s] %-14s " fmt "\n", code, name, ##__VA_ARGS__); warnings++; }while(0)
        if((uint64_t)base+H>(uint64_t)n || (uint64_t)base+manif>(uint64_t)next || next>(uint64_t)n){
            FAIL("V7","the bank's manifest overruns the next bank or the file (base 0x%x + 0x%x, next 0x%x)",base,manif,next); continue; }
        const uint8_t *blk=d+base;
        uint32_t g1=rd32(blk,4), ne=rd32(blk,8), r1=rd32(blk,0x0C), nr=rd32(blk,0x10), s4o, h18, s3o, s3n;
        if(dia==2){ s3o=rd32(blk,0x14); s4o=rd32(blk,0x1C); s3n=rd32(blk,0x28); h18=0; }
        else { s4o=rd32(blk,0x14); h18=rd32(blk,0x18); s3o=rd32(blk,0x1C); s3n=rd32(blk,0x20); }
        if(dia==2 && (base%0x800 || (base+manif)%0x800)) FAIL("V7","the bank or its data does not start on a 0x800 boundary (base 0x%x, data 0x%x)",base,base+manif);
        if(g1!=H || (uint64_t)r1!=(uint64_t)g1+(uint64_t)ne*S1 || (uint64_t)s3o!=(uint64_t)r1+(uint64_t)nr*S2
           || (uint64_t)s4o!=(uint64_t)s3o+s3n || s4o+20>manif){
            FAIL("V7","the header's sections do not follow one another (events 0x%x x%u, resources 0x%x x%u, §3 0x%x+0x%x, §4 0x%x of 0x%x)",g1,ne,r1,nr,s3o,s3n,s4o,manif); continue; }
        const uint8_t *s1=blk+g1, *s2=blk+r1, *s3=blk+s3o, *s4=blk+s4o; uint32_t s4n=manif-s4o;

        /* V6 */
        { int done=0; for(uint32_t i=0;i<ne && !done;i++) for(uint32_t j=i+1;j<ne;j++) if(rd32(s1,(size_t)i*S1)==rd32(s1,(size_t)j*S1)){
              FAIL("V6","duplicate event Id 0x%08x at indices %u and %u",rd32(s1,(size_t)i*S1),i,j); done=1; break; } }

        /* V3 / V1 */
        uint8_t *paired=(uint8_t*)calloc((size_t)nr+1,1);
        if(dia==2){
            /* DA: one table; a body's region is its class (codec 1 / 3 -> tag 1); bodies back to back */
            uint32_t pc=rd32(s4,8), pe=rd32(s4,12), G=rd32(s4,16);
            if(rd32(s4,4)!=0x14 || pe!=20+pc*8 || G>8 || (uint64_t)pe+(uint64_t)G*16>s4n) FAIL("V3","§4's table (%u pairs, %u regions at 0x%x) does not fit its 0x%x bytes",pc,G,pe,s4n);
            else {
                uint32_t run[8]={0}, tag[8]; for(uint32_t g=0;g<G;g++) tag[g]=rd32(s4,pe+g*16);
                int offok=1;
                for(uint32_t q=0;q<pc;q++){
                    uint32_t raw=rd32(s4,20+q*8), off=rd32(s4,20+q*8+4), idx=raw&0x3FFFFFFFu;
                    if(idx>=nr){ FAIL("V3","§4 pair %u names resource %u, past the bank's %u",q,idx,nr); break; }
                    if(!(raw&0x40000000u)!=!lm || !(raw&0x80000000u)!=!(dtype==1)){ FAIL("V10","§4 pair %u word 0x%08x has the wrong flags",q,raw); break; }
                    const uint8_t *r=s2+(size_t)idx*S2;
                    if(rd32(r,4)!=1){ FAIL("V3","§4 pair %u names a %s, not a Sample",q,ct_type(rd32(r,4))); break; }
                    if(paired[idx]){ FAIL("V3","resource %u has two inline bodies in §4",idx); break; }
                    paired[idx]=1;
                    uint32_t want= rd32(r,0x48)!=0, g=0; if(G>1) for(uint32_t t=0;t<G;t++) if(tag[t]==want) g=t;
                    if(off!=run[g] && offok){ FAIL("V3","§4 pair %u (resource %u) at offset %u, its region's running offset is %u",q,idx,off,run[g]); offok=0; }
                    run[g]+=rd32(r,8);
                }
                uint64_t db=(uint64_t)base+manif, cat=0;
                for(uint32_t g=0;g<G;g++){
                    uint32_t asz=rd32(s4,pe+g*16+4), sz=rd32(s4,pe+g*16+8), rb=rd32(s4,pe+g*16+12);
                    if(offok && sz!=run[g]) FAIL("V3","§4 region %u is %u bytes, its bodies %u",g,sz,run[g]);
                    if(asz!=a800(sz)) FAIL("V3","§4 region %u's rounded size 0x%x is not 0x%x rounded to 0x800",g,asz,sz);
                    if((uint64_t)rb!=db) FAIL("V1","§4 region %u's dataBase 0x%x, its bytes are at 0x%llx (onset-static risk)",g,rb,(unsigned long long)db);
                    db+=asz; cat+=asz;
                }
                if((uint64_t)base+manif+cat!=next) FAIL("V3","§4's regions hold %llu bytes of data, the bank has %u",(unsigned long long)cat,next-(base+manif));
            }
        } else
        {   uint32_t G=rd32(s4,4)/20;
            if(G!=h18) FAIL("V3","§4 has %u sub-block(s), the header says %u",G,h18);
            if(G<1 || G>8 || G*20>s4n) FAIL("V3","§4's sub-block table (%u) does not fit its 0x%x bytes",G,s4n);
            else {
                uint64_t db=(uint64_t)base+manif, cat=0;
                for(uint32_t g=0;g<G;g++){
                    const uint8_t *h=s4+g*20; uint32_t po=rd32(h,4), pc=rd32(h,8), ro=rd32(h,12), rc=rd32(h,16);
                    if((uint64_t)po+(uint64_t)pc*8>s4n || (uint64_t)ro+(uint64_t)rc*16>s4n){ FAIL("V3","§4 sub-block %u's pairs or region run past §4",g); break; }
                    if(rc!=(pc?1u:0u)){ FAIL("V3","§4 sub-block %u has %u pair(s) and %u region(s)",g,pc,rc); continue; }
                    uint32_t run=0; int ok=1, offok=1;
                    for(uint32_t q=0;q<pc;q++){
                        uint32_t raw=rd32(s4,po+q*8), off=rd32(s4,po+q*8+4), idx=raw&0x3FFFFFFFu;
                        if(idx>=nr){ FAIL("V3","§4 sub-block %u pair %u names resource %u, past the bank's %u",g,q,idx,nr); ok=0; break; }
                        if(!(raw&0x40000000u)!=!lm || !(raw&0x80000000u)!=!(dtype==1)){ FAIL("V10","§4 sub-block %u pair %u word 0x%08x has the wrong flags",g,q,raw); ok=0; break; }
                        if(rd32(s2,(size_t)idx*S2+4)!=1){ FAIL("V3","§4 sub-block %u pair %u names a %s, not a Sample",g,q,ct_type(rd32(s2,(size_t)idx*S2+4))); ok=0; break; }
                        if(paired[idx]){ FAIL("V3","resource %u has two inline bodies in §4",idx); ok=0; break; }
                        paired[idx]=1;
                        /* reported once; the walk goes on so the rest still count as inline */
                        if(off!=run && offok){ FAIL("V3","§4 sub-block %u pair %u (resource %u) at offset %u, the running offset is %u",g,q,idx,off,run); offok=0; }
                        run+=al4(rd32(s2,(size_t)idx*S2+8));
                    }
                    if(!ok || !rc) continue;
                    uint32_t sz=rd32(s4,ro+4), sz2=rd32(s4,ro+8), rb=rd32(s4,ro+12);
                    if(offok && (sz!=run || sz2!=run)) FAIL("V3","§4 sub-block %u's region is %u/%u bytes, its bodies %u",g,sz,sz2,run);
                    if((uint64_t)rb!=db) FAIL("V1","§4 sub-block %u's region dataBase 0x%x, its bytes are at 0x%llx (onset-static risk)",g,rb,(unsigned long long)db);
                    db+=sz; cat+=sz;
                }
                if((uint64_t)base+manif+cat!=next) FAIL("V3","§4's regions hold %llu bytes of data, the bank has %u",(unsigned long long)cat,next-(base+manif));
            }
        }

        /* V8: resources -- owners, element lists, names */
        for(uint32_t i=0;i<nr;i++){
            const uint8_t *r=s2+(size_t)i*S2; uint32_t et=rd32(r,4), so=rd32(r,NO);
            if(so!=0xFFFFFFFFu){
                if(so>=s3n){ if(et==1 && !paired[i]) FAIL("V8","resource %u (Sample) names its file at §3 0x%x, past §3's 0x%x",i,so,s3n); }
                else if(et==1 && !paired[i]){
                    const char *nm=(const char*)s3+so; uint32_t L=0; while(so+L<s3n && nm[L] && L<128) L++;
                    while(L && nm[L-1]==' ') L--;
                    int ok= L>=5 && nm[L-4]=='.';
                    for(uint32_t c=0;c<L && ok;c++) if((unsigned char)nm[c]<0x20 || (unsigned char)nm[c]>0x7e) ok=0;
                    if(!ok) FAIL("V8","resource %u (Sample) names no file at §3 0x%x",i,so);
                }
            } else if(et==1 && !paired[i]) FAIL("V3","resource %u is a Sample with neither a file nor an inline body",i);
            int st=ct_stride(dia,et); if(!st) continue;
            uint32_t o=rd32(r,0x0C), c=rd32(r,(size_t)ct_cnt(dia,et));
            if(o>=s3n){ FAIL("V8","resource %u (%s): its elements at §3 0x%x are past §3's 0x%x",i,ct_type(et),o,s3n); continue; }
            if(c>4096) continue;     /* a stale record (retail keeps a few) is not walked */
            if((uint64_t)o+(uint64_t)c*(uint64_t)st>s3n){ FAIL("V8","resource %u (%s): %u element(s) at §3 0x%x run past §3",i,ct_type(et),c,o); continue; }
            for(uint32_t e=0;e<c;e++){
                uint32_t v=rd32(s3,o+e*(uint32_t)st), ix=v&0x3FFFFFFFu;
                if(v>=0xFFFFFFFEu) continue;
                int cross= dtype!=1 && (v&0x80000000u);
                uint32_t lim= cross? F.nr : nr;
                if(!(v&0x40000000u)!=!lm || (dtype==1 && !(v&0x80000000u))){ FAIL("V10","resource %u (%s) element %u word 0x%08x has the wrong flags",i,ct_type(et),e,v); break; }
                if(cross && fx<0){ FAIL("V10","resource %u (%s) element %u names the fix bank, which the container lacks",i,ct_type(et),e); break; }
                if(ix>=lim){ FAIL("V8","resource %u (%s) element %u names resource %u, past the %s's %u",i,ct_type(et),e,ix,cross?"fix bank":"bank",lim); break; }
            }
        }

        /* V8 / V10: events */
        for(uint32_t g=0;g<ne;g++){
            const uint8_t *e=s1+(size_t)g*S1; uint32_t t=rd32(e,4);
            int nw= (t==1||t==5||t==2||(dia==2 && t==10))? 1 : t==4? 2 : 0, isev= t==2||t==4;
            for(int w=0;w<nw;w++){
                uint32_t v=rd32(e,8+(size_t)w*4), ix=v&0x3FFFFFFFu;
                if(v>=0xFFFFFFFEu){ if(t==1||t==5) FAIL("V8","event 0x%08x plays nothing",rd32(e,0)); continue; }
                int cross= dtype!=1 && (v&0x80000000u);
                if(!(v&0x40000000u)!=!lm || (dtype==1 && !(v&0x80000000u))){ FAIL("V10","event 0x%08x word 0x%08x has the wrong flags",rd32(e,0),v); continue; }
                if(cross && fx<0){ FAIL("V10","event 0x%08x names the fix bank, which the container lacks",rd32(e,0)); continue; }
                uint32_t lim= isev? (cross? F.ne : ne) : (cross? F.nr : nr);
                if(ix>=lim) FAIL("V8","event 0x%08x names %s %u, past the %s's %u",rd32(e,0),isev?"event":"resource",ix,cross?"fix bank":"bank",lim);
            }
        }

        /* V11: what the Plays reach */
        {   uint8_t *reach=(uint8_t*)calloc((size_t)nr+1,1); uint32_t *stk=(uint32_t*)malloc(sizeof(uint32_t)*((size_t)nr+1)); int sp=0;
            for(uint32_t g=0;g<ne;g++){ const uint8_t *e=s1+(size_t)g*S1; uint32_t t=rd32(e,4), v=rd32(e,8);
                if((t!=1&&t!=5&&!(dia==2 && t==10)) || v>=0xFFFFFFFEu || (dtype!=1 && (v&0x80000000u))) continue;
                uint32_t ix=v&0x3FFFFFFFu; if(ix<nr && !reach[ix]){ reach[ix]=1; stk[sp++]=ix; } }
            while(sp){ uint32_t i=stk[--sp]; const uint8_t *r=s2+(size_t)i*S2; uint32_t et=rd32(r,4); int st=ct_stride(dia,et); if(!st) continue;
                uint32_t o=rd32(r,0x0C), c=rd32(r,(size_t)ct_cnt(dia,et)); if(o>=s3n || c>4096) continue;
                for(uint32_t e=0;e<c && (uint64_t)o+(uint64_t)(e+1)*(uint32_t)st<=s3n;e++){ uint32_t v=rd32(s3,o+e*(uint32_t)st);
                    if(v<0xFFFFFFFEu && !(dtype!=1 && (v&0x80000000u))){ uint32_t ix=v&0x3FFFFFFFu; if(ix<nr && !reach[ix]){ reach[ix]=1; stk[sp++]=ix; } } } }
            long un=0; for(uint32_t i=0;i<nr;i++) if(!reach[i]){ un++;
                const uint8_t *r=s2+(size_t)i*S2;
                if(un<=12) WARN("V11","resource %u (0x%08x, a %s) is reached by no event",i,rd32(r,0),ct_type(rd32(r,4))); }
            if(un>12){ dare_log(DARE_LOG_INFO,"  [warn V11] %-14s ... %ld more unreached resource(s)\n",name,un-12); warnings+=un-12; }
            free(reach); free(stk);
        }
        free(paired);
        if(!bank_fail) banks_ok++;
        #undef FAIL
        #undef WARN
    }
    dare_log(DARE_LOG_INFO,"RESULT: %ld/%u banks clean, %ld failure(s), %ld warning(s)\n",banks_ok,count,failures,warnings);
    if(out_warn) *out_warn=warnings;
    return failures? 2 : 0;
}
