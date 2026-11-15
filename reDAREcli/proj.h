/* A project: one .redare file holding its base container, the model's state, the UAX names, any
 * file it writes beside the container, and the undo history. */
#ifndef REDARE_PROJ_H
#define REDARE_PROJ_H
#include "model.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct DareProj DareProj;

/* a new project from a container; the UAX folder (or NULL) names the events */
DareProj*   dp_create(const char *container, const char *uax_dir, const char *path, char *err, int errcap);
DareProj*   dp_open(const char *path, char *err, int errcap);
int         dp_save(DareProj *p);
int         dp_save_as(DareProj *p, const char *path);   /* saved, then carried on in the new file */
void        dp_close(DareProj *p);

DmModel*    dp_model(DareProj *p);
const char* dp_path(const DareProj *p);
const char* dp_source_name(const DareProj *p);   /* the container it was made from: "MAPS.SM0" */
const char* dp_uax_dir(const DareProj *p);       /* the folder the names came from, if any */
const char* dp_source_path(const DareProj *p);   /* where that container was: streamed audio is found near it */
const char* dp_error(const DareProj *p);
int         dp_dirty(const DareProj *p);

/* the UAX names: every export, and lookups */
int         dp_nsym(const DareProj *p);
const char* dp_sym_at(const DareProj *p, int i, uint32_t *id);
const char* dp_event_name(const DareProj *p, uint32_t id);                  /* "Package.Event" */
const char* dp_event_name_hint(const DareProj *p, uint32_t id, const char *bank);
const char* dp_package_name(const DareProj *p, uint32_t pkg, const char *hint);
int         dp_reload_symbols(DareProj *p, const char *uax_dir);

/* undo: an edit opens a step, touches each bank before changing it (-1: the bank list itself and
 * the container's own state), and commits; a failed edit cancels, which puts back what it touched */
void        dp_step(DareProj *p, const char *label);
void        dp_touch(DareProj *p, int bank);
void        dp_commit(DareProj *p);
void        dp_cancel(DareProj *p);
int         dp_undo(DareProj *p);
int         dp_redo(DareProj *p);
int         dp_can_undo(const DareProj *p);
void        dp_clear_history(DareProj *p);
void        dp_merge(DareProj *p, int n, const char *label);   /* the last n steps undo as one */
int         dp_undo_depth(const DareProj *p);
int         dp_can_redo(const DareProj *p);
const char* dp_undo_label(const DareProj *p);
const char* dp_redo_label(const DareProj *p);

/* SC1 Xbox beta ADPCM inline Samples decoded to PCM (one undo step; none: no step). Returns how many. */
int         dp_xbox_to_pcm(DareProj *p, int *failed);
/* the container, plus every file the project carries ("file:<name>"), written beside it; an SC1
 * project's remaining Xbox ADPCM inline Samples are decoded to PCM first (dp_xbox_to_pcm) */
int         dp_export(DareProj *p, const char *out_path);
/* CT / DA: how many external files (copies carrying replaced Samples) that export wrote beside it */
int         dp_export_files(const DareProj *p);

/* a streamed file by name: the project's own copy, else the one near the source container or in
 * the UAX folder. *owned: the caller frees it. */
uint8_t*    dp_file(DareProj *p, const char *name, long *n, int *owned);
int         dp_has_file(const DareProj *p, const char *name);
int         dp_da_mus_find(DareProj *p, int layers, uint32_t size, char *name, size_t cap, long *off);
/* the project carries this file from now on (inside a step that touched -1) */
int         dp_set_file(DareProj *p, const char *name, const uint8_t *d, long n);

#ifdef __cplusplus
}
#endif
#endif
