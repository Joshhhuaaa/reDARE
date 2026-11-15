/* The project as reDAREgui draws it: banks, packages, events and the resources they play
 *, built from the model and rebuilt whenever it changes. */
#ifndef REDARE_VIEW_H
#define REDARE_VIEW_H
#include "dare.h"
#include "proj.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct DareView DareView;

DareView*   dv_open(DareProj *p);
void        dv_close(DareView *v);
const char* dv_game(DareView *v);

/* node 0 is the project; the same node layer a DareTree gives */
int  dv_children(DareView *v, int node, int *out, int cap);
int  dv_child_values(DareView *v, int node, uint32_t *out, int cap);
int  dv_parent(DareView *v, int node);
int  dv_get(DareView *v, int node, DareNode *out);
int  dv_leaves(DareView *v, int node, int *out, int cap);
int  dv_count(DareView *v);

/* what a node is in the model: its bank, and the event or resource (index into the bank) */
int  dv_bank_of(DareView *v, int node);
int  dv_bank_node(DareView *v, int bank);
int  dv_event_index(DareView *v, int node);       /* -1 unless an event */
int  dv_res_index(DareView *v, int node);         /* -1 unless a resource */
/* the first node showing that event / resource uid in that bank, or -1 */
int  dv_find_event(DareView *v, int bank, uint32_t uid);
int  dv_find_res(DareView *v, int bank, uint32_t uid);

/* a leaf's audio (layer -1: the first that decodes); caller frees *pcm */
int  dv_decode(DareView *v, int node, int layer, int16_t **pcm, int *nsamp, int *ch, int *rate);
/* a Sample leaf's stored bytes as dare_tree_bytes gives them, for kinds the core does not decode (Chaos
 * Theory's Ogg Vorbis). Valid until the view next changes. 0 on success. */
int  dv_bytes(DareView *v, int node, const uint8_t **b, long *n);
int  dv_stream_layers(DareView *v, int node);

/* the §3 composition of a bank node, for the graph view (free with dare_s3_free) */
int  dv_s3(DareView *v, int bank_node, DareS3 *out);

#ifdef __cplusplus
}
#endif
#endif
