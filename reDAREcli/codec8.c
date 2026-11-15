/* codec-8: Ubisoft's multi-tap adaptive ADPCM (SC1 Music SS0 / Dialogue LS0, also Xbox
 * proto .LS2/.SS2), 4-bit and 6-bit kernels, decode and encode. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dare.h"

typedef uint64_t u64; typedef uint32_t u32; typedef int32_t i32;
typedef int16_t i16; typedef uint16_t u16; typedef uint8_t u8;
typedef int64_t i64;   /* long is 32-bit on Win64 */

static inline i32 sat_i16(i32 v){ return v>32767?32767:(v<-32768?-32768:v); }
static inline i32 lane16(u64 q,int i){ return (i16)((q>>(16*i))&0xFFFFu); }
static inline i32 lane32(u64 q,int i){ return (i32)(u32)((q>>(32*i))&0xFFFFFFFFu); }
static inline u64 pack16(i32 a,i32 b,i32 c,i32 d){
    return ((u64)(a&0xFFFF))|((u64)(b&0xFFFF)<<16)|((u64)(c&0xFFFF)<<32)|((u64)(d&0xFFFF)<<48);
}
static inline u64 pack32(i32 a,i32 b){ return ((u64)(u32)a)|((u64)(u32)b<<32); }
static inline i32 lo32(u64 q){ return lane32(q,0); }

static u64 pmaddwd(u64 a,u64 b){
    i32 a0=lane16(a,0),a1=lane16(a,1),a2=lane16(a,2),a3=lane16(a,3);
    i32 b0=lane16(b,0),b1=lane16(b,1),b2=lane16(b,2),b3=lane16(b,3);
    return pack32(a0*b0+a1*b1, a2*b2+a3*b3);
}
static u64 paddsw(u64 a,u64 b){ return pack16(sat_i16(lane16(a,0)+lane16(b,0)),sat_i16(lane16(a,1)+lane16(b,1)),sat_i16(lane16(a,2)+lane16(b,2)),sat_i16(lane16(a,3)+lane16(b,3))); }
static u64 psubsw(u64 a,u64 b){ return pack16(sat_i16(lane16(a,0)-lane16(b,0)),sat_i16(lane16(a,1)-lane16(b,1)),sat_i16(lane16(a,2)-lane16(b,2)),sat_i16(lane16(a,3)-lane16(b,3))); }
static u64 paddw(u64 a,u64 b){ return pack16(lane16(a,0)+lane16(b,0),lane16(a,1)+lane16(b,1),lane16(a,2)+lane16(b,2),lane16(a,3)+lane16(b,3)); }
static u64 psubw(u64 a,u64 b){ return pack16(lane16(a,0)-lane16(b,0),lane16(a,1)-lane16(b,1),lane16(a,2)-lane16(b,2),lane16(a,3)-lane16(b,3)); }
static u64 psraw(u64 a,int n){ if(n>15)n=15; return pack16(lane16(a,0)>>n,lane16(a,1)>>n,lane16(a,2)>>n,lane16(a,3)>>n); }
static u64 psrad(u64 a,int n){ if(n>31)n=31; return pack32(lane32(a,0)>>n, lane32(a,1)>>n); }
static u64 pslld(u64 a,int n){ if(n>=32)return 0; return pack32((i32)((u32)lane32(a,0)<<n),(i32)((u32)lane32(a,1)<<n)); }
static u64 psrld(u64 a,int n){ if(n>=32)return 0; return pack32((i32)((u32)lane32(a,0)>>n),(i32)((u32)lane32(a,1)>>n)); }
static u64 psllq(u64 a,int n){ return n>=64?0:(a<<n); }
static u64 psrlq(u64 a,int n){ return n>=64?0:(a>>n); }
static u64 pmullw(u64 a,u64 b){ return pack16((lane16(a,0)*lane16(b,0))&0xFFFF,(lane16(a,1)*lane16(b,1))&0xFFFF,(lane16(a,2)*lane16(b,2))&0xFFFF,(lane16(a,3)*lane16(b,3))&0xFFFF); }
static u64 pmulhw(u64 a,u64 b){ return pack16(((lane16(a,0)*lane16(b,0))>>16)&0xFFFF,((lane16(a,1)*lane16(b,1))>>16)&0xFFFF,((lane16(a,2)*lane16(b,2))>>16)&0xFFFF,((lane16(a,3)*lane16(b,3))>>16)&0xFFFF); }
static u64 punpcklwd(u64 a,u64 b){ return pack16(lane16(a,0),lane16(b,0),lane16(a,1),lane16(b,1)); }
static u64 punpckhdq(u64 a,u64 b){ return pack32(lane32(a,1),lane32(b,1)); }
static u64 paddd(u64 a,u64 b){ return pack32(lane32(a,0)+lane32(b,0),lane32(a,1)+lane32(b,1)); }
static u64 packssdw(u64 a,u64 b){ return pack16(sat_i16(lane32(a,0)),sat_i16(lane32(a,1)),sat_i16(lane32(b,0)),sat_i16(lane32(b,1))); }
static u64 pcmpgtw(u64 a,u64 b){ return pack16(lane16(a,0)>lane16(b,0)?-1:0,lane16(a,1)>lane16(b,1)?-1:0,lane16(a,2)>lane16(b,2)?-1:0,lane16(a,3)>lane16(b,3)?-1:0); }
static u64 pandn(u64 a,u64 b){ return (~a)&b; }
static u64 paddusw(u64 a,u64 b){ u64 r=0; int i; for(i=0;i<4;i++){ u32 x=(a>>(16*i))&0xFFFF,y=(b>>(16*i))&0xFFFF,s=x+y; if(s>0xFFFF)s=0xFFFF; r|=((u64)s)<<(16*i);} return r; }

static const i32 STEP_MAG_4BIT[8]={ (i32)0xFA0A1F00, 8,269,425,545,645,745,850 };
static const i32 STEP_OUT_4BIT[8]={ -1536,2314,5243,8192,14336,25354,45445,143626 };
static const i32 MAIN_LOOKUP[66]={
 1024,1031,1053,1076,1099,1123,1148,1172,1198,1224,1251,1278,1306,1334,1363,1393,
 1423,1454,1485,1518,1551,1584,1619,1654,1690,1726,1764,1802,1841,1881,1922,1964,2007,
 -1024,-1031,-1053,-1076,-1099,-1123,-1148,-1172,-1198,-1224,-1251,-1278,-1306,-1334,
 -1363,-1393,-1423,-1454,-1485,-1518,-1551,-1584,-1619,-1654,-1690,-1726,-1764,-1802,
 -1841,-1881,-1922,-1964,-2007 };
static u64 MC000,MC008,MC010,MC018,MC020,MC028,MCE8,MCF0,MCF8;
static const u64 MCE0=0x00FE00FFull;
static void init_consts(void){
    MC000=pack16(-4096,-4096,-4096,-4096); MC008=pack16(0,1024,0,0);
    MC010=pack16(-1,0,0,0); MC018=pack16(30719,30719,30720,30720);
    MC020=pack16(1,1,1,1); MC028=pack16(0x0C00,0x00FF,0x00FE,0x0002);
    MCE8=pack16(2048,2048,2048,2048); MCF0=pack16(255,255,255,255); MCF8=pack16(-1,-1,-1,-1);
}

typedef struct {
    i32 step_magnitude, prev_hi_dot, prev_prev_hi_dot;
    i16 coef_lo[2], coef_hi[4], hist_pred[2], hist_delta[4], delta_save;
} State;
static void state_init(State*s){ memset(s,0,sizeof(*s)); s->step_magnitude=1280; }

static i16 decode_nibble(State*st,u8 nibble){
    nibble&=0xF;
    u32 cl_lo_dword=((u32)(u16)st->coef_lo[0])|((u32)(u16)st->coef_lo[1]<<16);
    u32 hp_dword=((u32)(u16)st->hist_pred[0])|((u32)(u16)st->hist_pred[1]<<16);
    u64 slow_qword=pack16(st->coef_hi[0],st->coef_hi[1],st->coef_hi[2],st->coef_hi[3]);
    u64 hd_qword=pack16(st->hist_delta[0],st->hist_delta[1],st->hist_delta[2],st->hist_delta[3]);
    u64 prev_dot_qword=((u64)(u32)st->prev_hi_dot)|((u64)(u32)st->prev_prev_hi_dot<<32);
    i32 entry_step_mag=st->step_magnitude;

    u64 mm0=cl_lo_dword, mm6=hp_dword, mm2=slow_qword, mm4=hd_qword, mm1, mm3;
    mm0=pmaddwd(mm0,mm6);
    i32 centered=(i32)(nibble&0xF)-7;
    i16 si_save=st->hist_delta[3];
    mm3=hd_qword;
    mm0=psrad(mm0,0xA);
    i32 mag=centered<0?-centered:centered;
    mm2=pmaddwd(mm2,mm3);
    i32 dot_lo_lo32=lo32(mm0);
    mm1=mm2;
    i32 step_full=STEP_MAG_4BIT[mag<7?mag:7]+entry_step_mag;
    mm1=punpckhdq(mm1,mm2);
    i32 step_aligned=(i32)((u32)step_full & 0xFFFFFF00u);
    mm1=paddd(mm1,mm2);
    mm1=psrad(mm1,0xA);
    int sign_half=centered<0?33:0;
    int step_lo_idx=(int)(((step_full-step_aligned)>>3)&0xFF);
    int idx=sign_half+step_lo_idx;
    i32 main_val=(idx>=0&&idx<66)?MAIN_LOOKUP[idx]:0;
    u32 cl_shift=((u32)step_aligned>>8)&0x1F;
    i32 dot_hi_lo32=lo32(mm1);
    mm4=psllq(mm4,0x10);
    i32 shifted=(i32)(((u32)main_val)<<cl_shift);
    shifted=shifted>>0xA;
    i32 mask=(step_aligned>=1)?-1:0;
    i32 delta=(mask==-1)?shifted:0;
    i32 result_i32=(i32)((u32)dot_hi_lo32+(u32)delta+(u32)dot_lo_lo32);
    i32 var_8_dot_hi=dot_hi_lo32;

    u64 mm5=(u32)result_i32;
    mm6=psllq(mm6,0x10);
    mm0=(u32)delta;
    mm5=pslld(mm5,0x10);
    mm2=prev_dot_qword;
    mm0=pslld(mm0,0x10);
    mm3=MC028;
    mm5=psrld(mm5,0x10);
    mm0=psrld(mm0,0x10);
    mm5|=mm6;
    mm4|=mm0;
    mm1=paddw(mm1,mm0);
    u32 new_hp_dword=(u32)lo32(mm5);
    mm2=packssdw(mm2,mm5);
    u64 new_hd_qword=mm4;
    mm2=psllq(mm2,0x10);
    i16 new_delta_save=si_save;
    u32 branch_test=(u32)lo32(mm1)&0xFFFF;
    mm1=pslld(mm1,0x10);
    int is_silence=(branch_test==0);

    i32 new_step_mag;
    if(is_silence){
        mm1=pack16(st->coef_lo[0],st->coef_lo[1],0,0);
        mm3=MCE0;
        mm2=mm1;
        mm1=pmullw(mm1,mm3);
        mm2=pmulhw(mm2,mm3);
        mm1=punpcklwd(mm1,mm2);
        mm1=psrad(mm1,8);
        mm1=packssdw(mm1,mm3);
        u64 mm0a=new_hd_qword;
        u64 mm7a=(u32)entry_step_mag;
        mm0a=psllq(mm0a,0x30);
        u64 mm4a=0xF6;
        u64 mm6a_save=mm0a;
        mm0a=psrlq(mm0a,0x20);
        i32 stepout=STEP_OUT_4BIT[mag<7?mag:7];
        mm0a|=mm6a_save;
        i32 h1=lane16(new_hd_qword,1),h2=lane16(new_hd_qword,2),h3=lane16(new_hd_qword,3);
        u64 mm6a_2a=pack16(h1,h2,h3,new_delta_save);
        mm0a=psrad(mm0a,0x20);
        mm0a&=MC000;
        mm7a=pmaddwd(mm7a,mm4a);
        mm2=MCF0;
        u64 c=pcmpgtw(mm6a_2a,MCF8);
        c=pandn(c,MCF8);
        mm2=pmullw(mm2,slow_qword);
        mm0a|=MCE8;
        c=paddusw(c,MC020);
        i32 edi_step=lo32(mm7a);
        mm0a=pmullw(mm0a,c);
        new_step_mag=(stepout+edi_step)>>8;
        mm2=paddsw(mm2,mm0a);
        if(new_step_mag<0x10F)new_step_mag=0x10F; else if(new_step_mag>0xA00)new_step_mag=0xA00;
        mm2=psraw(mm2,8);
        mm6=0;
    } else {
        u64 mm0b=pack16(st->coef_lo[0],st->coef_lo[1],0,0);
        mm1=psrad(mm1,0x1F);
        mm1|=MC020;
        mm4=paddsw(new_hd_qword,mm2);
        mm4=psraw(mm4,0xF);
        mm5=mm3;
        mm4|=MC020;
        mm0b=pslld(mm0b,0x10);
        u64 mm7b=MC018;
        mm4=psrlq(mm4,0x10);
        mm4=pmullw(mm4,mm1);
        mm1=pack16(st->coef_lo[0],st->coef_lo[1],0,0);
        mm5=psrlq(mm5,0x20);
        mm1=psllq(mm1,0x20);
        mm2=mm4;
        mm1=psrlq(mm1,0x30);
        mm4&=MC010;
        mm4|=mm0b;
        u64 mm6b=(u32)entry_step_mag;
        mm3=pmaddwd(mm3,mm4);
        u64 mm4_ecx=0xF6;
        mm6b=pmaddwd(mm6b,mm4_ecx);
        mm3=psrld(mm3,8);
        mm4=mm3;
        mm3=pslld(mm3,2);
        i32 edi_step=lo32(mm6b);
        mm3=paddsw(mm3,mm7b);
        mm3=psubsw(mm3,mm7b);
        mm7b=psrlq(mm7b,0x20);
        u64 mm0c=new_hd_qword;
        mm3=psubsw(mm3,mm7b);
        mm0c=psllq(mm0c,0x30);
        mm3=paddsw(mm3,mm7b);
        u64 mm6c_save=mm0c;
        mm3&=MC010;
        mm0c=psrlq(mm0c,0x20);
        mm3|=MC008;
        mm0c|=mm6c_save;
        mm3=pmullw(mm3,mm2);
        mm2=mm3;
        mm0c=psrad(mm0c,0x20);
        mm0c&=MC000;
        mm2=psrlq(mm2,0x10);
        i32 h1=lane16(new_hd_qword,1),h2=lane16(new_hd_qword,2),h3=lane16(new_hd_qword,3);
        u64 mm6c_2a=pack16(h1,h2,h3,new_delta_save);
        mm2=psubw(mm2,mm3);
        u64 c=pcmpgtw(mm6c_2a,MCF8);
        mm2=pslld(mm2,0x10);
        c=pandn(c,MCF8);
        mm1|=mm2;
        c=paddusw(c,MC020);
        mm1=pmaddwd(mm1,mm5);
        i32 stepout=STEP_OUT_4BIT[mag<7?mag:7];
        new_step_mag=(stepout+edi_step)>>8;
        if(new_step_mag<0x10F)new_step_mag=0x10F; else if(new_step_mag>0xA00)new_step_mag=0xA00;
        mm2=MCF0;
        mm1=psrad(mm1,8);
        mm0c|=MCE8;
        mm1=pslld(mm1,0x10);
        mm2=pmullw(mm2,slow_qword);
        mm4=pslld(mm4,0x10);
        mm0c=pmullw(mm0c,c);
        mm6=0;
        mm4=psrld(mm4,0x10);
        mm2=paddsw(mm2,mm0c);
        mm1|=mm4;
        mm2=psraw(mm2,8);
    }

    /* saturation ladder */
    u64 new_slow_qword=mm2;
    u64 mm4_lad=0x7CFF0000ull;
    u64 mm2l=mm1;
    u64 mm1l=punpcklwd(mm1,mm6);
    mm2l=paddsw(mm2l,mm4_lad);
    u64 mm5_lad=0x83000000ull;
    mm1l=psrlq(mm1l,0x20);
    mm2l=psubsw(mm2l,mm4_lad);
    mm2l=paddsw(mm2l,mm5_lad);
    i32 mm1d=lo32(mm1l);
    mm2l=psubsw(mm2l,mm5_lad);
    i32 ecx_clamp=(i32)((u32)(0x3C0-mm1d));
    i32 edx_clamp=(i32)((u32)(0x7FFF-ecx_clamp));
    u64 mm5_lad2=(u32)edx_clamp;
    i32 prev_dot1=st->prev_hi_dot;
    mm2l=paddsw(mm2l,mm5_lad2);
    mm2l=psubsw(mm2l,mm5_lad2);

    /* commit */
    st->step_magnitude=new_step_mag;
    st->prev_prev_hi_dot=prev_dot1;
    st->prev_hi_dot=var_8_dot_hi;
    u32 cl_lo_new=(u32)lo32(mm2l);
    st->coef_lo[0]=(i16)(cl_lo_new&0xFFFF);
    st->coef_lo[1]=(i16)((cl_lo_new>>16)&0xFFFF);
    st->coef_hi[0]=(i16)lane16(new_slow_qword,0); st->coef_hi[1]=(i16)lane16(new_slow_qword,1);
    st->coef_hi[2]=(i16)lane16(new_slow_qword,2); st->coef_hi[3]=(i16)lane16(new_slow_qword,3);
    { u64 hp=(u64)new_hp_dword; st->hist_pred[0]=(i16)lane16(hp,0); st->hist_pred[1]=(i16)lane16(hp,1); }
    st->hist_delta[0]=(i16)lane16(new_hd_qword,0); st->hist_delta[1]=(i16)lane16(new_hd_qword,1);
    st->hist_delta[2]=(i16)lane16(new_hd_qword,2); st->hist_delta[3]=(i16)lane16(new_hd_qword,3);
    st->delta_save=new_delta_save;

    /* tail clamps on coef_lo */
    i32 cl1=st->coef_lo[1];
    if(cl1> 0x300 || cl1<-0x300){ cl1=cl1>=0?0x300:-0x300; st->coef_lo[1]=(i16)cl1; }
    i32 cl0=st->coef_lo[0];
    i32 bound=0x3C0-cl1;
    if(cl0>bound || cl0<-bound){ int sign=cl0>=0?1:-1; st->coef_lo[0]=(i16)sat_i16(sign*bound); }

    return (i16)result_i32;
}

static void unpack_nibbles(const u8*src,int srclen,u8*out,int count){
    int written=0,s=0;
    while(written<count){
        u32 lo=(s+4<=srclen)?(src[s]|(src[s+1]<<8)|(src[s+2]<<16)|((u32)src[s+3]<<24)):0;
        u32 hi=(s+8<=srclen)?(src[s+4]|(src[s+5]<<8)|(src[s+6]<<16)|((u32)src[s+7]<<24)):0;
        u64 q=((u64)lo<<32)|hi; s+=8;
        int shift; for(shift=60; shift>=0 && written<count; shift-=4) out[written++]=(q>>shift)&0xF;
    }
}

typedef struct { i16*d; size_t n,cap; } Vec;
static void vpush(Vec*v,i16 x){ if(v->n==v->cap){ v->cap=v->cap?v->cap*2:1<<20; v->d=(i16*)realloc(v->d,v->cap*sizeof(i16)); } v->d[v->n++]=x; }

typedef struct { u32 total_size,outer_calls,tail,block_size,channels,sample_rate,subtype,bits,kernel,separate_flag; } Hdr;
static u32 rd32(const u8*p,int o){ return p[o]|(p[o+1]<<8)|(p[o+2]<<16)|((u32)p[o+3]<<24); }
static int parse_header(const u8*d,int len,Hdr*h){
    if(len<0x40||rd32(d,0)!=8) return 0;
    h->total_size=rd32(d,4); h->outer_calls=rd32(d,8); h->tail=rd32(d,0xC);
    h->block_size=rd32(d,0x10); h->channels=rd32(d,0x14); h->sample_rate=rd32(d,0x18);
    h->separate_flag=rd32(d,0x1C);   /* 1 = joint mid/side (retail), 0 = direct L/R (Xbox proto) */
    h->bits=rd32(d,0x24);            /* 4, or 6 on PC DLC */
    h->kernel=rd32(d,0x28);          /* 1 = 4-bit, 3 = 6-bit */
    h->subtype=rd32(d,0x2C); return 1;
}
static int plausible(const u8*d,int len,int at){
    if(at+0x40>len) return 0;
    u32 codec=rd32(d,at),block=rd32(d,at+0x10),ch=rd32(d,at+0x14),rate=rd32(d,at+0x18),init=rd32(d,at+0x34);
    if(codec!=8||block!=0x600||(ch!=1&&ch!=2)||init!=1280) return 0;
    switch(rate){case 8000:case 11025:case 16000:case 22050:case 24000:case 32000:case 36000:
                 case 44100:case 48000:return 1;}   /* 24000 is Essentials' dialogue rate */
    return 0;
}
#define FILE_HEADER 0x30
#define STATE_HDR 52
#define SRC_PER_CHUNK 768
#define CHUNK_STRIDE 769
/* 6-bit kernel (PC DLC): a scalar double-integrator, not the MMX FIR above */
static const i32 STEP_MAG_6BIT[32]={
    (i32)0xFA0A1F00,-369,-245,-133,-33,56,135,207,275,338,395,448,499,548,593,635,
    676,717,755,791,825,858,889,919,948,975,1003,1029,1054,1078,1103,1132 };
static const i32 STEP_OUT_6BIT[32]={
    1800,1800,1800,2048,3072,4096,5000,5056,5184,5240,6144,6880,9624,12880,14952,18040,
    20480,22920,25600,28040,32560,35840,40960,45832,51200,56320,63488,67704,75776,89088,102400,0 };

typedef struct { i32 sm, pr, pd; } State6;
static void state6_init(State6*s){ s->sm=1280; s->pr=0; s->pd=0; }

static i16 decode6(State6*st,int val){
    int centered=val-31;
    int mag=centered<0?-centered:centered; if(mag>31)mag=31;
    i32 step_full=(i32)((u32)STEP_MAG_6BIT[mag]+(u32)st->sm);
    i32 step_aligned=(i32)((u32)step_full & 0xFFFFFF00u);
    int idx=((step_full & 0xff)>>3)+(centered<0?33:0);
    i32 main_val=(idx>=0&&idx<66)?MAIN_LOOKUP[idx]:0;
    u32 sh=((u32)step_full>>8)&0x1f;
    i32 shifted=(i32)(((u32)main_val)<<sh); shifted>>=10;
    i32 delta=(step_aligned>=1)?shifted:0;
    i32 result=(i32)((u32)st->pd+(u32)delta+(u32)st->pr);
    i32 edi=(st->sm & 0xffff)*246;
    i32 newsm=(STEP_OUT_6BIT[mag]+edi)>>8;
    if(newsm<0x10f)newsm=0x10f; else if(newsm>0xa00)newsm=0xa00;
    st->pd=delta; st->pr=result; st->sm=newsm;
    return (i16)result;
}

static void unpack6(const u8*src,int srclen,i32*out,int count){
    u32 pos=0; u64 acc=0; int i=0,s=0;
    while(count>0){
        while(pos<6){
            pos+=26;
            u32 dw=(s+4<=srclen)?(src[s]|(src[s+1]<<8)|(src[s+2]<<16)|((u32)src[s+3]<<24)):0; s+=4;
            acc=(acc<<32)|dw;
            out[i++]=(i32)((acc & ((u64)0x3f<<pos))>>pos);
            if(--count==0)return;
        }
        pos-=6;
        out[i++]=(i32)((acc & ((u64)0x3f<<pos))>>pos);
        if(--count==0)return;
    }
}
static int dwords_for6(int count){
    u32 pos=0; int dw=0,p=0;
    while(p<count){ if(pos<6){pos+=26;dw++;p++;} else {pos-=6;p++;} }
    return dw;
}
#define DATA6 1152
#define STRIDE6 1153            /* 1152 data + 1 pad */
static void decode_mono_6bit(const u8*d,int len,const Hdr*h,Vec*v){
    State6 st; state6_init(&st);
    int full=(h->outer_calls>=1)?(int)h->outer_calls-1:0;
    int fm=full/2, lo=full-fm*2, i,k; i32 vals[1536];
    int macro=FILE_HEADER, mb=STATE_HDR+STRIDE6*2;
    for(i=0;i<fm;i++){ int ca=macro+STATE_HDR; int off;
        for(k=0;k<2;k++){ off=ca+k*STRIDE6; unpack6(d+off,len-off,vals,1536); int j; for(j=0;j<1536;j++) vpush(v,decode6(&st,vals[j])); }
        macro+=mb; }
    int off=macro+STATE_HDR;
    for(i=0;i<lo;i++){ unpack6(d+off,len-off,vals,1536); int j; for(j=0;j<1536;j++) vpush(v,decode6(&st,vals[j])); off+=STRIDE6; }
    if(h->tail>0){ int t=(int)h->tail; int need=dwords_for6(t)*4; u8*src=(u8*)calloc(need,1); int avail=len-off; int cc=need<avail?need:avail; if(cc>0)memcpy(src,d+off,cc);
        i32*tv=(i32*)malloc((size_t)t*sizeof(i32)); unpack6(src,need,tv,t); int j; for(j=0;j<t;j++) vpush(v,decode6(&st,tv[j])); free(src); free(tv); }
}

static size_t bank_size(const Hdr*h){
    int full=(h->outer_calls>=1)?(int)h->outer_calls-1:0;
    int fm=full/2, lo=full-fm*2;
    if(h->kernel!=1){            /* 6-bit: mono macroblock [52][1153][1153] */
        int sp=STATE_HDR;
        int macro=sp+STRIDE6*2;
        int part=dwords_for6((int)h->tail)*4-1; if(part<0)part=0;
        return (size_t)FILE_HEADER+(size_t)fm*macro+sp+(size_t)lo*STRIDE6+part;
    }
    int sp=STATE_HDR*(h->subtype==2?2:1);
    int macro=sp+CHUNK_STRIDE*2;
    int part=1+(int)h->tail/2;
    return (size_t)FILE_HEADER+(size_t)fm*macro+sp+(size_t)lo*CHUNK_STRIDE+part;
}
static int next_bank_off(const u8*d,int len,int end){
    int c=(end+3)&~3, p, lim, start;
    if(end<len && plausible(d,len,end)) return end;
    if(c<len && plausible(d,len,c)) return c;
    start=end-4; if(start<0)start=0;
    lim=end+32<len?end+32:len;
    for(p=start;p<lim;p++) if(plausible(d,len,p)) return p;
    return -1;
}

static void decode_mono(const u8*d,int len,const Hdr*h,Vec*v){
    State st; state_init(&st);
    int full=(h->outer_calls>=1)?(int)h->outer_calls-1:0;
    int fm=full/2, lo=full-fm*2, i,k; u8 nibs[1536];
    int macro=FILE_HEADER, mb=STATE_HDR+CHUNK_STRIDE*2;
    for(i=0;i<fm;i++){ int ca=macro+STATE_HDR; int off;
        for(k=0;k<2;k++){ off=ca+k*CHUNK_STRIDE; unpack_nibbles(d+off,len-off,nibs,1536); int j; for(j=0;j<1536;j++) vpush(v,decode_nibble(&st,nibs[j])); }
        macro+=mb; }
    int off=macro+STATE_HDR;
    for(i=0;i<lo;i++){ unpack_nibbles(d+off,len-off,nibs,1536); int j; for(j=0;j<1536;j++) vpush(v,decode_nibble(&st,nibs[j])); off+=CHUNK_STRIDE; }
    if(h->tail>0){ int t=(int)h->tail; int need=((t+15)/16)*8; u8*src=(u8*)calloc(need,1); int avail=len-off; int cc=need<avail?need:avail; if(cc>0)memcpy(src,d+off,cc);
        u8*tn=(u8*)malloc(t); unpack_nibbles(src,need,tn,t); int j; for(j=0;j<t;j++) vpush(v,decode_nibble(&st,tn[j])); free(src); free(tn); }
}
/* even nibbles -> sl, odd -> sr; separate_flag says whether they are mid/side or L/R */
static void decode_stereo(const u8*d,int len,const Hdr*h,Vec*v){
    State sl,sr; state_init(&sl); state_init(&sr);
    int joint = (h->separate_flag != 0);
    #define EMIT_LR(M,S) do{ if(joint){ vpush(v,(i16)sat_i16((M)+(S))); vpush(v,(i16)sat_i16((M)-(S))); } \
                             else      { vpush(v,(i16)sat_i16(M));        vpush(v,(i16)sat_i16(S)); } }while(0)
    int full=(h->outer_calls>=1)?(int)h->outer_calls-1:0;
    int fm=full/2, lo=full-fm*2, i,k; u8 nibs[1536]; int sp=STATE_HDR*2;
    int macro=FILE_HEADER, mb=sp+CHUNK_STRIDE*2;
    for(i=0;i<fm;i++){ int ca=macro+sp; int off;
        for(k=0;k<2;k++){ off=ca+k*CHUNK_STRIDE; unpack_nibbles(d+off,len-off,nibs,1536); int j; for(j=0;j<1536;j+=2){ i32 mid=decode_nibble(&sl,nibs[j]), side=decode_nibble(&sr,nibs[j+1]); EMIT_LR(mid,side); } }
        macro+=mb; }
    int off=macro+sp;
    for(i=0;i<lo;i++){ unpack_nibbles(d+off,len-off,nibs,1536); int j; for(j=0;j<1536;j+=2){ i32 mid=decode_nibble(&sl,nibs[j]), side=decode_nibble(&sr,nibs[j+1]); EMIT_LR(mid,side); } off+=CHUNK_STRIDE; }
    if(h->tail>0){ int t=(int)h->tail; int need=((t+15)/16)*8; u8*src=(u8*)calloc(need,1); int avail=len-off; int cc=need<avail?need:avail; if(cc>0)memcpy(src,d+off,cc);
        u8*tn=(u8*)malloc(t); unpack_nibbles(src,need,tn,t); int j; for(j=0;j+1<t;j+=2){ i32 mid=decode_nibble(&sl,tn[j]), side=decode_nibble(&sr,tn[j+1]); EMIT_LR(mid,side); } free(src); free(tn); }
    #undef EMIT_LR
}

/* Essentials (PSP): codec-8 framing around plain IMA ADPCM, high nibble first. The snapshot is [tag,
 * step index, predictor]; the first keeps the PC template's 1280 step, so an index past 88 starts at 0. */
static int g_ima;
static const int IMA_STEP[89]={
 7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,
 97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,
 658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,
 3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,
 13899,15289,16818,18500,20350,22385,24623,27086,29794,32767 };
static const int IMA_IDX[8]={-1,-1,-1,-1,2,4,6,8};
typedef struct { i32 pred, idx; } ImaSt;
static void ima_load(ImaSt *s, const u8 *snap, int avail){
    if(avail<12) return;
    i32 ix=(i32)rd32(snap,4), pr=(i32)rd32(snap,8);
    s->idx = (ix<0||ix>88)? 0 : ix;
    s->pred = pr<-32768? -32768 : (pr>32767? 32767 : pr);
}
static i16 ima_nib(ImaSt *s, int n){
    int st=IMA_STEP[s->idx], diff=st>>3;
    if(n&4) diff+=st; if(n&2) diff+=st>>1; if(n&1) diff+=st>>2;
    s->pred = (n&8)? s->pred-diff : s->pred+diff;
    if(s->pred>32767) s->pred=32767; else if(s->pred<-32768) s->pred=-32768;
    s->idx+=IMA_IDX[n&7]; if(s->idx<0) s->idx=0; else if(s->idx>88) s->idx=88;
    return (i16)s->pred;
}
static void ima_chunk(ImaSt *a, ImaSt *b, const u8 *src, int srclen, int count, Vec *v){
    for(int i=0;i<count;i++){
        int by=i>>1; u8 x=(by<srclen)? src[by] : 0;
        int nb=(i&1)? (x&0xF) : (x>>4);
        vpush(v, ima_nib((b && (i&1))? b : a, nb));
    }
}
static void decode_ima(const u8*d,int len,const Hdr*h,Vec*v,int stereo){
    ImaSt sl={0,0}, sr={0,0};
    int full=(h->outer_calls>=1)?(int)h->outer_calls-1:0;
    int fm=full/2, lo=full-fm*2, i, sp=STATE_HDR*(stereo?2:1);
    int macro=FILE_HEADER, mb=sp+CHUNK_STRIDE*2;
    #define SNAP(at) do{ if((at)<len){ ima_load(&sl,d+(at),len-(at)); \
        if(stereo && (at)+STATE_HDR<len) ima_load(&sr,d+(at)+STATE_HDR,len-(at)-STATE_HDR); } }while(0)
    for(i=0;i<fm;i++){
        SNAP(macro);
        for(int k=0;k<2;k++){ int off=macro+sp+k*CHUNK_STRIDE; if(off<len) ima_chunk(&sl,stereo?&sr:NULL,d+off,len-off,1536,v); }
        macro+=mb;
    }
    SNAP(macro);
    int off=macro+sp;
    for(i=0;i<lo;i++){ if(off<len) ima_chunk(&sl,stereo?&sr:NULL,d+off,len-off,1536,v); off+=CHUNK_STRIDE; }
    if(h->tail>0 && off<len) ima_chunk(&sl,stereo?&sr:NULL,d+off,len-off,(int)h->tail,v);
    #undef SNAP
}
int codec8_decode_each_ima(const uint8_t *d, size_t n, DareBank **out_banks, int *out_count)
{
    g_ima=1;
    int r=codec8_decode_each(d,n,out_banks,out_count);
    g_ima=0;
    return r;
}

int codec8_decode_each(const uint8_t *d, size_t n,
                       DareBank **out_banks, int *out_count)
{
    init_consts();
    *out_banks = NULL; *out_count = 0;
    int cap = 0, cnt = 0;
    DareBank *banks = NULL;
    int off = 0;
    while (off + 0x40 <= (int)n && plausible(d, (int)n, off)) {
        Hdr h;
        if (!parse_header(d + off, (int)n - off, &h)) break;
        int end = off + (int)bank_size(&h);
        if (end > (int)n) end = (int)n;
        Vec v = {0,0,0};
        int ch;
        if (g_ima && h.kernel == 1) { decode_ima(d + off, end - off, &h, &v, h.subtype == 2); ch = h.subtype == 2 ? 2 : 1; }
        else if (h.kernel != 1) {
            /* 6-bit stereo is unobserved: skip rather than misdecode */
            if (h.subtype == 2) { int no2 = next_bank_off(d,(int)n,end); if(no2<0)break; off=no2; continue; }
            decode_mono_6bit(d + off, end - off, &h, &v); ch = 1;
        }
        else if (h.subtype == 2) { decode_stereo(d + off, end - off, &h, &v); ch = 2; }
        else                     { decode_mono  (d + off, end - off, &h, &v); ch = 1; }
        if (cnt == cap) { cap = cap ? cap*2 : 8; banks = (DareBank*)realloc(banks, cap*sizeof(DareBank)); }
        banks[cnt].channels    = ch;
        banks[cnt].sample_rate = (int)h.sample_rate;
        banks[cnt].pcm         = v.d;
        banks[cnt].nsamp       = v.n;
        cnt++;
        int no = next_bank_off(d, (int)n, end);
        if (no < 0) break;
        off = no;
    }
    *out_banks = banks; *out_count = cnt;
    return cnt > 0 ? 0 : 1;
}

/* (offset, size, frames-per-channel) per bank without decoding: what a §2 external record carries */
int codec8_segment_table(const uint8_t *d, size_t n, int maxseg,
                         long *offs, long *sizes, long *frames, int *count){
    int c=0, off=0;
    while(off+0x40<=(int)n && plausible(d,(int)n,off) && c<maxseg){
        Hdr h; if(!parse_header(d+off,(int)n-off,&h)) break;
        long bs=(long)bank_size(&h);
        /* stereo only for the 4-bit kernel in subtype 2 (+0x14 reads 2 even for mono voice) */
        int ch = (h.kernel==1 && h.subtype==2) ? 2 : 1;
        if(offs)   offs[c]=off;
        if(sizes)  sizes[c]=bs;
        if(frames) frames[c]=(long)(h.total_size/ch);
        c++;
        int end=off+(int)bs; if(end>(int)n) end=(int)n;
        int no=next_bank_off(d,(int)n,end); if(no<0) break; off=no;
    }
    *count=c; return c>0?0:1;
}

#include <limits.h>

/* encoder: analysis-by-synthesis over the decode kernel, joint mid/side stereo; audio-lossless, not
 * byte-exact to a retail bank */
/* the squared error needs 64 bits: a 32-bit long (Win64) picked wrong codes on loud passages */
static u8 enc_best_code(State *st, int target){
    i64 best = INT64_MAX; int bn = 0; State bs = *st;
    for (int n = 0; n < 16; n++){
        State t = *st; int out = (i16)decode_nibble(&t, (u8)n);
        i64 e = (i64)out - target; e *= e;
        if (e < best){ best = e; bn = n; bs = t; }
    }
    *st = bs; return (u8)bn;
}

/* inverse of unpack_nibbles */
static void enc_pack_group(const u8 *nib16, u8 *out8){
    u64 q = 0; for (int i = 0; i < 16; i++) q |= ((u64)(nib16[i] & 0xF)) << (60 - 4*i);
    u32 lo = (u32)(q >> 32), hi = (u32)q;
    out8[0]=lo&0xFF; out8[1]=(lo>>8)&0xFF; out8[2]=(lo>>16)&0xFF; out8[3]=(lo>>24)&0xFF;
    out8[4]=hi&0xFF; out8[5]=(hi>>8)&0xFF; out8[6]=(hi>>16)&0xFF; out8[7]=(hi>>24)&0xFF;
}
static int enc_pack_nibbles(const u8 *nib, int cnt, u8 *out){
    int gb = 0;
    for (int g = 0; g < cnt; g += 16){
        u8 tmp[16]; memset(tmp,0,16); int m = cnt-g; if (m>16) m = 16;
        memcpy(tmp, nib+g, m); enc_pack_group(tmp, out+gb); gb += 8;
    }
    return gb;
}

/* 52-byte per-channel state snapshot; the decoder skips these */
static void enc_put32(u8 *p, u32 v){ p[0]=(u8)v; p[1]=(u8)(v>>8); p[2]=(u8)(v>>16); p[3]=(u8)(v>>24); }
static void enc_put16(u8 *p, int v){ p[0]=(u8)(v&0xFF); p[1]=(u8)((v>>8)&0xFF); }
static void enc_serialize_state(const State *s, int tag, u8 *o){
    memset(o, 0, 52);
    enc_put32(o+0x00,(u32)tag);
    enc_put32(o+0x04,(u32)s->step_magnitude);
    enc_put32(o+0x08,(u32)s->prev_hi_dot);
    enc_put32(o+0x0C,(u32)s->prev_prev_hi_dot);
    enc_put16(o+0x10,s->coef_lo[0]); enc_put16(o+0x12,s->coef_lo[1]);
    enc_put16(o+0x18,s->coef_hi[0]); enc_put16(o+0x1A,s->coef_hi[1]);
    enc_put16(o+0x1C,s->coef_hi[2]); enc_put16(o+0x1E,s->coef_hi[3]);
    enc_put16(o+0x20,s->hist_pred[0]); enc_put16(o+0x22,s->hist_pred[1]);
    enc_put16(o+0x28,s->hist_delta[0]); enc_put16(o+0x2A,s->hist_delta[1]);
    enc_put16(o+0x2C,s->hist_delta[2]); enc_put16(o+0x2E,s->hist_delta[3]);
    enc_put16(o+0x30,s->delta_save);
}

typedef struct { u8 *d; size_t n, cap; } EncBuf;
static void enc_bput(EncBuf *b, const u8 *p, size_t n){
    if (b->n + n > b->cap){ b->cap = (b->n + n)*2 + 64; b->d = (u8*)realloc(b->d, b->cap); }
    memcpy(b->d + b->n, p, n); b->n += n;
}
static void enc_bputb(EncBuf *b, u8 v){ enc_bput(b, &v, 1); }

#define ENC_SPC_STEREO 768
#define ENC_SPC_MONO  1536

/* the SS0 and LS0 producers differ only in these header/snapshot words */
typedef struct { u32 field14, statetag, meta1c; } EncOpts;

static int enc_codec8_core(const int16_t *pcm, long frames, int channels, int rate,
                           const EncOpts *opt, uint8_t **out, size_t *out_n){
    if (!pcm || !out || !out_n || (channels != 1 && channels != 2)) return 1;
    init_consts();
    int stereo = (channels == 2);
    int spc = stereo ? ENC_SPC_STEREO : ENC_SPC_MONO;
    int npc = 1536;
    int ch  = channels;

    /* the tail is not padded; shipped banks keep whatever residue the length yields */
    long N = frames, full, tailf, tnib;
    full  = (N-1)/spc;
    tailf = N - full*spc;
    tnib  = stereo ? tailf*2 : tailf;

    /* +0x04 is the total nibble count (2*frames stereo, frames mono) */
    long total_nibbles = full*(long)npc + tnib;

    State sl, sr; state_init(&sl); state_init(&sr);
    long fpos = 0;
    int tag = (int)opt->statetag;

    /* past real audio, hold the last sample */
    #define ENC_GETL(i) ((i)<frames? pcm[(i)*ch+0] : (frames>0? pcm[(frames-1)*ch+0]:0))
    #define ENC_GETR(i) ((i)<frames? pcm[(i)*ch+1] : (frames>0? pcm[(frames-1)*ch+1]:0))
    #define ENC_GETM(i) ((i)<frames? pcm[(i)]      : (frames>0? pcm[frames-1]:0))

    u8 nib[1536];
    #define ENC_CHUNK(cf) do{ int _k; for(_k=0;_k<(cf);_k++){ long fi=fpos+_k; \
        if(stereo){ int L=ENC_GETL(fi),R=ENC_GETR(fi); \
            int mid=(L+R)>=0?(L+R+1)/2:(L+R-1)/2; int sid=(L-R)>=0?(L-R+1)/2:(L-R-1)/2; \
            nib[2*_k]=enc_best_code(&sl,mid); nib[2*_k+1]=enc_best_code(&sr,sid); } \
        else { nib[_k]=enc_best_code(&sl,ENC_GETM(fi)); } } fpos+=(cf); }while(0)

    EncBuf bank = {0,0,0};

    u8 hdr[0x30]; memset(hdr,0,sizeof hdr);
    enc_put32(hdr+0x00,8); enc_put32(hdr+0x04,(u32)total_nibbles); enc_put32(hdr+0x08,(u32)(full+1));
    enc_put32(hdr+0x0C,(u32)tnib); enc_put32(hdr+0x10,0x600); enc_put32(hdr+0x14,opt->field14);
    enc_put32(hdr+0x18,(u32)rate); enc_put32(hdr+0x1C,opt->meta1c); enc_put32(hdr+0x20,0);
    enc_put32(hdr+0x24,4); enc_put32(hdr+0x28,1); enc_put32(hdr+0x2C,(u32)ch);
    enc_bput(&bank, hdr, sizeof hdr);

    long fm = full/2, lo = full - 2*fm;
    u8 sb[104], cb[768];
    #define ENC_WRITE_STATE() do{ enc_serialize_state(&sl,tag,sb); \
        if(stereo) enc_serialize_state(&sr,tag,sb+52); enc_bput(&bank,sb,stereo?104:52);}while(0)
    #define ENC_WRITE_CHUNK() do{ ENC_CHUNK(spc); enc_pack_nibbles(nib,npc,cb); \
        enc_bput(&bank,cb,768); enc_bputb(&bank,0);}while(0)

    for (long mb=0; mb<fm; mb++){ ENC_WRITE_STATE(); ENC_WRITE_CHUNK(); ENC_WRITE_CHUNK(); }
    ENC_WRITE_STATE();
    for (long c=0; c<lo; c++){ ENC_WRITE_CHUNK(); }

    /* an odd partial group still owns real nibbles in byte tnib/2 */
    if (tnib > 0){ int tf=(int)tailf; ENC_CHUNK(tf); u8 tb[1536]; memset(tb,0,sizeof tb);
        enc_pack_nibbles(nib,(int)tnib,tb);
        int part = 1 + (int)(tnib/2);
        enc_bput(&bank, tb, part); }

    while (bank.n & 3) enc_bputb(&bank, 0);

    *out = bank.d; *out_n = bank.n;
    return 0;
    #undef ENC_GETL
    #undef ENC_GETR
    #undef ENC_GETM
    #undef ENC_CHUNK
    #undef ENC_WRITE_STATE
    #undef ENC_WRITE_CHUNK
}

/* SS0 (music): +0x14 and the state tag follow the channel count, +0x1C = separate_flag */
int codec8_encode_bank(const int16_t *pcm, long frames, int channels, int rate,
                       uint8_t **out, size_t *out_n){
    EncOpts o; o.field14=(u32)channels; o.statetag=(u32)channels; o.meta1c=1u;
    return enc_codec8_core(pcm, frames, channels, rate, &o, out, out_n);
}

/* LS0 (dialogue): +0x14 and the state tag are the constant 2 even for mono; +0x1C is a
 * decoder-ignored per-file word the caller passes through (not derivable from PCM) */
int codec8_encode_bank_voice(const int16_t *pcm, long frames, int channels, int rate,
                             uint32_t meta1c, uint8_t **out, size_t *out_n){
    EncOpts o; o.field14=2u; o.statetag=2u; o.meta1c=meta1c;
    return enc_codec8_core(pcm, frames, channels, rate, &o, out, out_n);
}
