/* shared by the ops modules */
#ifndef REDARE_OPS_INT_H
#define REDARE_OPS_INT_H
#include <stdarg.h>
#include "ops.h"

#define rd32 dm_rd
#define wr32 dm_wr

int  op_fail(const char *fmt, ...);
void op_clear_error(void);

/* the bank and one of its objects, or a refusal */
int  op_bank(DareProj *p, int b, DmBank **out);
/* the bank / resource without the Chaos Theory / Double Agent refusal, for the ops that take them */
int  op_bank_any(DareProj *p, int b, DmBank **out);
/* 1 (and op_error set) on a project of a game the install does not edit */
int  op_editable(DareProj *p);
int  op_res_edit(DareProj *p, int b, uint32_t uid, DmBank **B, DmRes **r);
/* CT / DA (ops_ct.c, ops.c) */
int  ct_replace_core(DareProj *p, int b, uint32_t res, const char *path, char *msg, int msgcap, int in_step);
int  ct_add_sample_in(DareProj *p, int b, uint32_t pkg, const char *wav, uint32_t *out);
int  ct_add_silence_in(DareProj *p, int b, uint32_t pkg, uint32_t s16, uint32_t *out);
int  ct_add_pool_in(DareProj *p, int b, uint32_t sc1_et, uint32_t pkg, const uint32_t *mem, int n, uint32_t *out);
int  ct_add_play_in(DareProj *p, int b, uint32_t id, uint32_t res, uint32_t *out);
int  ct_add_stop_in(DareProj *p, int b, uint32_t id, uint32_t target, uint32_t *out);
int  ct_import_resource(DareProj *p, int b, DmModel *D, int db, uint32_t dres, uint32_t *out);
int  op_ct_refuse(DareProj *p);      /* 1 (and op_error set) on a Chaos Theory or Double Agent project, for the ops that write SC1's records */
int  op_res(DareProj *p, int b, uint32_t uid, DmBank **B, DmRes **r);
int  op_ev(DareProj *p, int b, uint32_t uid, DmBank **B, DmEvent **e);

int  op_ev_by_id(const DmBank *B, uint32_t id);       /* index, or -1 */
int  op_res_by_id(const DmBank *B, uint32_t id);
void op_res_name(const DmRes *r, char *out, int cap);
void op_set_res_name(DmRes *r, const char *name);
int  op_is_external(const DmRes *r);
uint32_t op_pkg_pitch(const DmBank *B, uint32_t pkg);  /* the package's 16.16 pitch, 0x10000 when ambiguous */

/* every resource a resource reaches through its elements, itself included */
void op_closure(const DmBank *B, int ri, uint8_t *mark);
/* how many events and elements name a resource */
int  op_referrers(const DmBank *B, uint32_t uid, char *who, int cap);

int  op_rebind_fixless(DareProj *p, int b);
/* a donor of the same game as the project, or a refusal (op_error) */
int  op_donor_fit(DareProj *p, const DmModel *donor);
uint32_t op_fix_res_map(const DmModel *src, const DmModel *dst, uint32_t uid);
void op_unhex(const char *hx, uint8_t *out, int n);

/* a 16-bit PCM WAV; caller frees */
int16_t* op_read_wav(const char *path, long *frames, int *ch, int *rate);
uint8_t* read_file_all(const char *path, long *n);
int      ogg_info(const uint8_t *d, long n, int *ch, int *rate, uint32_t *frames, uint32_t *nom);   /* 0: an Ogg Vorbis stream; frames from its last granule */
int  op_write_wav(const char *path, const int16_t *pcm, long frames, int ch, int rate);

/* the next uid-preserving copy of a donor bank's objects into a target bank: what each donor uid
 * became. Used by the imports and by a whole bank's copy. */
typedef struct { uint32_t from, to; } OpMap;
uint32_t op_map_get(const OpMap *m, int n, uint32_t from);

/* the bodies of the public ops, for a composite edit that has its own step open */
int op_add_sample_in(DareProj *p, int b, uint32_t pkg, const char *wav, const char *nickname, uint32_t *out);
int op_add_silence_in(DareProj *p, int b, uint32_t pkg, uint32_t s16, uint32_t *out);
int op_add_pool_in(DareProj *p, int b, uint32_t et, uint32_t pkg, const char *nick, const uint32_t *mem, int n, uint32_t *out);
int op_add_play_in(DareProj *p, int b, uint32_t id, uint32_t res, uint32_t *out);
int op_add_stop_in(DareProj *p, int b, uint32_t id, uint32_t target, uint32_t fade16, uint32_t ftype, uint32_t w14, uint32_t mode, uint32_t *out);
int op_remove_events_in(DareProj *p, int b, const uint32_t *evs, int nin, int with_res, int *out_nev, int *out_nres);
int op_add_theme_cues_in(DareProj *p, int b, uint32_t theme_id, DmModel *donor, int db, uint32_t donor_theme_id);
int op_graft_in(DareProj *p, int b, DmModel *donor, int db, const uint32_t *ids, int n, const uint32_t *from, const uint32_t *to, int nren, int *out_res);

#endif
