/* The container model: one MAPS container as typed objects whose references are uids, written
 * back byte-exact. Two dialects: SC1/PT (PC, or Xbox lifted to the PC
 * record) and Chaos Theory. */
#ifndef REDARE_MODEL_H
#define REDARE_MODEL_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { DM_S1 = 0x58, DM_S2 = 0x80, DM_DESC = 48 };
/* Chaos Theory: a 0x68-byte event, a 0x60-byte resource (held in the 0x80 record, tail zero), a
 * 0x34-byte descriptor whose name runs 0x10..0x34 */
enum { DM_CT_MAGIC = 0x00120012, DM_CT_S1 = 0x68, DM_CT_S2 = 0x60, DM_CT_DESC = 0x34, DM_EVMAX = 0x68 };
/* Double Agent v2 Xbox: CT's composition in a 0x48-byte event and a
 * 0x58-byte resource, the SCDA block header, SC1's §4 table with 0x800-padded regions */
enum { DM_DA2X_MAGIC = 0x00160002, DM_DA2X_S1 = 0x48, DM_DA2X_S2 = 0x58 };
enum { DM_SC1 = 0, DM_SCCT = 1, DM_SCDA2X = 2 };

/* what a ref word names; one that resolves to nothing keeps its raw value */
enum { DM_REF_RAW = 0, DM_REF_RES, DM_REF_EV, DM_REF_FIXEV, DM_REF_FIXRES };   /* FIXRES: CT only */
typedef struct { uint8_t kind; uint32_t uid, raw; } DmRef;

/* a body: n bytes at off in blob `blob` (blob 0 is the base container) */
typedef struct { uint32_t blob, off, n; } DmBody;

typedef struct {
    uint32_t uid;
    uint8_t  rec[DM_EVMAX];         /* DM_S1 bytes (SC1) or DM_CT_S1 (CT) */
    DmRef    a, b;                  /* the words at +0x08 and +0x0C (b: StopGo only) */
} DmEvent;

typedef struct {
    uint32_t uid;
    uint8_t  rec[DM_S2];
    uint8_t  inl;                   /* carries an inline body */
    uint8_t  padn, pad[3];
    DmBody   body;
    uint32_t node;                  /* the §3 node it owns (uid), 0 for none */
    /* CT: the §3 node its +0x54 names (the external file's name), and its §4 sub-block and
     * place among that sub-block's pairs (an inline body's order in the data) */
    uint32_t snode;
    uint32_t sub, ord;
} DmRes;

/* a relocatable word of a §3 node: a resource (v = its uid), or a §3 offset (v = the node it
 * points into, d = how far in) */
enum { DM_W_RES = 1, DM_W_PTR, DM_W_FIXRES };   /* FIXRES: CT, a map bank's element in fix */
typedef struct { uint32_t off; uint8_t kind; uint32_t v, d, raw; } DmWord;

typedef struct {
    uint32_t uid;
    uint32_t et;
    uint32_t stride;                /* element stride (4/8/12/52); 0 for an opaque node */
    uint8_t *bytes; uint32_t n;
    DmWord  *w; int nw, wcap;       /* sorted by off */
} DmNode;

/* what a project keeps that a container cannot: a key and its bytes */
typedef struct { char *key; uint8_t *v; uint32_t n; } DmKV;
typedef struct { DmKV *e; int n, cap; } DmKVs;

typedef struct {
    char     name[40];
    uint32_t type, field4;          /* descriptor +0x00, +0x04 */
    uint8_t  name32[36];            /* descriptor name, raw: +0x10..+0x30 (SC1), +0x10..+0x34 (CT) */
    uint8_t  ct;                    /* 0 SC1/PT, 1 a Chaos Theory bank, 2 a Double Agent v2 Xbox one */
    uint32_t hflag, h18;            /* bank header +0x00, +0x18 */
    /* §4 shape: present (>= 20 bytes), header words, region tags. CT: G sub-blocks, tag[g] each */
    int      s4len;
    uint32_t s4h0, s4h1, s4h4;
    int      G; uint32_t tag[8];
    DmEvent *ev; int nev, evcap;
    DmRes   *rs; int nrs, rscap;
    DmNode  *nd; int nnd, ndcap;
    DmKVs    kv;
    int      dirty;
} DmBank;

typedef struct { uint8_t *d; uint32_t n; int saved; } DmBlob;

typedef struct DmModel {
    uint32_t magic, descOff;
    int      dialect;               /* DM_SC1 / DM_SCCT / DM_SCDA2X */
    uint8_t *pre; uint32_t npre;    /* master bytes 12..descOff */
    int      lm;                    /* a language container: every ref carries bit 30 */
    DmBank  *b; int nb, bcap;
    DmBlob  *blob; int nblob, blobcap;
    DmKVs    kv;                    /* container-level: "file:<name>" -> a blob id, ... */
    uint32_t next_uid;
    uint32_t gen;                   /* bumped by every change, so a view knows to rebuild */
    int      xbox;                  /* the source carried the Xbox record: codec 1 is MS IMA */
    char     err[512];
} DmModel;

/* dm_load takes LM from the file's extension (.LM*); dm_load_mem is told it */
DmModel* dm_load(const char *path);
DmModel* dm_load_mem(uint8_t *data, uint32_t n, int lm, int take);   /* take: the model frees data */
void     dm_free(DmModel *m);
/* the container, assembled; caller frees */
int      dm_write(DmModel *m, uint8_t **out, uint32_t *outn);
int      dm_write_file(DmModel *m, const char *path);

/* a bank's state as bytes (records, nodes, body refs -- not the bodies), and back */
int      dm_bank_save(const DmBank *b, uint8_t **out, uint32_t *outn);
int      dm_bank_restore(DmModel *m, DmBank *b, const uint8_t *in, uint32_t n);
/* every resource body a saved state names: fn gets its three words (blob, off, n), writable in place */
int      dm_state_bodies(uint8_t *st, uint32_t n, void (*fn)(uint8_t *words, void *u), void *u);
void     dm_bank_clear(DmBank *b);

uint32_t dm_blob_add(DmModel *m, const uint8_t *d, uint32_t n);      /* copies */
const uint8_t* dm_kv_get(const DmKVs *k, const char *key, uint32_t *n);
void     dm_kv_set(DmKVs *k, const char *key, const void *v, uint32_t n);  /* v NULL: removes */
void     dm_kv_clear(DmKVs *k);
int      dm_kv_save(const DmKVs *k, uint8_t **out, uint32_t *outn);
int      dm_kv_restore(DmKVs *k, const uint8_t *in, uint32_t n);
const uint8_t* dm_body(const DmModel *m, const DmBody *b);
/* SC1 Xbox (beta) inline Samples carry Xbox IMA under codec 1: the shape test, and the bodies
 * decoded to the PCM their records already describe (bank -1: all). Returns how many. */
int dm_sc1_is_xbox_ima(const DmRes *r);
int dm_sc1_xbox_to_pcm(DmModel *m, int bank, int *failed);

int      dm_fix_bank(const DmModel *m);
/* the game a model's dialect is, for messages: "Chaos Theory", "Double Agent v2 (Xbox)", ... */
const char* dm_game_name(const DmModel *m);
/* a CT / DA bank's record sizes (DmBank.ct: 1 CT, 2 DA) */
uint32_t dm_ev_size(const DmBank *b);
uint32_t dm_res_size(const DmBank *b);
/* a resource's elements, in order: what each plays (a uid) and its value -- a Random's 16.16
 * probability, a Switch's case, a Theme part's duration, a Sequence's step, 0 for a MultiLayer
 * layer. Returns the count (cap 0 to size it). */
int      dm_members(const DmBank *b, const DmRes *r, uint32_t *uid, uint32_t *val, int cap);
int      dm_ev_index(const DmBank *b, uint32_t uid);
int      dm_res_index(const DmBank *b, uint32_t uid);
int      dm_node_index(const DmBank *b, uint32_t uid);

/* changing a bank. A new object gets a fresh uid; pointers into the bank's arrays do not survive
 * the next add. Removing a resource takes the node only it owns. */
DmEvent* dm_new_event(DmModel *m, DmBank *b, int at);          /* at -1: the end */
DmRes*   dm_new_res(DmModel *m, DmBank *b, int at);
DmNode*  dm_new_node(DmModel *m, DmBank *b, int at);
void     dm_del_event(DmBank *b, int i);
void     dm_del_res(DmBank *b, int i);
void     dm_del_node(DmBank *b, int i);
/* an element of a Sequence / Switch / Random / Theme node: inserted at position k (bytes are the
 * element's raw, stride long; word 0 becomes a ref to uid), removed, or its value set */
int      dm_elem_insert(DmBank *b, DmRes *owner, int k, const uint8_t *bytes, uint32_t uid);
int      dm_elem_remove(DmBank *b, DmRes *owner, int k);
int      dm_elem_set_value(DmBank *b, DmRes *owner, int k, uint32_t value);
int      dm_elem_count(const DmBank *b, const DmRes *owner);
int      dm_elem_stride(const DmBank *b, const DmRes *owner);   /* bytes per element (0: holds none) */
/* the element at position k: its target uid (0 when unresolved); *fix: it names the fix bank */
uint32_t dm_elem_target(const DmBank *b, const DmRes *owner, int k, int *fix);
/* CT / DA: insert naming a fix-bank resource (fix=1) as well as one of the bank's own */
int      dm_ct_elem_insert(DmBank *b, DmRes *owner, int k, const uint8_t *bytes, uint32_t uid, int fix);
DmNode*  dm_node_of(DmBank *b, const DmRes *r);

static inline uint32_t dm_rd(const uint8_t *p, size_t o){ return p[o]|(p[o+1]<<8)|(p[o+2]<<16)|((uint32_t)p[o+3]<<24); }
static inline void dm_wr(uint8_t *p, size_t o, uint32_t v){ p[o]=(uint8_t)v; p[o+1]=(uint8_t)(v>>8); p[o+2]=(uint8_t)(v>>16); p[o+3]=(uint8_t)(v>>24); }

#ifdef __cplusplus
}
#endif
#endif
