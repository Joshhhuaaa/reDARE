/* reDARE -- Splinter Cell DARE audio toolkit: codecs, the read-only node view over every dialect's
 * containers, and the checks; editing goes through model.h, proj.h and ops.h. Bank sections: §1 events,
 * §2 resources, §3 composition records, §4 the per-dialect extra block.
 * All entry points return 0 on success unless stated otherwise. */
#ifndef REDARE_DARE_H
#define REDARE_DARE_H
/* the build the binary was made from: shown in the CLI banner so a stale exe is told apart from
 * the sources */
#define DARE_BUILD_TAG "1.0"
#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* MSVC ships underscore-prefixed spellings and lacks strcasecmp */
#ifdef _MSC_VER
  #define strcasecmp  _stricmp
  #define strncasecmp _strnicmp
  #define strdup      _strdup
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum {
    DARE_CODEC_UNKNOWN = 0,
    DARE_CODEC_IMA     = 3,   /* UbiSoft type-3/5/6 IMA family; dare_is_ubi_v gates the body */
    DARE_CODEC_ADPCM8  = 8,   /* codec-8 ADPCM (Music_*.SS0, dialogue .LS0)        */
    DARE_CONTAINER_SS  = 2,   /* STREAM.SS* interleaved container header           */
    DARE_CONTAINER_SM  = 7    /* MAPS.SM / LM map directory                        */
};

typedef struct {
    int      channels;
    int      sample_rate;
    int16_t *pcm;          /* interleaved */
    size_t   nsamp;        /* frames*channels */
} DareBank;

typedef struct {
    DareBank *banks;
    int       count;
    int       codec;       /* DARE_CODEC_* actually used */
} DareResult;

/* log sink (dare.c). Defaults to stdout for info and stderr for errors; a GUI installs a callback
 * instead. */
enum { DARE_LOG_INFO = 0, DARE_LOG_ERR = 1 };
typedef void (*DareLogFn)(int level, const char *msg, void *user);
void dare_log_set(DareLogFn fn, void *user);
void dare_log(int level, const char *fmt, ...);

/* sniff / generic decode (dare.c) */
int  dare_sniff(const uint8_t *d, size_t n);
int  dare_decode_file(const char *path, int rate_override, DareResult *res);
void dare_free(DareResult *res);
void dare_free_banks(DareBank *banks, int count);
int  dare_write_wav(const char *path, const int16_t *pcm, size_t nsamp, int channels, int rate);

/* codec-8 (codec8.c). The encoder is audio-lossless, not byte-exact. */
int  codec8_decode_each(const uint8_t *d, size_t n, DareBank **out_banks, int *out_count);
/* Essentials' variant: the same framing around a plain IMA kernel */
int  codec8_decode_each_ima(const uint8_t *d, size_t n, DareBank **out_banks, int *out_count);
int  codec8_segment_table(const uint8_t *d, size_t n, int maxseg,
                          long *offs, long *sizes, long *frames, int *count);
int  codec8_encode_bank(const int16_t *pcm, long frames, int channels, int rate,
                        uint8_t **out, size_t *out_n);
/* .LS0 voice framing; meta1c = the +0x1C per-file metadata word (0 is a harmless default) */
int  codec8_encode_bank_voice(const int16_t *pcm, long frames, int channels, int rate,
                              uint32_t meta1c, uint8_t **out, size_t *out_n);

/* type-3 IMA: STREAM v2 containers and bare voice banks (stream.c, voice.c) */
int  dare_extract_stream(const char *path, const char *out_dir);
/* a v2 container at `off` (a §2 record's +0x14): layer count (0 = none), one layer (-1 / _at: first
 * with PCM). *io_rate: in = type-3 fallback, out = header rate when a codec-8 layer hits */
int      dare_stream_layers(const uint8_t *d, long n, long off);
int16_t* dare_decode_stream_layer(const uint8_t *d, long n, long off, int layer,
                                  int *ns, int *ch, int *io_rate);
int16_t* dare_decode_stream_at(const uint8_t *d, long n, long off,
                               int *ns, int *ch, int *io_rate);
int  stream_encode_container(const int16_t * const *layer_pcm,
                             const long *layer_frames, const int *layer_ch,
                             int nlayers, uint8_t **out, size_t *out_n);
/* tmpl_hdr (or NULL): 28-byte source header whose decoder-ignored bytes are copied for a byte-exact round-trip */
int  stream_encode_voice_bank(const int16_t *pcm, long frames, int channels,
                              const uint8_t *tmpl_hdr, uint8_t **out, size_t *out_n);
int16_t* dare_decode_ubi_v(const uint8_t *b, long len, int *ns, int *ch);
/* Xbox MAPS inline audio: MS IMA ADPCM, 36 B/channel blocks (codec3.c) */
int16_t* dare_decode_xbox_ima(const uint8_t *b, size_t n, int channels, size_t nframes_max, int *ns);
/* its encoder: ceil(frames / 64) blocks of 36 x channels bytes (codec3.c) */
int      dare_encode_xbox_ima(const int16_t *pcm, long frames, int channels, uint8_t **out, size_t *out_n);
/* a type-5 (little-endian) or type-3 (big-endian) bank: 28-byte header, ten raw frames, nibbles;
 * tmpl_hdr (or NULL) supplies the header bytes the decoder ignores (stream.c) */
int      dare_encode_ubi_v(const int16_t *pcm, long frames, int channels, int type,
                           const uint8_t *tmpl_hdr, uint8_t **out, size_t *out_n);
int      dare_is_ubi_v(const uint8_t *p, long len);
/* a type-5 Sample whose intro and body are two streams (intro_bytes > 0): both, one after the other */
int16_t* dare_decode_ubi_v_slots(const uint8_t *b, long len, long intro_bytes, long intro_frames, int *ns, int *ch);
/* DA v2 Xbox music (mus_*.SS2): layered tracks on 0x800 boundaries, beside the level's stingers.
 * is/decode take a pointer at a track's start; decode gives one stereo bank per layer (rate 0 = 28000) */
typedef struct { long off; int layers; uint32_t size, blocks; } DareMusTrack;
int      dare_is_da_mus(const uint8_t *b, long len);
int      dare_da_mus_scan(const uint8_t *b, long len, DareMusTrack *out, int max);
int      dare_decode_da_mus(const uint8_t *b, long len, int rate, DareBank **out, int *count);
uint8_t* dare_da_mus_layer(const uint8_t *b, long len, int layer, long *out_n);   /* one layer's type-5 bytes */
/* a MultiTrack's track among dir's mus_*.SS2 by its layer count and data size: 0 found (headers are
 * read once per folder and cached) */
int      dare_da_mus_find(const char *dir, int layers, uint32_t size, char *name, size_t cap, long *off);
int      dare_decode_ubi_v_each(const uint8_t *b, long len, DareBank **out_banks, int *out_count);

/* SCDA Xbox 360 MAPS.SM4/LM4 extract to <out_dir>\<Map>\ + manifest.tsv (scda.c).
 * Returns 1 on success, 0 on failure (inverted vs the other entry points). */
int dare_extract_map_scda(const char *maps_path, const char *out_dir);
/* wrap raw XMA2 packets as RIFF/XMA2WAVEFORMATEX; tree.c writes .xma leaves through it too.
 * Returns 1 on success, 0 on failure (inverted vs the other writers). */
int dare_write_xma(const char *path, const unsigned char *d, uint32_t n,
                   int ch, int rate, uint32_t frames);
/* wrap raw ATRAC3 blocks as RIFF/WAVEFORMATEX 0x0270 (dare.c) */
int dare_write_at3(const char *path, const unsigned char *d, uint32_t n,
                   int ch, int rate, uint32_t frames);
/* Sony PS-ADPCM, 16-byte blocks of 28 samples, stereo interleaved a block at a time
 * (vag.c). Caller frees. */
int16_t* dare_decode_ps_adpcm(const uint8_t *b, size_t n, int channels, int *ns);

/* node view over a container (tree.c): read-only, lazy, node 0 the archive. archive -> bank -> package
 * -> node -> leaf; a DN_NODE is a §3 record over what it plays, and a package holds what nothing reaches. */
/* DN_PROJECT is the root of a project's view (view.c), never of a DareTree */
/* DN_EVENT: one §1 event under its package -- every kind (Play, Stop, StopGo, volume ...), named
 * from the uax; a Play's one child is the resource it plays */
typedef enum { DN_FOLDER, DN_ARCHIVE, DN_BANK, DN_GROUP, DN_NODE, DN_LEAF, DN_PROJECT, DN_EVENT } DareNodeKind;
/* an event's type: the §1 +0x04 word on SC1 */
enum { DARE_EV_PLAY = 1, DARE_EV_STOP = 2, DARE_EV_STOPALL = 3, DARE_EV_STOPGO = 4, DARE_EV_VOLUME = 10 };
/* what a leaf decodes to, resolved through the dialect's own codec numbering -- SC1's codec 4 and
 * SCCT's codec 3 are both DK_UBI_V. DareNode.codec keeps the dialect's raw id. */
typedef enum { DK_NONE, DK_PCM, DK_UBI_V, DK_ADPCM8, DK_XBOX_IMA, DK_VORBIS,
               DK_XMA1, DK_XMA2, DK_ATRAC3, DK_PSADPCM, DK_DSP, DK_CWAV,
               DK_STREAM } DareCodecKind;   /* a v2 multitrack container -- STREAM.SS0 on PC, a
                                             * per-level <level>Amb.SS1 on PS2: layered, first
                                             * layer previewed */
/* the §3 record kinds; NK_NONE on a DN_NODE is an eType the profile has no name for. A SILENCE is a
 * timed gap in a SEQUENCE or a RANDOM's "play nothing"; a STREAMREF is a leaf. */
typedef enum { NK_NONE, NK_RANDOM, NK_SWITCH, NK_THEME, NK_SEQUENCE,
               NK_STREAMREF, NK_ROUTER, NK_SILENCE } DareS3Kind;
typedef struct DareTree DareTree;
typedef struct {
    DareNodeKind kind;
    /* bank name; package: the .uax stem, or "package 0x0005" with no uax; node and leaf: the event
     * that fires it ("-" if none), inherited through nodes so every take of a RANDOM is named */
    const char  *name;
    /* leaf only: the record's own §2 name ("GENWHI_3.wav") or the external container's stem; "-" where
     * the dialect names neither. Extract files are named by it, numbered where a bank repeats one. */
    const char  *file;
    uint32_t     id, etype, codec, ch, rate, frames, size, pkg;
    DareCodecKind codec_kind;       /* leaf only: `codec` resolved through the dialect */
    DareS3Kind   s3kind;            /* node only */
    uint32_t     silence;           /* NK_SILENCE node only: its length, 16.16 seconds */
    uint32_t     rec, off;          /* leaf and node: its §2 record index; leaf: data offset */
    /* leaf only: the record's two data slots as one clip -- `frames` is their total, the body
     * loops, and loop_frames 0 is a one-shot */
    uint32_t     loop_start, loop_frames;
    uint32_t     events, resources; /* bank only: its raw §1 and §2 counts */
    int          inlined;
    /* event only: its type (DARE_EV_*) in etype, its §1 index in rec; a Stop's / StopGo's target
     * events by name ("fix bank event N" across banks), NULL where it has none */
    const char  *ev_stop, *ev_go;
    int          ev_xstop, ev_xgo;  /* event only: that target lives in the fix bank, not this one */
    /* event only: what a cross-bank Stop's ref literally names when ev_stop shows its namesake Play_X
     * instead (retail map banks all store fix §1[0]) */
    const char  *ev_stop_ref;
    int          unreached;  /* leaf and node: no event reaches it -- its name is made up from what it
                              * plays */
    const char  *source;    /* leaf only: "maps", the external container file name, or "-" */
    /* DK_STREAM leaf only: the §3 descriptor's rows (one per track; 3 on SC1, 0 when the
     * descriptor is missing) and each row's signed 16.16 dB volume word */
    int          layers;
    int32_t      layer_vol[4];   /* 3 rows on SC1, 4 on a DA MultiTrack */
} DareNode;
/* a container, or a folder of them (subfolders and map containers, opened only when expanded); a
 * folder with no uax_dir uses itself */
DareTree* dare_tree_open (const char *folder_or_file, const char *uax_dir);
int       dare_tree_children(DareTree *t, int node, int *out, int cap);
int       dare_tree_parent(const DareTree *t, int node);   /* -1 at the root */
/* parallel to dare_tree_children: each child's element value (Random 16.16 probability, Switch case,
 * Sequence step, Theme part duration, MultiLayer 0), or 0xFFFFFFFF outside a resource */
int       dare_tree_child_values(DareTree *t, int node, uint32_t *out, int cap);
int       dare_tree_get  (DareTree *t, int node, DareNode *out);
/* every leaf under a node once, in record order: what a write walks. A folder yields none (it would
 * parse every container). Returns the count; out may be NULL. */
int       dare_tree_leaves(DareTree *t, int node, int *out, int cap);
/* "<title> (<platform>)", e.g. "Splinter Cell: Chaos Theory (PC)". Word 0 gives the engine build,
 * the bank names the title; never NULL. */
const char* dare_tree_game(const DareTree *t);
/* leaf only; caller frees *pcm. DK_VORBIS has no decoder here and fails -- the core carries no
 * Ogg decoder by design; reach the bytes with dare_tree_bytes and decode them in the caller. */
int       dare_tree_decode(DareTree *t, int node, int16_t **pcm, int *nsamp, int *ch, int *rate);
/* a DK_STREAM leaf's layer count (0 otherwise) and one layer decoded on its own; layer -1 is
 * dare_tree_decode's rule (the first that decodes) */
int       dare_tree_stream_layers(DareTree *t, int node);
int       dare_tree_decode_layer(DareTree *t, int node, int layer, int16_t **pcm, int *nsamp, int *ch, int *rate);
/* leaf only: the resolved, placement-checked body. Points into the tree's own memory and is
 * invalidated by the next call that reaches a different external container -- use it now. */
int       dare_tree_bytes(DareTree *t, int node, const uint8_t **out, long *out_n);
/* recurses in record order; a non-leaf also writes out_dir\manifest.tsv over all it reached.
 * A folder is N archive extracts into out_dir\<container>\, each keeping its own manifest. */
int       dare_tree_write(DareTree *t, int node, const char *out_dir);
void      dare_tree_close(DareTree *t);

/* the §3 composition layer (tree.c): a separate read-only view of a bank, on no extract path. eType
 * numbering differs per DARE build, so dare_s3_read returns 1 on a dialect whose profile has no table */
typedef struct {
    uint32_t   rec, id, etype, off;  /* its §2 record index, Id, raw eType, and §3 offset */
    DareS3Kind kind;
    const char *name;                /* the event that references it, or "-" */
    int        member0, members;     /* a run in DareS3.mem; 0 for an opaque kind */
} DareS3Node;
typedef struct {
    uint32_t target;                 /* the §2 record index this member plays */
    uint32_t value;                  /* weight (RANDOM, 16.16) / case (SWITCH) / duration
                                      * (THEME, 16.16 s) / step (SEQUENCE, informational) / 0 (ROUTER) */
    uint32_t flags;                  /* member word 0's top two bits */
} DareS3Member;
typedef struct { DareS3Node *node; int nnode; DareS3Member *mem; int nmem; } DareS3;
/* `bank` is a DN_BANK node. 0 on success; the caller frees with dare_s3_free. */
int  dare_s3_read(DareTree *t, int bank, DareS3 *out);
void dare_s3_free(DareS3 *s);

/* the `extract` verb: dare_tree_write over the whole archive (extract.c) */
int dare_extract(const char *maps_path, const char *out_dir, const char *uax_dir);

/* the containers themselves (maps.c): verify reads one into the model and writes it back, which
 * must come out byte for byte; check judges the raw bytes the game will load */
int dare_maps_verify  (const char *maps_path, const char *uax_dir);
int dare_maps_check   (const char *maps_path, const char *uax_dir);
/* check_ct.c: the same V-codes on a Chaos Theory container already in memory; 0 clean, 2 failures */
int dare_maps_check_ct(const uint8_t *d, long n, const char *path, const char *uax_dir, long *out_warnings);
long dare_maps_check_warnings(void);   /* [warn] lines of the last dare_maps_check (V11: unreached records, collapsed pools) */

/* whether `map` can name a bank: 1..31 characters (the descriptor's name span) of letters, digits,
 * '_' and '-', since files are named after it too. err (nullable) gets why not (ops.c) */
int dare_mint_name_ok(const char *map, char *err, int errcap);

/* UAX event-name index (maps.c): EVENT Id -> "<package>.<EventName>". Resource Ids collide with event
 * Ids, so resolve a resource through its referencing event. */
typedef struct DareUax DareUax;
/* uax_dir: a folder of .uax (SC1, PT), a folder holding .umd archives, or a .umd itself (Chaos
 * Theory keeps its .uax in System\dynamic-pc.umd); the .uax inside an archive are read in place */
DareUax*    dare_uax_open(const char *uax_dir);
const char* dare_uax_name(const DareUax *x, uint32_t event_id);
/* the .uax stem whose events carry package Id>>16, or NULL; hint (a bank name, or NULL) picks
 * between stems that share a package, which only the custom-map band does */
const char* dare_uax_package(const DareUax *x, uint32_t pkg, const char *hint);
int         dare_uax_count(const DareUax *x);                              /* every export it read */
const char* dare_uax_at(const DareUax *x, int i, uint32_t *id);            /* name + id, or NULL */
void        dare_uax_close(DareUax *x);

/* Chaos Theory's .umd archive (umd.c): Unreal's mod-installer format, files stored
 * whole. Opening reads only the directory; dare_umd_read fetches one file (caller frees). */
typedef struct DareUmd DareUmd;
DareUmd*    dare_umd_open(const char *path);
int         dare_umd_count(const DareUmd *u);
const char* dare_umd_name(const DareUmd *u, int i, uint32_t *size);   /* "Data\Sounds\X.uax" */
uint8_t*    dare_umd_read(DareUmd *u, int i, long *n);
void        dare_umd_close(DareUmd *u);
/* where changed packages of that archive are written, loose: <archive stem>_uax beside it; the
 * name index reads them after the archive */
void        dare_umd_overlay_dir(const char *umd, char *out, size_t cap);
const char* dare_umd_error(void);

/* .uax packages (uax.c): every export is a `Sound` ([props][u32 DARE id][u32 hasLipsync][FString
 * lipsync]); new exports clone an existing entry. The first save sets the replaced file aside as <name>.bak. */
typedef struct DareUaxPkg DareUaxPkg;
DareUaxPkg* dare_uaxpkg_open(const char *path);
/* 1 when writing it back unchanged reproduces the file byte for byte -- the condition for saving it */
int      dare_uaxpkg_exact(const DareUaxPkg *u);
void     dare_uaxpkg_close(DareUaxPkg *u);
int      dare_uaxpkg_count(const DareUaxPkg *u);
/* export i (0-based): its name, the DARE id its payload names (0 when it names none) and its class */
int      dare_uaxpkg_get(const DareUaxPkg *u, int i, char *name, int ncap, uint32_t *id, char *cls, int ccap);
int      dare_uaxpkg_find(const DareUaxPkg *u, const char *name);   /* export index, or -1 */
uint32_t dare_uaxpkg_next_free(const DareUaxPkg *u);                /* one past the highest id it names, 0 = refused (or it names none) */
int      dare_uaxpkg_add_sound(DareUaxPkg *u, const char *name, uint32_t id, const char *template_name);
int      dare_uaxpkg_set_id(DareUaxPkg *u, const char *name, uint32_t id);              /* an existing export's id */
int      dare_uaxpkg_remove(DareUaxPkg *u, const char *name);                          /* an export no other object belongs to */
int      dare_uaxpkg_set_lipsync(DareUaxPkg *u, const char *name, const char *path);   /* "\<Package>\<line>.bin" */
/* an export's lipsync path ("" with none): 1 bound, 0 not, -1 not an SC1 Sound export */
int      dare_uaxpkg_get_lipsync(const DareUaxPkg *u, const char *name, char *path, int cap);
/* the package emptied down to one plain Sound export `first` at `id` and renamed pkgname; SC1 / PT only */
int      dare_uaxpkg_reset(DareUaxPkg *u, const char *pkgname, const char *first, uint32_t id);
int      dare_uaxpkg_save(DareUaxPkg *u, const char *path, char *bak, int bakcap);
const char* dare_uaxpkg_error(void);

/* the level code the engine keys Special.Play_Switch_{FisherMove,NpcMaleMove,BulletHit}<code> by: the
 * bank name's first five characters, verbatim (ops.c) */
int dare_level_code(const char *bank_name, char *out, size_t cap);

/* the map packages in maps_dir (the stems of its *.scl), sorted, without UnrealEd's temporary saves
 * Auto0..Auto9 and Autoplay. maps.c */
int dare_map_list(const char *maps_dir, char (*out)[64], int cap);
/* the files in dir ending in ext (".LS0"), sorted. maps.c */
int dare_dir_files(const char *dir, const char *ext, char (*out)[64], int cap);

#ifdef __cplusplus
}
#endif
#endif /* REDARE_DARE_H */
