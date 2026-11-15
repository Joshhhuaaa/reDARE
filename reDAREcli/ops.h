/* Each edit changes the project's model as one undo step, or refuses and changes nothing (op_error says why).
 * Banks are addressed by index, events and resources by uid; a donor is any container the model reads. */
#ifndef REDARE_OPS_H
#define REDARE_OPS_H
#include "dare.h"
#include "proj.h"
#ifdef __cplusplus
extern "C" {
#endif

const char* op_error(void);
/* the dialects (1 << DM_*) whose projects take edits; every op refuses the others. Default: all */
void op_set_edit_dialects(int mask);

int op_set_volume(DareProj *p, int b, uint32_t res, int32_t vol16);               /* +0x18, Sample / Silence */
int op_set_playback_mode(DareProj *p, int b, uint32_t res, uint32_t mode);        /* +0x2C: 0 normal, 1 loop (every retail Sample) */
int op_set_silence(DareProj *p, int b, uint32_t res, uint32_t seconds16);         /* a Silence's length */
int op_set_loop(DareProj *p, int b, uint32_t res, uint32_t intro, uint32_t body); /* the two slots' frame counts */
/* Chaos Theory / Double Agent: a Sample's audio from a 16-bit WAV (an Ogg Sample: a .ogg), in its own codec;
 * msg (or NULL) says what was written. An external Sample's data reaches its file at export */
int op_ct_replace_sample(DareProj *p, int b, uint32_t res, const char *path, char *msg, int msgcap);
/* a Chaos Theory Ogg Sample's audio as an intro .ogg and a looping body .ogg (body NULL: one-shot) */
int op_ct_set_loop_ogg(DareProj *p, int b, uint32_t res, const char *intro_ogg, const char *body_ogg);
/* a new event name exported into the package's loose .uax (written in place, .bak kept) and the names
 * reloaded. Not an undo step: the package is a file of its own. *written: the .uax written. */
int op_ct_mint_event(DareProj *p, uint32_t pkg, const char *bank_hint, const char *name, uint32_t *out_id, char *written, int cap);
/* which shipped record the last CT / DA new record took its unnamed words from */
const char* op_ct_template_note(void);
/* an external Sample's audio (or every external Sample a node reaches) moved into another file the
 * bank names: the record names that file and the export appends the audio to a copy of it */
int op_ct_move_audio(DareProj *p, int b, uint32_t res, const char *file, int *out_n);
int op_ct_bank_files(DareProj *p, int b, char (*names)[64], int cap);
/* a Chaos Theory ambient area from WAVs: Amb_<map>_<area>.SS0, up to four looping Ambiance Sounds and up to 64 Random
 * FX Sounds under one Random, named in SCX_Amb_<map>.uax (made on first use); the bank's records are one step */
int op_ct_add_area(DareProj *p, int b, const char *area, const char *const *bed, int nbed, const char *const *one, int none, char *msg, int cap);
/* a Chaos Theory map's EMusic Themes: segments (.ogg, or .wav through System\oggenc.exe) per state 0 Explo .. 3 Fight,
 * an optional ending for 1..3; Mus_<map>.SS0, named in SCX_Mus_<map>.uax (made on first use); one step */
int op_ct_add_music(DareProj *p, int b, const char *const *const seg[4], const int nseg[4], const char *const end[4], char *msg, int cap);
/* Chaos Theory dialogue lines: each file (.ogg, or .wav through oggenc at rate / kbps, mono) a Sample in int\SCX_Voice_<map>.LS0
 * at level (16.16 dB), named in SCX_Voice_<map>.uax, lipsync bound where its .bin exists; one step */
int op_ct_add_voice(DareProj *p, int b, const char *const *files, int n, int rate, int kbps, int32_t level, char *msg, int cap);
/* a MultiTrack's per-layer volume, set on every segment of the Theme that lists it; *out_n segments */
int op_set_stream_vol(DareProj *p, int b, uint32_t res, int layer, int32_t vol16, int *out_n);
/* an event's DSP words (+0x0C..+0x18); off is the word's offset */
int op_set_event_word(DareProj *p, int b, uint32_t ev, int off, uint32_t value);

/* Chaos Theory: any word of an event or resource record, one undo step, except those the writer owns or
 * that carry the record's shape; op_ct_word_locked says why (NULL: free to set) */
const char* op_ct_word_locked(const DmBank *B, int is_event, const uint8_t *rec, int off);
const char* op_ct_word_name(const DmBank *B, int is_event, const uint8_t *rec, int off);   /* "" when unnamed */
int op_ct_set_word(DareProj *p, int b, int is_event, uint32_t uid, int off, uint32_t value);

int op_elem_set_value(DareProj *p, int b, uint32_t res, int k, uint32_t value);
int op_elem_move(DareProj *p, int b, uint32_t res, int k, int to);
int op_elem_remove(DareProj *p, int b, uint32_t res, int k);
int op_elem_add(DareProj *p, int b, uint32_t res, uint32_t member, uint32_t value);
int op_rebalance(DareProj *p, int b, uint32_t res);                               /* a Random to 1.0 */

uint32_t op_mint_res_id(DareProj *p, int b, uint32_t pkg);
int op_add_sample(DareProj *p, int b, uint32_t pkg, const char *wav, const char *nickname, uint32_t *out);
/* an inline PCM Sample's audio replaced from a 16-bit mono WAV; id, name, level and loop kept. SC1 / PT */
int op_replace_sample_wav(DareProj *p, int b, uint32_t res, const char *wav);
int op_add_silence(DareProj *p, int b, uint32_t pkg, uint32_t seconds16, uint32_t *out);
int op_add_pool(DareProj *p, int b, uint32_t etype, uint32_t pkg, const char *nickname, const uint32_t *members, int n, uint32_t *out);
/* a pool's sound: a resource, or (res 0, a Random only) a new 1 s Silence, retail's "play nothing". value: a
 * Random's weight before scaling, a Switch's case; a Sequence's steps are their order (a repeat is listed again) */
typedef struct { uint32_t res; uint32_t value; } DarePoolItem;
/* a Random (et 10), Switch (8) or Sequence (4), pool or a new one named name, set to exactly these sounds (weights
 * scaled to 1.0), played by play, else a new Play new_play (NULL: none); a kept sound keeps its words. One step. SC1 / PT */
int op_pool_set(DareProj *p, int b, uint32_t et, uint32_t pkg, uint32_t pool, uint32_t play, const char *new_play,
                const char *name, const DarePoolItem *it, int n, uint32_t *out);
int op_add_play(DareProj *p, int b, uint32_t id, uint32_t res, uint32_t *out);
int op_add_stop(DareProj *p, int b, uint32_t id, uint32_t target_ev, uint32_t fade16, uint32_t fade_type, uint32_t w14, uint32_t mode, uint32_t *out);
int op_add_cue(DareProj *p, int b, uint32_t id, int32_t target16, uint32_t fade16, uint32_t curve, uint32_t track, uint32_t *out);
void op_cue_defaults(const char *prefix, int track, long *target16, long *fade16, long *curve);
/* every Init_ / VolIn_ / VolOut_<theme>Track<N> export of the theme export theme_id the bank lacks;
 * values from a donor's own cues when given. Returns the count added, -1 refused. */
int op_add_theme_cues(DareProj *p, int b, uint32_t theme_id, DmModel *donor, int donor_bank, uint32_t donor_theme_id);
int op_set_event_resource(DareProj *p, int b, uint32_t ev, uint32_t res);
/* the UAX exports of a package the bank has no event for (names "Package.Event") */
int op_events_unused(DareProj *p, int b, uint32_t pkg, uint32_t *ids, char (*names)[128], int cap);
/* the first id from `id` on, in its band, that no bank and no UAX name of the project uses; 0 when the
 * band runs out */
uint32_t op_free_event_id(DareProj *p, uint32_t id);
/* the id a new name in this package takes: the next free one in its band, or the first of a band of
 * its own when the package names none yet; 0 when there is none */
uint32_t op_next_name_id(DareProj *p, const DareUaxPkg *u);
/* names UnrealEd made with id 0 and nothing has given an id yet ("Package.Name"); the count */
int op_unbound_names(DareProj *p, char (*names)[128], int cap);
/* one of those given the next id of its package (written in place, .bak kept), names reloaded */
int op_bind_name(DareProj *p, const char *full, uint32_t *out_id);
/* a new <name>.uax in the UAX folder, made from a package there, holding `first` in a band of its own;
 * SC1 / PT. *out_id: the first export's id */
int op_new_package(DareProj *p, const char *pkgname, const char *first, uint32_t *out_id);
/* pkg's Sound names no event fires (an id-0 stub is left): the count, listed into names; do_it deletes them from its
 * .uax (.bak kept) and re-reads. -1 refused. Only for a package whose events this project alone holds. */
int op_unused_names(DareProj *p, int b, uint32_t pkg, char (*names)[128], int cap, int do_it);
int op_declare_package(DareProj *p, int b, uint32_t pkg, int declare);
/* WAVs as sounds of pkgname (made from the first when absent): each names[i] (NULL or "": Play_<file name>) gets its Sample
 * and Play, one step; a name already playing in the bank is skipped. stops: also a Stop_X fading over stop_fade16. SC1 / PT */
int op_import_sounds(DareProj *p, int b, const char *pkgname, const char *const *wavs, const char *const *names, int n,
                     int stops, uint32_t stop_fade16, int *out_added, int *out_skipped);

int op_delete_resource(DareProj *p, int b, uint32_t res);
/* events (and the Stops aimed at them); with_res, the resources only they reach */
int op_remove_events(DareProj *p, int b, const uint32_t *evs, int n, int with_res, int *out_nev, int *out_nres);
int op_remove_events_by_id(DareProj *p, int b, const uint32_t *ids, int n, int with_res, int *out_nev, int *out_nres);
int op_remove_package(DareProj *p, int b, uint32_t pkg, int *out_nev, int *out_nres, int *out_kept);
/* the event ids this bank shares with a donor bank (read-only) */
int op_shared_events(DareProj *p, int b, const DmModel *donor, int donor_bank, uint32_t *ids, int cap);

int op_rename_bank(DareProj *p, int b, const char *name);
int op_add_bank_from(DareProj *p, const char *container, const char *bank);   /* placed before fix */
int op_new_bank(DareProj *p, const char *name);                               /* empty, before fix (CT: last) */
/* a new container: fix (the master's, or empty) and one empty bank, written to out_path and checked */
int op_mint(const char *name, int lm0, int ct, const char *fix_master, const char *out_path);
int op_mint_map(const char *name, int lm0, int fix, int ct, const char *dir, char *out, int cap);   /* ct -1: from ..\MAPS.SM0; out: the container written */
DareProj* op_new_project(const char *container, const char *uax_dir, const char *path, const char *keep, char *err, int errcap);
int op_remove_bank(DareProj *p, int b);
int op_replace_bank(DareProj *p, int b, DmModel *donor, int donor_bank);      /* under this bank's name */

DmModel* op_donor(const char *path);          /* loaded once and kept; NULL with op_error() */
int      op_donor_bank(const DmModel *d, const char *name);
typedef struct { uint32_t id, target; int count; char package[64], event[96], kind[16]; } DareAuditItem2;
int op_audit(DareProj *p, int b, const DmModel *donor, int donor_bank, DareAuditItem2 *out, int cap, int *out_total);
/* events of a donor bank imported with everything they reach; from[i] -> to[i] binds a donor
 * event to an id of this map. *out_res: resources copied. */
int op_graft(DareProj *p, int b, DmModel *donor, int donor_bank, const uint32_t *ids, int n,
             const uint32_t *from, const uint32_t *to, int nren, int *out_res);
int op_graft_basket(DareProj *p, int b, DmModel *donor, const int *banks, const uint32_t *ids, int n,
                    uint32_t bind_to, int cues, int *out_res, int *out_cues);   /* one step across donor banks */
int op_import_resource(DareProj *p, int b, DmModel *donor, int donor_bank, uint32_t donor_res, uint32_t pkg, uint32_t *out);
int op_swap_resource(DareProj *p, int b, uint32_t old_res, uint32_t new_res, int *out_removed);
int op_import_package(DareProj *p, int b, DmModel *donor, int donor_bank, uint32_t pkg, int *out_n);
int op_replace_event(DareProj *p, int b, uint32_t ev, DmModel *donor, int donor_bank, uint32_t donor_id, int *out_removed);
typedef struct { int events_removed, resources_removed, events_grafted; } DarePackageReplace2;
int op_replace_package(DareProj *p, int b, DmModel *donor, int donor_bank, uint32_t pkg, DarePackageReplace2 *out);
typedef struct { int inline_total, matched, unmatched, skipped_codec, adopted, relevelled, reflagged, loop_differs, flags_differ; } DareInlineReplace2;
/* every inline Sample whose name a donor Sample shares takes the donor's audio, codec, level
 * and loop point; one Sample from a chosen donor Sample */
int op_replace_inline(DareProj *p, int b, DmModel *donor, DareInlineReplace2 *out);
int op_replace_sample(DareProj *p, int b, uint32_t res, DmModel *donor, int donor_bank, uint32_t donor_res, DareInlineReplace2 *out);

typedef struct { uint32_t from, to; int resource; } DareRetag2;
/* one owner's relabel ("voice", "surface"): the previous one of that owner is undone first */
int op_retag(DareProj *p, int b, const char *owner, const DareRetag2 *rt, int n);
int op_retag_count(DareProj *p, int b, const char *owner);
int op_retag_voice_from_lipsync(DareProj *p, int b, const char *lipsync_dir, uint32_t package, int *out_total, int *out_changed);
/* a package's voice lines bound to their lipsync .bin, by name (ops_voice.c op_lipsync_scan). stale: still names
 * a .bin that is gone; bak: where the replaced package was kept, when it was saved */
typedef struct { int lines, bound, kept, none, stale; char bak[1100]; } DareLipScan;
int op_lipsync_scan(const char *uax_path, const char *lipsync_dir, DareLipScan *out);

/* Build All for level_dir (Sounds\<Map>): both projects saved, written over the containers the game loads and checked,
 * lipsync bound, <Map>_sound.json looked up, files to ship listed. open: a project already open. 1 when anything failed. */
typedef struct { char text[32768]; int failed, warnings, missing; } DareBuildReport;   /* missing: map references no bank holds */
int op_build_level(const char *level_dir, const char *sounds_dir, DareProj *open, DareBuildReport *r);
/* <level>\<lang>\MAPS.LM0 and its .LS0 copied from <level>\English\: a language's dialogue, to re-record.
 * lang is the game's folder name (French, German, Italien, Spanish); an existing one is never overwritten */
int op_make_language(const char *level_dir, const char *lang);
/* Sync from Map: every event the level needs and its banks lack, copied from the retail bank that holds it, under its
 * own id, into the container retail keeps it in. Only adds; both projects are saved. */
int op_sync_level(const char *level_dir, const char *sounds_dir, DareProj *open, DareBuildReport *r);
int op_retag_surface(DareProj *p, int b, int *out_n);

typedef struct { char code[8], donor_code[8]; uint32_t from[3], to[3]; int nfam, missing_target, missing_donor; } DareSurfaceSet2;
int op_surface_set(DareProj *p, int b, DmModel *donor, int donor_bank, DareSurfaceSet2 *out);
int op_surface_sounds(DareProj *p, int b, int family, int tier, int surface, const char *const *wavs, int nwav, int32_t *out_vol16);
int op_surface_alias(DareProj *p, int b, int family, int tier, int surface, int from_surface);
int op_surface_remove(DareProj *p, int b, int family, int tier, int surface, int *out_dropped);
int op_surfaces(DareProj *p, int b, int family, int tier, int *cases, int *nrec, int cap);
/* every surface at every tier as Plays 0x03B0 / 0x03B1 / 0x03B2 (EnhancedSC's Special.Play_Switch_*_Custom) and the fence
 * ricochet (0x08), from the maps in sounds_dir (NULL: the project's names folder); only what the map lacks is added */
int op_surface_universal(DareProj *p, int b, const char *sounds_dir, int *out_res);

/* a new dialogue line in `ls0` (created when absent) and its Play event */
int op_add_voice_line(DareProj *p, int b, uint32_t id, const char *ls0, const char *wav, long freq, long vol16, uint32_t *out_res);
/* WAVs as lines of voice package pkgname (made with the first when absent): names[i] (NULL or "": Play_<file
 * name>), each line in ls0 at vol16, one undo step; lipsync bound where its .bin exists. SC1 / PT */
int op_import_voice(DareProj *p, int b, const char *pkgname, const char *const *wavs, const char *const *names, int n,
                    const char *ls0, long vol16, int *out_added, int *out_skipped);
/* an existing streamed line's audio replaced; the .LS0 is laid out again */
int op_set_voice_wav(DareProj *p, int b, uint32_t res, const char *wav, long freq);
int op_voice_lines(DareProj *p, int b, uint32_t *res, uint32_t *ids, char (*stream)[64], uint32_t *frames, int cap);
/* a Theme from WAVs: nseg segments of three layer WAVs into `streamfile`, fired by trigger_id,
 * stopped by stop_id (0 for none); playlist: parts in play order (NULL: each segment once) */
int op_add_theme(DareProj *p, int b, const char *name, const char *streamfile, uint32_t trigger_id, uint32_t stop_id, long stopfade16,
                 const char (*segs)[3][1024], int nseg, const int *playlist, int np);
int op_themes(DareProj *p, int b, char (*names)[64], uint32_t *ids, int *nsegs, int cap);
int op_remove_theme(DareProj *p, int b, const char *name);
/* a theme's volume cue: its name's prefix (Init, VolIn, VolOut2 ...), the track it fades, the target
 * (16.16 dB), the fade (16.16 s) and its curve */
typedef struct { char prefix[16]; int track; int32_t target16; uint32_t fade16; uint32_t curve; } DareThemeCue;
/* the retail set, Init / VolIn / VolOut on tracks 0-2 at op_cue_defaults' values: 9 into out */
int op_theme_cue_set(DareThemeCue *out);
/* a theme op's slow part, for a worker thread; touches no project. Kept until op_theme_prepared_clear. Progress: [0] tracks
 * done (3 per MultiTrack), [1] the current one in 1/1000; op_theme_cancel makes it fail with "cancelled". */
int  op_theme_prepare(const char (*mts)[3][1024], int nmt);
void op_theme_prepared_clear(void);
extern volatile long op_theme_progress[2];
extern volatile int  op_theme_cancel;
/* a theme of the map's own: its names minted into pkgname.uax (made when absent), then op_add_theme over nmt MultiTracks of
 * three WAVs (track 1 or 2 "": silence) at lv16 (NULL: the template's), parts (np 0: each once), cues; one step. SC1 / PT */
int op_import_theme(DareProj *p, int b, const char *pkgname, const char *name, const char *streamfile,
                    const char (*mts)[3][1024], const int32_t (*lv16)[3], int nmt, const int *parts, int np,
                    int stop, long stopfade16, const DareThemeCue *cues, int ncue, uint32_t *out_play);
/* the theme play_id fires: its package and name (Package.Play_<name>), the stream file its
 * MultiTracks name (25 bytes) and the Theme's uid; refused for a theme of Samples */
int op_theme_info(DareProj *p, int b, uint32_t play_id, char *pkg64, char *name64, char *sfile, uint32_t *host);
/* that theme changed in place: MultiTrack g keeps keep[g]'s audio when mts[g][0] is "" and is new when keep[g] is 0; a cue
 * not listed is removed (its name stays in the .uax), an unplayed MultiTrack goes. One undo step. SC1 / PT */
int op_edit_theme(DareProj *p, int b, uint32_t play_id, const char (*mts)[3][1024], const uint32_t *keep,
                  const int32_t (*lv16)[3], int nmt, const int *parts, int np, const DareThemeCue *cues, int ncue);
/* SC1: the MultiTracks under res (a Theme's, or one) re-pointed at their segments in the stream file
 * the project finds beside the container. One undo step; already right is not an error. */
int op_relink_streams(DareProj *p, int b, uint32_t res, int *out_n, char *msg, int msgcap);
/* an external entity's file replaced (common_music, region_music, stream, level_voice, soundbank) */
int op_set_entity(DareProj *p, int b, const char *entity, const char *file);
int op_get_entity(DareProj *p, int b, const char *entity, char *file, int cap);

#ifdef __cplusplus
}
#endif
#endif
