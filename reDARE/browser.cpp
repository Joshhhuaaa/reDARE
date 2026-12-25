/* browser.cpp -- reDARE.exe: the container explorer, and the project editor (every edit immediate and undoable,
 * Export checked on a worker thread) */
#include "imgui.h"
#include "imgui_internal.h"
#include "imnodes.h"
#include "browser.h"
#include "dare.h"
#include "proj.h"
#include "view.h"
#include "ops.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>
#include <time.h>
#include <ctype.h>
#include <sys/stat.h>
#ifndef S_IFDIR
  #define S_IFDIR _S_IFDIR          /* MSVC spells it with the underscore under strict names */
#endif
#include <thread>
#include <mutex>
#include <atomic>

#define REDARE_VERSION DARE_BUILD_TAG

/* stb_vorbis.c is its own C translation unit; one prototype is all this needs of it, and it keeps
 * the Ogg dependency out of the core and reDARE-cli.exe entirely */
extern "C" int stb_vorbis_decode_memory(const unsigned char *mem, int len,
                                        int *channels, int *sample_rate, short **output);

static DareTree *g_tree;                    /* a binary container (or a folder of them) */
static DareProj *g_proj;                    /* or a project -- never both */
static DareView *g_view;                    /* the project as the tree draws it */

/* everything that draws goes through these, so a DareTree and a project share the panes; binary-only paths check g_tree */
static bool m_open(void) { return g_tree || g_view; }
static int  m_get(int n, DareNode *d)               { return g_view ? dv_get(g_view, n, d) : dare_tree_get(g_tree, n, d); }
static void res_title(int n, const DareNode *d, char *out, int cap);
static const char *kind_name(DareCodecKind k);
static const char *s3_kind_name(DareS3Kind k);
static const char *content_name(int n);
static int bank_index_of_node(int n);
static int bank_node_of(int n);
static void node_label(const DareNode *d, char *out, int cap);
static int  m_children(int n, int *out, int cap)    { return g_view ? dv_children(g_view, n, out, cap) : dare_tree_children(g_tree, n, out, cap); }
static int  m_parent(int n)                         { return g_view ? dv_parent(g_view, n) : dare_tree_parent(g_tree, n); }
static int  m_leaves(int n, int *out, int cap)      { return g_view ? dv_leaves(g_view, n, out, cap) : dare_tree_leaves(g_tree, n, out, cap); }
static int  m_s3(int bank, DareS3 *out)             { return g_view ? dv_s3(g_view, bank, out) : dare_s3_read(g_tree, bank, out); }
static int  m_decode(int n, int16_t **pcm, int *ns, int *ch, int *rate)
                                                    { return g_view ? dv_decode(g_view, n, -1, pcm, ns, ch, rate) : dare_tree_decode(g_tree, n, pcm, ns, ch, rate); }
/* a STREAM.SS0 container is three concurrent tracks; -1 is the preview rule (the first that decodes) */
static int  m_decode_layer(int n, int L, int16_t **pcm, int *ns, int *ch, int *rate)
                                                    { return g_view ? dv_decode(g_view, n, L, pcm, ns, ch, rate) : dare_tree_decode_layer(g_tree, n, L, pcm, ns, ch, rate); }
static int  m_layers(int n)                         { return g_view ? dv_stream_layers(g_view, n) : dare_tree_stream_layers(g_tree, n); }
static const char* m_game(void)                     { return g_view ? dv_game(g_view) : (g_tree ? dare_tree_game(g_tree) : ""); }

/* what a node is in the project's model: its bank, and the uid of the resource or event it shows */
static DmModel* M(void) { return dp_model(g_proj); }
static void popup_request(const char *name);
static bool proj_ct(void) { return g_proj && M() && M()->dialect != DM_SC1; }   /* CT or DA v2 Xbox: words, read-only fields */
/* a Sample's volume word (16.16 dB): +0x18 on SC1, +0x14 on Chaos Theory */
static int vol_off(void) { return proj_ct() ? 0x14 : 0x18; }
static DmBank*  M_bank(int b) { return (g_proj && b >= 0 && b < M()->nb) ? &M()->b[b] : NULL; }
static uint32_t res_uid_of(int n) { int b = g_view ? dv_bank_of(g_view, n) : -1, r = g_view ? dv_res_index(g_view, n) : -1; DmBank *B = M_bank(b); return (B && r >= 0 && r < B->nrs) ? B->rs[r].uid : 0; }
static uint32_t ev_uid_of(int n)  { int b = g_view ? dv_bank_of(g_view, n) : -1, e = g_view ? dv_event_index(g_view, n) : -1; DmBank *B = M_bank(b); return (B && e >= 0 && e < B->nev) ? B->ev[e].uid : 0; }
static const DmRes* res_of(int n) { int b = g_view ? dv_bank_of(g_view, n) : -1, r = g_view ? dv_res_index(g_view, n) : -1; DmBank *B = M_bank(b); return (B && r >= 0 && r < B->nrs) ? &B->rs[r] : NULL; }
static bool bank_has_event_id(int b, uint32_t id) { DmBank *B = M_bank(b); if (!B) return false; for (int i = 0; i < B->nev; i++) if (dm_rd(B->ev[i].rec, 0) == id) return true; return false; }
static const char* bank_name_ix(int b) { DmBank *B = M_bank(b); return B ? B->name : ""; }
/* "Package.Event" for an id, from the project's symbols; "" when it has none */
static const char* sym_name(uint32_t id) { const char *n = g_proj ? dp_event_name(g_proj, id) : NULL; return n ? n : ""; }
static char g_path[1024], g_uax[1024], g_out[1024];
/* the install reDARE.exe sits in: its Sounds folder names every event, and only its own game's
 * containers and projects are edited */
enum { GAME_NONE, GAME_SC1, GAME_SCPT, GAME_SCCT };
static int  g_game = GAME_NONE;
static char g_ini[1100] = "reDARE.ini", g_sounds[1024];
static char g_status[512];                /* the last message: written to the log as it is set (set_status) */
static bool g_status_bad;                 /* the status bar shows it in the error color */
static bool g_show_log = true;            /* View > Log */
static const ImVec4 COL_ERR(1.0f, 0.45f, 0.35f, 1.0f), COL_WARN(1.0f, 0.75f, 0.35f, 1.0f);
static void set_status(const char *fmt, ...);
static void set_status_err(const char *fmt, ...);
static int  g_scope = -1;                   /* node whose leaves the table lists */
static int  g_target = -1;                  /* what Extract acts on: a row if one is picked */
static int  g_pending = -1;                 /* node queued for extract; runs on the next frame */
static char g_pending_dir[1024];            /* where it goes */
static int  g_scroll_to = -1;               /* row the keyboard moved to; scrolled into view once */
static ImVector<int> g_rows;                /* leaves of g_scope, in record order */
static ImVector<int> g_kidbuf;              /* shared child scratch; see draw_node */
static ImGuiTextBuffer g_log;
static ImVector<int>  g_logline;            /* offset of each line start in g_log */
static ImVector<char> g_logerr;             /* parallel to g_logline: 1 if the line was an error */
static bool g_logfollow = true;
static int16_t *g_pcm;                      /* the decoded clip, kept so Play and Loop can replay */
static int  g_pcm_n, g_pcm_ch, g_pcm_rate, g_pcm_node = -1;
static long g_pcm_loop;                     /* frames: where a repeat restarts, 0 = from the top */
static int  g_layer = -1;                   /* stream leaves: the layer to audition; -1 = the preview rule */
#define LAYER_MIX (-2)                       /* g_layer: a DA MultiTrack's layers mixed at their descriptor levels */
static bool g_mix_on[8] = { true, true, true, true, true, true, true, true };   /* which layers the mix keeps */
static bool da_mt(const DareNode &d) { return d.kind == DN_LEAF && d.codec_kind == DK_STREAM && d.etype == 6; }
static char g_pcm_note[48];                 /* the level the clip plays at, shown beside it in the transport */
static int  g_pcm_layer = -1;               /* the layer g_pcm holds when g_pcm_node is a stream leaf */
static int  g_play_req = -1;                /* row clicked this frame; decoded after the table */
static bool g_loop;
static int  g_volume = 50;                  /* percent; squared into amplitude, see the slider */
static int  g_zoom = 100;                   /* percent of the DPI-scaled font size: View > Zoom */
static bool g_out_auto = true;              /* the output folder is still the derived one */
static int  g_ctx = -1, g_ctx_open;         /* the right-clicked row; open: 1 = from the table, 2 = from the tree */
static bool g_ctx_up[3];                    /* that menu is open: its row is the highlighted one, the selection stays */
/* the node canvas: §3 is read on demand and is on no extract path, so it cannot disturb the list */
static bool g_nodeview;
static DareS3 g_s3;
static int  g_s3_bank = -1;                 /* the bank g_s3 and the two rec-> maps hold */
static ImVector<int> g_recs3, g_recleaf;    /* §2 record -> g_s3.node index / tree leaf node */
static ImVector<int> g_recnode;             /* §2 record -> tree DN_NODE, for the kinds §3 has no node for */
static int  g_groot = -1;                   /* the record the closure is drawn from */
static int  g_gclip;                        /* members the cap left undrawn */
struct GNode { int rec, s3i, leaf, node, depth; };
struct GLink { int from, k, to; };
static ImVector<GNode> g_gn;
static ImVector<GLink> g_gl;
static bool g_glayout;                      /* re-place the nodes; a drag survives until then */
static bool g_imnodes;
/* imnodes submits every node every frame with no clipping, and ImGui's 16-bit vertex index gives
 * out at 361 nodes -- so the closure is capped well under that and says when it truncated */
enum { GCAP = 200, GPINS = 64, GATTR = 1024 };
enum { COL_REC, COL_ID, COL_EVENT, COL_NAME, COL_CODEC, COL_RATE, COL_CH,
       COL_FRAMES, COL_DUR, COL_SIZE, COL_STORAGE, COL_SOURCE, COL_BANK };
static int  g_sort_col = COL_REC, g_sort_dir = 1;
static bool g_scrub;                        /* dragging the progress bar */
static long g_scrub_last = -1;         /* the frame the scrub last sought to */
static float g_logh = 0.0f, g_proph = 0.0f;   /* the log pane's and the properties pane's heights; 0 = the default */
static float g_propw = 0.0f;                   /* the properties column's width when it is on the right; 0 = the default */
static bool  g_props_right = true;             /* View > Properties on Right: beside the list, as UnrealEd's Details */
static const float g_split = 320.0f;   /* initial only; ImGuiChildFlags_ResizeX owns it after */

/* log lines from either thread queue under g_logmx and reach ImGui on the UI thread: no ImGui allocation off it */
enum { JOB_NONE, JOB_CHECK };
static char  g_donor_path[1024];            /* the donor container the last donor dialog read */
static char  g_lipsync_dir[1024];           /* the lipsync folder the voice retag last used */
static DmModel *g_donor;                    /* read once and kept by op_donor; never freed here */
static int   g_donor_target = -1;          /* the bank node the import goes into */
static int   g_donor_mode;                 /* 0: the import picker; 1: replace inline samples; 2: replace a package (g_donor_pkg); 3: audit; 4: reverse-audit; 5: one row */
static int   g_au_bank = -1;               /* audit: the donor bank compared; -1 = pick the fix bank on open */
static int   g_ra_bank = -1;               /* reverse-audit: the donor bank compared against */
static char  g_rb_name[64];                /* Remove > Bank: the bank to take out */
/* the donor dialog for one row (mode 5): what to do, on what */
enum { DOP_IMPORT_RESOURCE, DOP_IMPORT_SAMPLE, DOP_REPLACE_EVENT, DOP_REPLACE_RESOURCE, DOP_REPLACE_SAMPLE, DOP_REPLACE_BANK };
static int   g_dop, g_dop_node = -1, g_dop_bank = -1, g_dop_sel = -1, g_dop_bi = -1;
static uint32_t g_dop_pkg, g_dop_id, g_dop_uid; static int g_dop_kind;
static char  g_dop_name[160], g_dop_filter[64];
static uint32_t g_donor_pkg; static int g_pk_bank = -1;
static char  g_ab_src[1024];               /* Add bank: the container the bank comes from */
static std::thread       g_job;
static std::atomic<int>  g_job_running{0};
static int   g_job_kind = JOB_NONE;
static char  g_job_src[1024], g_job_uax[1024], g_job_out[1024];   /* the worker's own copies */
static char  g_job_name[256];               /* the container's file name, for the status line */
static int   g_job_rc, g_job_same;
static long  g_job_warn;
static double g_job_t0;
static std::mutex g_jobmx;
static char  g_job_stage[256];              /* what the worker is doing now; under g_jobmx */
static char  g_job_result[512];             /* the last "RESULT:" line the worker logged */
static char  g_export_to[1024];             /* last Export... path, to seed the next dialog */
static char  g_project_to[1024];            /* last project file saved or made */
/* lines queued by dare_log from any thread: level byte, text, NUL, repeated */
static std::mutex g_logmx;
static char *g_logq; static int g_logqn, g_logqcap;

/* UI thread only. A check's `[FAIL V..]` lines arrive as info (stdout in the CLI) but take the error color */
static void log_append(int level, const char *msg)
{
    const char err = (char)(level == DARE_LOG_ERR || strstr(msg, "[FAIL ") != NULL);
    int old = g_log.size();
    if (old > 0 && g_log.Buf[old - 1] == '\n') { g_logline.push_back(old); g_logerr.push_back(err); }
    g_log.append(msg);
    for (int i = old; i + 1 < g_log.size(); i++)
        if (g_log.Buf[i] == '\n') { g_logline.push_back(i + 1); g_logerr.push_back(err); }
    g_logfollow = true;
    if (!strncmp(msg, "RESULT: ", 8)) {
        std::lock_guard<std::mutex> lk(g_jobmx);
        snprintf(g_job_result, sizeof g_job_result, "%s", msg + 8);
        char *nl = strpbrk(g_job_result, "\r\n"); if (nl) *nl = 0;
    }
}

/* any thread: dare_log lands here. The worker's lines wait in the queue until the next frame. */
static void log_sink(int level, const char *msg, void *)
{
    int n = (int)strlen(msg);
    std::lock_guard<std::mutex> lk(g_logmx);
    if (g_logqn + n + 2 > g_logqcap) {
        int cap = g_logqcap ? g_logqcap * 2 : 4096;
        while (cap < g_logqn + n + 2) cap *= 2;
        g_logq = (char*)realloc(g_logq, (size_t)cap); g_logqcap = cap;
    }
    g_logq[g_logqn++] = (char)(level == DARE_LOG_ERR ? 1 : 0);
    memcpy(g_logq + g_logqn, msg, (size_t)n + 1); g_logqn += n + 1;
}

/* UI thread, once per frame and before anything reads the log */
static void log_drain(void)
{
    char *q = NULL; int n = 0;
    { std::lock_guard<std::mutex> lk(g_logmx);
      if (!g_logqn) return;
      q = g_logq; n = g_logqn; g_logq = NULL; g_logqn = g_logqcap = 0; }
    for (int i = 0; i < n; ) {
        int level = q[i++];
        const char *msg = q + i;
        log_append(level, msg);
        i += (int)strlen(msg) + 1;
    }
    free(q);
}

/* the core's refusals start lowercase; a sentence on a line of its own starts with a capital */
static void sentence_case(char *s)
{
    const char *w = s; while (*w >= 'a' && *w <= 'z') w++;
    if (w > s && (*w == ' ' || *w == ':' || !*w)) s[0] = (char)(s[0] - 32);
}
static void status_v(int err, const char *fmt, va_list a)
{
    vsnprintf(g_status, sizeof g_status, fmt, a);
    if (!g_status[0]) return;
    static const char *const bad[] = { "failed", "refused", "cannot", "could not", "not made", "not saved", "did not", "no audio" };
    for (const char *b : bad) if (strstr(g_status, b)) err = 1;
    sentence_case(g_status);
    g_status_bad = err != 0;
    dare_log(err ? DARE_LOG_ERR : DARE_LOG_INFO, "%s\n", g_status);
}
static void set_status(const char *fmt, ...)     { va_list a; va_start(a, fmt); status_v(0, fmt, a); va_end(a); }
static void set_status_err(const char *fmt, ...) { va_list a; va_start(a, fmt); status_v(1, fmt, a); va_end(a); }

static void log_clear(void)
{
    { std::lock_guard<std::mutex> lk(g_logmx); free(g_logq); g_logq = NULL; g_logqn = g_logqcap = 0; }
    g_log.clear(); g_logline.clear(); g_logerr.clear();
    g_logline.push_back(0); g_logerr.push_back(0);
}

/* each leaf once, in bank-then-record order (what every write path emits); a folder yields nothing, since that
 * would parse every container in it */
static bool is_pool(const DareNode &d) { return d.kind == DN_NODE && (d.s3kind == NK_RANDOM || d.s3kind == NK_SWITCH || d.s3kind == NK_SEQUENCE); }
static void collect(int n, ImVector<int> &out)
{
    int cnt = m_leaves(n, NULL, 0);
    if (cnt > 0) {
        int start = out.Size;
        out.resize(start + cnt);
        m_leaves(n, out.Data + start, cnt);
    }
    /* a project's Randoms, Switches and Sequences under n too, each once: they play from the list */
    if (!g_view) return;
    ImGuiStorage seen; ImVector<int> st; st.push_back(n);
    while (st.Size) {
        const int x = st.back(); st.pop_back();
        const int k = m_children(x, NULL, 0); if (k <= 0) continue;
        ImVector<int> kids; kids.resize(k); m_children(x, kids.Data, k);
        for (int i = 0; i < k; i++) {
            DareNode d; if (m_get(kids[i], &d) || d.kind == DN_LEAF) continue;
            if (is_pool(d)) { if (seen.GetInt((ImGuiID)kids[i] + 1)) continue; seen.SetInt((ImGuiID)kids[i] + 1, 1); out.push_back(kids[i]); }
            st.push_back(kids[i]);
        }
    }
}

static double col_num(const DareNode *d, int col)
{
    switch (col) {
    case COL_ID:     return d->id;
    case COL_CODEC:  return d->codec;
    case COL_RATE:   return d->rate;
    case COL_CH:     return d->ch;
    case COL_FRAMES: return d->frames;
    case COL_SIZE:   return d->size;
    case COL_DUR:    return d->rate ? (double)d->frames / (double)d->rate : -1.0;
    }
    return 0.0;
}
/* the bank a node sits in, by walking its parents; "" at or above a bank */
static const char* bank_name_of_node(int n)
{
    static char buf[64]; DareNode d;
    for (int p = n; p >= 0; p = m_parent(p)) { if (m_get(p, &d)) break; if (d.kind == DN_BANK) { snprintf(buf, sizeof buf, "%s", d.name); return buf; } }
    return "";
}
static int g_row_node_for_str = -1;      /* col_str on COL_BANK needs the node, not just the DareNode */
static const char* col_str(const DareNode *d, int col)
{
    if (col == COL_BANK)    return bank_name_of_node(g_row_node_for_str);
    if (col == COL_EVENT)   return d->unreached ? "~" : d->name ? d->name : "-";   /* unreached sorts last */
    if (col == COL_NAME)    return d->file ? d->file : "-";
    if (col == COL_SOURCE)  return d->source ? d->source : "-";
    if (col == COL_STORAGE) return d->inlined ? "inline" : "external";
    return NULL;
}
static int row_cmp(const void *pa, const void *pb)
{
    int na = *(const int*)pa, nb = *(const int*)pb, r = 0;
    DareNode x, y;
    /* a project's node strings live in one buffer per field, so the first is copied before the
     * second node is fetched */
    if (m_get(na, &x)) return 0;
    g_row_node_for_str = na; const char *sx = col_str(&x, g_sort_col);
    char a[64] = ""; if (sx) snprintf(a, sizeof a, "%s", sx);
    if (m_get(nb, &y)) return 0;
    if (sx) { g_row_node_for_str = nb; r = strcasecmp(a, col_str(&y, g_sort_col)); }
    else { double a = col_num(&x, g_sort_col), b = col_num(&y, g_sort_col);
           r = a < b ? -1 : (a > b ? 1 : 0); }
    if (!r) r = na - nb;                    /* every tie falls back to the container's own order */
    return g_sort_dir * r;
}

/* `rec` is only unique inside a bank, so a rec sort reverses collect()'s container order rather than qsorting */
/* the search box: a substring (case-insensitive) of a leaf's record name or event; while it is
 * set, the table lists the matching leaves of the whole container, whatever node is selected */
/* every filter box matches without regard to case: "truck" finds TruckIdle */
/* a bank's events as a person reads them: by package, then event, then id. names(id) gives
 * "Package.Event" ("" or "?" sorts last) */
static const char *(*g_ord_name)(uint32_t);
static const DmBank *g_ord_bank;
static int ord_cmp(const void *x, const void *y)
{
    uint32_t a = dm_rd(g_ord_bank->ev[*(const int *)x].rec, 0), b = dm_rd(g_ord_bank->ev[*(const int *)y].rec, 0);
    const char *na = g_ord_name(a), *nb = g_ord_name(b);
    int ea = !na || !*na || *na == '?', eb = !nb || !*nb || *nb == '?';
    if (ea != eb) return ea - eb;
    int c = (ea || eb) ? 0 : strcasecmp(na, nb);
    return c ? c : (a < b ? -1 : a > b);
}
static void events_in_order(const DmBank *B, const char *(*name)(uint32_t), ImVector<int> &out)
{
    out.resize(B->nev); for (int i = 0; i < B->nev; i++) out[i] = i;
    g_ord_bank = B; g_ord_name = name;
    if (B->nev > 1) qsort(out.Data, (size_t)B->nev, sizeof(int), ord_cmp);
}
static bool has_text(const char *hay, const char *needle)
{
    if (!needle || !*needle) return true;
    if (!hay) return false;
    for (; *hay; hay++) {
        const char *a = hay, *b = needle;
        while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) { a++; b++; }
        if (!*b) return true;
    }
    return false;
}
/* SC1 / PT: a package named after its sound map is the map's own; a stock one's .uax is shared by every
 * map, so no new name is written into it (Chaos Theory names live in its .umd) */
static bool pkg_own(int bi, uint32_t pkg)
{
    if (proj_ct()) return true;
    DmBank *B = M_bank(bi); if (!B) return false;
    const char *pn = dp_package_name(g_proj, pkg, B->name);
    return pn && has_text(pn, B->name);
}
static const char *STOCK_NAMES = "A stock package's .uax is shared by every map: pick one of its own names.";
static char g_search[64];
static bool leaf_matches(int n)
{
    if (!g_search[0]) return true;
    DareNode d; if (m_get(n, &d) || (d.kind != DN_LEAF && !is_pool(d))) return false;
    char q[64]; snprintf(q, sizeof q, "%s", g_search); for (char *c = q; *c; c++) *c = (char)tolower((unsigned char)*c);
    char h[256]; snprintf(h, sizeof h, "%s %s", d.file ? d.file : "", d.name ? d.name : ""); for (char *c = h; *c; c++) *c = (char)tolower((unsigned char)*c);
    return strstr(h, q) != NULL;
}
static void set_scope(int n)
{
    g_scope = n; g_target = n;
    g_rows.clear();
    if (n < 0) return;
    collect(g_search[0] ? 0 : n, g_rows);
    if (g_search[0]) { int w = 0; for (int i = 0; i < g_rows.Size; i++) if (leaf_matches(g_rows[i])) g_rows[w++] = g_rows[i]; g_rows.resize(w); }
    if (g_sort_col == COL_REC) {
        if (g_sort_dir < 0)
            for (int i = 0, j = g_rows.Size - 1; i < j; i++, j--)
                { int t = g_rows[i]; g_rows[i] = g_rows[j]; g_rows[j] = t; }
    } else if (g_rows.Size > 1) {
        qsort(g_rows.Data, (size_t)g_rows.Size, sizeof(int), row_cmp);
    }
}

/* recently opened containers and projects, newest first (File > Open recent) */
static char g_recent[8][1024]; static int g_nrecent;
static void recent_push(const char *p)
{
    if (!p || !*p) return;
    int at = -1; for (int i = 0; i < g_nrecent; i++) if (!strcmp(g_recent[i], p)) at = i;
    if (at < 0) { at = g_nrecent < 8 ? g_nrecent++ : 7; }
    for (int i = at; i > 0; i--) memcpy(g_recent[i], g_recent[i - 1], sizeof g_recent[0]);
    snprintf(g_recent[0], sizeof g_recent[0], "%s", p);
}
/* the paths, the volume and the panel heights are a [reDARE][Prefs] section of ImGui's own ini, so
 * one reDARE.ini beside the exe holds them and the window layout */
static void prefs_line(const char *line)
{
    char buf[1200]; snprintf(buf, sizeof buf, "%s", line);
    char *nl = strpbrk(buf, "\r\n");
    if (nl) *nl = 0;
    char *eq = strchr(buf, '=');
    if (!eq) return;
    *eq = 0;
    const char *k = buf, *v = eq + 1;
    if      (!strcmp(k, "container")) snprintf(g_path, sizeof g_path, "%s", v);
    else if (!strcmp(k, "out"))     { snprintf(g_out,  sizeof g_out,  "%s", v); g_out_auto = false; }
    else if (!strcmp(k, "export"))    snprintf(g_export_to,  sizeof g_export_to,  "%s", v);
    else if (!strcmp(k, "project"))   snprintf(g_project_to, sizeof g_project_to, "%s", v);
    else if (!strcmp(k, "volume"))    g_volume = atoi(v);
    else if (!strcmp(k, "zoom"))      g_zoom = atoi(v);
    else if (!strcmp(k, "logh"))      g_logh = (float)atof(v);
    else if (!strcmp(k, "proph"))     g_proph = (float)atof(v);
    else if (!strcmp(k, "propw"))     g_propw = (float)atof(v);
    else if (!strcmp(k, "propsright")) g_props_right = atoi(v) != 0;
    else if (!strcmp(k, "log"))       g_show_log = atoi(v) != 0;
    else if (!strcmp(k, "recent"))    recent_push(v);
}
static void* prefs_open(ImGuiContext *, ImGuiSettingsHandler *, const char *name) { return strcmp(name, "Prefs") ? NULL : (void *)1; }
static void  prefs_read(ImGuiContext *, ImGuiSettingsHandler *, void *, const char *line) { prefs_line(line); }
static void  prefs_write(ImGuiContext *, ImGuiSettingsHandler *h, ImGuiTextBuffer *b)
{
    b->appendf("[%s][Prefs]\ncontainer=%s\nout=%s\nvolume=%d\nzoom=%d\nlog=%d\n", h->TypeName, g_path, g_out, g_volume, g_zoom, g_show_log ? 1 : 0);
    if (g_export_to[0])  b->appendf("export=%s\n",  g_export_to);
    if (g_project_to[0]) b->appendf("project=%s\n", g_project_to);
    if (g_logh > 0.0f)   b->appendf("logh=%.0f\n", g_logh);
    if (g_proph > 0.0f)  b->appendf("proph=%.0f\n", g_proph);
    if (g_propw > 0.0f)  b->appendf("propw=%.0f\n", g_propw);
    b->appendf("propsright=%d\n", g_props_right ? 1 : 0);
    for (int i = g_nrecent - 1; i >= 0; i--) b->appendf("recent=%s\n", g_recent[i]);
    b->append("\n");
}

static void load_prefs(void)
{
    ImGuiSettingsHandler h;
    h.TypeName = "reDARE"; h.TypeHash = ImHashStr("reDARE");
    h.ReadOpenFn = prefs_open; h.ReadLineFn = prefs_read; h.WriteAllFn = prefs_write;
    ImGui::AddSettingsHandler(&h);
    ImGui::LoadIniSettingsFromDisk(g_ini);
    GImGui->SettingsLoaded = true;   /* NewFrame would load it again, over a path the command line opened */
    if (g_volume < 0)   g_volume = 0;
    if (g_volume > 100) g_volume = 100;
    if (g_zoom < 50 || g_zoom > 300) g_zoom = 100;
}

static void save_prefs(void) { ImGui::SaveIniSettingsToDisk(g_ini); }

/* the sink has to be live before the first dare_tree_open, which can precede the first frame, and
 * the saved paths have to land before anything that would override them */
static void init_once(void)
{
    static bool set = false;
    if (!set) {
        set = true; log_clear(); dare_log_set(log_sink, NULL);
        load_prefs();
        redare_audio_volume((float)g_volume * (float)g_volume / 10000.0f);
        ImGui::GetStyle().FontScaleMain = (float)g_zoom / 100.0f;
    }
}

/* every volume control lands on a 0.25 dB step: readable, and what a mix engineer would type */
static float db_q(float db) { return floorf(db * 4.0f + 0.5f) / 4.0f; }
/* a slider over quarter-dB units, so the grab itself moves in 0.25 dB steps */
static bool db_slider(const char *id, float *db, float lo, float hi)
{
    /* Ctrl+click types a value, as on ImGui's own sliders. The slider below counts quarter-dB steps,
     * so its own text input (off) would offer those; the dB value is taken here instead. */
    const ImGuiID iid = ImGui::GetID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImRect bb(p, ImVec2(p.x + ImGui::CalcItemWidth(), p.y + ImGui::GetFrameHeight()));
    if (ImGui::TempInputIsActive(iid) || (ImGui::GetIO().KeyCtrl && ImGui::IsMouseClicked(0) && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(bb.Min, bb.Max))) {
        ImGui::ItemSize(bb, ImGui::GetStyle().FramePadding.y);
        if (!ImGui::ItemAdd(bb, iid, &bb, ImGuiItemFlags_Inputable)) return false;
        float v = *db;
        const bool changed = ImGui::TempInputScalar(bb, iid, id, ImGuiDataType_Float, &v, "%.2f", &lo, &hi);
        if (changed) *db = db_q(v);
        return changed;
    }
    int q = (int)floorf(*db * 4.0f + 0.5f);
    char fmt[32]; snprintf(fmt, sizeof fmt, "%.2f dB", q / 4.0);
    bool changed = ImGui::SliderInt(id, &q, (int)(lo * 4.0f), (int)(hi * 4.0f), fmt, ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput);
    *db = q / 4.0f;
    return changed;
}

static void fmt_time(double sec, char *out, size_t cap)
{
    if (sec < 0.0) sec = 0.0;
    if (sec < 60.0) snprintf(out, cap, "%.2fs", sec);
    else            snprintf(out, cap, "%d:%04.1f", (int)(sec / 60.0), sec - 60.0 * (int)(sec / 60.0));
}

/* the transport's Loop box, handed to the device: it repeats from the Sample's loop point (the
 * intro plays once) or from the start, without a gap; with the box clear a clip plays once */
static void loop_sync(void)
{
    static long last = -2;
    long want = (g_loop && g_pcm) ? (g_pcm_loop > 0 ? g_pcm_loop : 0) : -1;
    if (want != last) { redare_audio_loop(want); last = want; }
}
static int audio_play(const int16_t *pcm, int n, int ch, int rate) { loop_sync(); return redare_audio_play(pcm, n, ch, rate); }

static void drop_clip(void)
{
    redare_audio_stop();
    free(g_pcm); g_pcm = NULL;
    g_pcm_n = g_pcm_ch = g_pcm_rate = 0; g_pcm_node = -1; g_pcm_loop = 0; g_pcm_layer = -1;
}

/* a DA MultiTrack's layers summed at their descriptor levels: the track as the game starts it, before any
 * type-10 volume event moves a layer */
static int decode_mix(int node, const DareNode &d)
{
    int nl = m_layers(node); if (nl < 1) return 1;
    int32_t *acc = NULL; long accn = 0; int ch = 2, rate = 28000, used = 0;
    for (int k = 0; k < nl && k < 8; k++) {
        if (!g_mix_on[k]) continue;
        int16_t *p = NULL; int n = 0, c = 0, r = 0;
        if (m_decode_layer(node, k, &p, &n, &c, &r) || !p || n <= 0) { free(p); continue; }
        if (!acc) { accn = n; ch = c; rate = r; acc = (int32_t *)calloc((size_t)accn, sizeof(int32_t)); if (!acc) { free(p); return 1; } }
        double g = (k < 4) ? pow(10.0, ((double)d.layer_vol[k] / 65536.0) / 20.0) : 1.0;
        long m = n < accn ? n : accn;
        for (long i = 0; i < m; i++) acc[i] += (int32_t)lrint(p[i] * g);
        free(p); used++;
    }
    if (!acc || !used) { free(acc); return 1; }
    int16_t *out = (int16_t *)malloc((size_t)accn * sizeof(int16_t));
    if (!out) { free(acc); return 1; }
    for (long i = 0; i < accn; i++) { int32_t v = acc[i]; out[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
    free(acc);
    g_pcm = out; g_pcm_n = (int)accn; g_pcm_ch = ch; g_pcm_rate = rate;
    return 0;
}

/* DK_VORBIS is the one kind the core will not decode, so the GUI carries stb_vorbis and reaches
 * the carved Ogg bytes directly; everything else comes back from dare_tree_decode */
static bool decode_leaf(int node)
{
    drop_clip();
    DareNode d;
    if (m_get(node, &d) || d.kind != DN_LEAF) return false;
    if (d.codec_kind == DK_VORBIS && (g_tree || g_view)) {
        const uint8_t *b = NULL; long n = 0;
        if (g_view ? dv_bytes(g_view, node, &b, &n) : dare_tree_bytes(g_tree, node, &b, &n)) return false;
        int ch = 0, rate = 0; short *out = NULL;
        /* an intro and a body (reDARE's Ogg loops) are two streams: the second starts at a page
         * that begins a stream (header flag 2); stb_vorbis reads one, so each is decoded */
        long split = 0;
        for (long i = 28; i + 27 < n; i++) if (b[i] == 'O' && !memcmp(b + i, "OggS", 4) && (b[i + 5] & 2)) { split = i; break; }
        int frames = stb_vorbis_decode_memory(b, (int)(split ? split : n), &ch, &rate, &out);
        if (frames <= 0 || !out) { free(out); return false; }
        if (split) {
            int ch2 = 0, rate2 = 0; short *o2 = NULL;
            int f2 = stb_vorbis_decode_memory(b + split, (int)(n - split), &ch2, &rate2, &o2);
            if (f2 > 0 && o2 && ch2 == ch) {
                short *all = (short *)realloc(out, (size_t)(frames + f2) * (size_t)ch * sizeof(short));
                if (all) { memcpy(all + (size_t)frames * ch, o2, (size_t)f2 * ch * sizeof(short)); out = all; frames += f2; }
            }
            free(o2);
        }
        g_pcm = out; g_pcm_n = frames * (ch < 1 ? 1 : ch); g_pcm_ch = ch; g_pcm_rate = rate;
    } else if (d.codec_kind == DK_STREAM && g_layer == LAYER_MIX) {
        if (decode_mix(node, d)) return false;
        g_pcm_layer = LAYER_MIX;
    } else if (d.codec_kind == DK_STREAM) {
        if (m_decode_layer(node, g_layer, &g_pcm, &g_pcm_n, &g_pcm_ch, &g_pcm_rate)) return false;
        g_pcm_layer = g_layer;
    } else if (m_decode(node, &g_pcm, &g_pcm_n, &g_pcm_ch, &g_pcm_rate)) {
        return false;
    }
    if (!g_pcm || g_pcm_n <= 0) { drop_clip(); return false; }
    g_pcm_node = node;
    /* a repeat restarts at the loop point; the decoded length can differ by a frame or two, so it is clamped */
    g_pcm_loop = d.loop_frames ? (long)d.loop_start : 0;
    if (g_pcm_loop >= g_pcm_n / (g_pcm_ch < 1 ? 1 : g_pcm_ch)) g_pcm_loop = 0;
    return true;
}

/* the record's level applied to the preview, so it agrees with the build; Shift auditions the raw recording */
static long leaf_vol16(int node, const DareNode *d, int layer)
{
    if (d->codec_kind == DK_STREAM && layer >= 0 && layer < 4) return (long)d->layer_vol[layer];
    if (d->codec_kind == DK_STREAM && layer == LAYER_MIX) return 0;   /* the mix carries each layer's level */
    const DmRes *r = res_of(node);              /* browsing a container: its own word is not read here */
    if (!r || dm_rd(r->rec, 4) != 1) return 0;
    return (long)(int32_t)dm_rd(r->rec, vol_off());
}
static int16_t *g_pcm_gain = NULL; static int g_pcm_gain_n = 0;
/* the decoded clip at its record level, or the clip itself at 0 dB (and when raw is asked for) */
static const int16_t *pcm_at_level(const int16_t *pcm, int n, long vol16, int raw, double *out_db)
{
    double db = (double)vol16 / 65536.0;
    if (out_db) *out_db = db;
    if (raw || vol16 == 0 || n <= 0) return pcm;
    double g = pow(10.0, db / 20.0);
    /* g_pcm_n counts int16 ELEMENTS, channels already folded in (decode returns frames*ch) */
    long total = (long)n;
    if (g_pcm_gain_n < total) {
        int16_t *nb = (int16_t *)realloc(g_pcm_gain, (size_t)total * sizeof(int16_t));
        if (!nb) return pcm;
        g_pcm_gain = nb; g_pcm_gain_n = (int)total;
    }
    for (long i = 0; i < total; i++) {
        double v = (double)pcm[i] * g;
        g_pcm_gain[i] = (int16_t)(v > 32767.0 ? 32767 : v < -32768.0 ? -32768 : v);
    }
    return g_pcm_gain;
}

/* the loaded clip from its start, at the record's level whatever started it -- a click in the
 * table, Space, the transport's Play or a scrub -- so the preview always agrees with the game */
static int play_loaded(void)
{
    if (!g_pcm) return 1;
    DareNode d; long v16 = 0;
    if (g_pcm_node >= 0 && !m_get(g_pcm_node, &d)) v16 = leaf_vol16(g_pcm_node, &d, g_pcm_layer);
    int raw = ImGui::GetIO().KeyShift;
    double db = 0.0;
    const int16_t *out = pcm_at_level(g_pcm, g_pcm_n, v16, raw, &db);
    g_pcm_note[0] = 0;
    if (audio_play(out, g_pcm_n, g_pcm_ch, g_pcm_rate)) { set_status("no audio device"); return 1; }
    if (raw && v16) snprintf(g_pcm_note, sizeof g_pcm_note, "raw (resource %+.1f dB)", db);
    else if (v16)   snprintf(g_pcm_note, sizeof g_pcm_note, "at %+.1f dB", db);
    return 0;
}

/* a pool as the game plays it, read from the project's records (the tree lists a repeated step once), every
 * Sample at its own level in one 44.1 kHz stereo clip. *names gets the Samples played. */
enum { PV_RATE = 44100, PV_MAX = PV_RATE * 120 };   /* frames; a preview stops at two minutes */
static int g_pv_count;                              /* the sounds the last preview played, names or not */
static void pv_push(ImVector<int16_t> &o, const int16_t *p, int ns, int ch, int rate, double g)
{
    if (ch < 1 || rate <= 0) return;
    const long fr = ns / ch, out = (long)((double)fr * PV_RATE / rate);
    for (long j = 0; j < out && o.Size / 2 < PV_MAX; j++) {
        const double s = (double)j * rate / PV_RATE; const long a = (long)s; const double t = s - a;
        const long b = a + 1 < fr ? a + 1 : a;
        for (int c = 0; c < 2; c++) {
            const int sc = c < ch ? c : 0;
            const double v = (p[a * ch + sc] * (1.0 - t) + p[b * ch + sc] * t) * g;
            o.push_back((int16_t)(v > 32767.0 ? 32767 : v < -32768.0 ? -32768 : v));
        }
    }
}
static void pv_walk(int bi, uint32_t uid, int depth, ImVector<int16_t> &o, char *names, int cap)
{
    DmBank *B = M_bank(bi); if (!B || depth > 8 || o.Size / 2 >= PV_MAX) return;
    const int ri = dm_res_index(B, uid); if (ri < 0) return;
    const uint32_t t = dm_rd(B->rs[ri].rec, 4);
    if (t == 1) {
        const int row = dv_find_res(g_view, bi, uid); if (row < 0) return;
        int16_t *p = NULL; int ns = 0, ch = 0, rate = 0;
        if (m_decode(row, &p, &ns, &ch, &rate) || !p) { free(p); return; }
        const double g = pow(10.0, ((double)(int32_t)dm_rd(B->rs[ri].rec, vol_off()) / 65536.0) / 20.0);
        pv_push(o, p, ns, ch, rate, g); free(p); g_pv_count++;
        DareNode d; if (!m_get(row, &d) && d.file) { size_t L = strlen(names); if (L + 4 < (size_t)cap) snprintf(names + L, cap - L, "%s%s", L ? ", " : "", d.file); }
        return;
    }
    if (t == 15) {   /* a Silence: its length, 16.16 s */
        const long fr = (long)(((uint64_t)dm_rd(B->rs[ri].rec, 0x1C) * PV_RATE) >> 16);
        for (long j = 0; j < fr && o.Size / 2 < PV_MAX; j++) { o.push_back(0); o.push_back(0); }
        g_pv_count++;
        size_t L = strlen(names); if (L + 12 < (size_t)cap) snprintf(names + L, cap - L, "%ssilence", L ? ", " : "");
        return;
    }
    if (t != 10 && t != 8 && t != 4) return;
    uint32_t mu[64], mv[64]; const int k = dm_members(B, &B->rs[ri], mu, mv, 64);
    if (k <= 0) return;
    if (t == 10) {
        uint64_t sum = 0; for (int i = 0; i < k && i < 64; i++) sum += mv[i];
        uint64_t pick = sum ? ((uint64_t)rand() * (RAND_MAX + 1ull) + (uint64_t)rand()) % sum : 0;
        for (int i = 0; i < k && i < 64; i++) { if (pick < mv[i] || i == k - 1) { pv_walk(bi, mu[i], depth + 1, o, names, cap); return; } pick -= mv[i]; }
        return;
    }
    for (int i = 0; i < k && i < 64; i++) pv_walk(bi, mu[i], depth + 1, o, names, cap);
}
static bool decode_pool(int node, char *names, int cap)
{
    drop_clip(); names[0] = 0;
    static bool seeded; if (!seeded) { srand((unsigned)time(NULL)); seeded = true; }   /* a Random picks anew each run */
    const int bi = g_view ? dv_bank_of(g_view, node) : -1; const DmRes *r = res_of(node);
    if (bi < 0 || !r) return false;
    ImVector<int16_t> o; g_pv_count = 0; pv_walk(bi, r->uid, 0, o, names, cap);
    if (o.Size < 2) return false;
    g_pcm = (int16_t *)malloc((size_t)o.Size * sizeof(int16_t)); if (!g_pcm) return false;
    memcpy(g_pcm, o.Data, (size_t)o.Size * sizeof(int16_t));
    g_pcm_n = o.Size; g_pcm_ch = 2; g_pcm_rate = PV_RATE; g_pcm_node = node; g_pcm_loop = 0; g_pcm_layer = -1;
    return true;
}

static void play_leaf(int node)
{
    DareNode d;
    if (!m_open() || node < 0 || m_get(node, &d)) return;
    if (is_pool(d) && g_view) {
        /* each Play of a Random is a new pick, so a pool is decoded again every time */
        if (node == g_pcm_node && redare_audio_playing()) { redare_audio_stop(); return; }
        char names[400];
        if (!decode_pool(node, names, sizeof names)) { set_status_err("Can't play this %s: none of its sounds decode.", s3_kind_name(d.s3kind)); return; }
        /* the first three sounds played, then how many more: a footstep Switch plays dozens */
        int k = 1; char *cut = NULL;
        for (char *c = names; !cut && (c = strstr(c, ", ")) != NULL; c += 2) if (++k == 4) cut = c;
        if (cut && g_pv_count > 3) { *cut = 0; snprintf(cut, sizeof names - (size_t)(cut - names), ", ... (%d more)", g_pv_count - 3); }
        if (!play_loaded()) set_status("%s: %s", s3_kind_name(d.s3kind), names);
        return;
    }
    /* the scope defaults to the archive, so Space before anything is picked lands here -- saying
     * "cannot decode codec 0" for a bank is both wrong and confusing */
    if (d.kind != DN_LEAF) { set_status("Select a Sample to play."); return; }

    /* a stream clip is one layer of its container; asking for another layer is a new decode */
    bool same = node == g_pcm_node && (d.codec_kind != DK_STREAM || g_pcm_layer == g_layer);
    if (same && redare_audio_playing()) { redare_audio_stop(); return; }
    if (!same && !decode_leaf(node)) {
        const uint8_t *b = NULL; long bn = 0;
        if (da_mt(d))
            set_status_err("Music not found: put the level's mus_*.SS2 next to the container.");
        else if (d.codec_kind == DK_STREAM && g_layer >= 0)
            set_status_err("Can't play track %d of %s.", g_layer, (d.source && strcmp(d.source, "-")) ? d.source : "this container");
        else if (g_view)
            set_status_err("Can't play 0x%08x: %s not found.", d.id, (d.source && strcmp(d.source, "-")) ? d.source : "its file");
        else if (dare_tree_bytes(g_tree, node, &b, &bn))
            set_status_err("Can't play 0x%08x: no data in %s.", d.id, (d.source && strcmp(d.source, "-")) ? d.source : "this container");
        else
            set_status_err("Can't play 0x%08x: codec %u has no decoder.", d.id, d.codec);
        return;
    }
    play_loaded();
}

/* audition one track of a stream leaf; the choice sticks for the next stream leaf too */
static void play_layer(int node, int layer)
{
    g_layer = layer;
    play_leaf(node);
}

static bool cat_begin(const char *name, bool open = true)
{
    if (!ImGui::CollapsingHeader(name, open ? ImGuiTreeNodeFlags_DefaultOpen : 0)) return false;
    ImGui::PushID(name);
    if (!ImGui::BeginTable("##grid", 2, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg)) { ImGui::PopID(); return false; }
    ImGui::TableSetupColumn("##name", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 9.0f);
    ImGui::TableSetupColumn("##value", ImGuiTableColumnFlags_WidthStretch);
    return true;
}
static void cat_end(void) { ImGui::EndTable(); ImGui::PopID(); }
/* a property's row: its name, then the next widget fills the value column */
static void prop_row(const char *name)
{
    ImGui::TableNextRow(); ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(name);
    ImGui::TableNextColumn(); ImGui::SetNextItemWidth(-FLT_MIN);
}
static void prop_text(const char *name, const char *fmt, ...)
{
    prop_row(name);
    va_list a; va_start(a, fmt); ImGui::AlignTextToFramePadding(); ImGui::TextV(fmt, a); va_end(a);
}
/* the value column's width less one button of this label beside it */
static float less_button(const char *label)
{
    const ImGuiStyle &st = ImGui::GetStyle();
    return -(ImGui::CalcTextSize(label).x + st.FramePadding.x * 2.0f + st.ItemSpacing.x);
}

/* a stream leaf's layers: one row each at the level the game mixes it at, every row playable on its
 * own (a Double Agent MultiTrack's also as one mix) */
static void edit_done(int rc, const char *what, int keep_bank, uint32_t keep_res);
static void stem_cache_clear(void);
static void draw_layers(const DareNode &d)
{
    const int nl = m_layers(g_target), rows = nl > d.layers ? nl : d.layers;
    const bool da = da_mt(d);
    if (cat_begin("MultiTrack")) {
        prop_text("Name", "%s", d.name ? d.name : "-");
        prop_text("Id", "0x%08x", d.id);
        prop_text("Source", "%s", (d.source && strcmp(d.source, "-")) ? d.source : "-");
        if (da && nl <= 0) prop_text("Music", "Missing: put the level's mus_*.SS2 next to the container");
        else if (rows <= 0) prop_text("Music", "Missing");
        else prop_text("Tracks", "%d", rows);
        const DmRes *rt = g_proj ? res_of(g_target) : NULL;
        if (da && rt) {
            static float tdb; static int tedit = -1;
            if (tedit != g_target) { tdb = (float)(int32_t)dm_rd(rt->rec, 0x14) / 65536.0f; tedit = g_target; }
            prop_row("Track Level");
            db_slider("##trk", &tdb, -60.0f, 12.0f);
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                const int bt = dv_bank_of(g_view, g_target); const uint32_t ut = res_uid_of(g_target);
                edit_done(op_set_volume(g_proj, bt, ut, (int32_t)(db_q(tdb) * 65536.0f)), "MultiTrack level set.", bt, ut);
            }
        }
        if (da && nl > 0) {
            const bool mixing = g_pcm && g_pcm_node == g_target && g_pcm_layer == LAYER_MIX && redare_audio_playing();
            prop_row("Mix");
            if (ImGui::SmallButton(mixing ? "Stop" : "Play")) {
                if (mixing) redare_audio_stop();
                else { if (g_pcm_layer == LAYER_MIX) drop_clip(); play_layer(g_target, LAYER_MIX); }
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("The ticked tracks together, each at its level.");
        }
        cat_end();
    }
    if (rows <= 0 || (da && nl <= 0) || !cat_begin("Tracks")) return;
    for (int k = 0; k < rows && k < (da ? 4 : 3); k++) {
        const bool playing = g_pcm && g_pcm_node == g_target && g_pcm_layer == k && redare_audio_playing();
        char nm[16]; snprintf(nm, sizeof nm, "Track %d", k);
        ImGui::PushID(k);
        prop_row(nm);
        if (da) {
            if (ImGui::Checkbox("##mix", &g_mix_on[k]) && g_pcm_layer == LAYER_MIX && g_pcm_node == g_target) {
                bool was = redare_audio_playing(); drop_clip(); if (was) play_layer(g_target, LAYER_MIX); }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keep this track in the mix.");
            ImGui::SameLine();
        }
        if (k < d.layers && g_view) {
            static float db[4]; static int editing = -1;
            if (editing != g_target) { for (int j = 0; j < 4; j++) db[j] = (float)d.layer_vol[j] / 65536.0f; editing = g_target; }
            ImGui::SetNextItemWidth(k < nl ? less_button("Stop") : -FLT_MIN);
            db_slider("##track", &db[k], -60.0f, 12.0f);
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                int bi2 = dv_bank_of(g_view, g_target), nseg = 0; uint32_t ru = res_uid_of(g_target);
                int rc = op_set_stream_vol(g_proj, bi2, ru, k, (int32_t)(db_q(db[k]) * 65536.0f), &nseg);
                char what[96];
                if (da) snprintf(what, sizeof what, "Track %d level set.", k);
                else    snprintf(what, sizeof what, "Track %d level set on %d segment%s.", k, nseg, nseg == 1 ? "" : "s");
                if (da && g_pcm_layer == LAYER_MIX) drop_clip();   /* the mix carries the old level */
                edit_done(rc, what, bi2, ru);
            }
        }
        else if (k < d.layers) { ImGui::AlignTextToFramePadding(); ImGui::Text("%+.2f dB", (double)d.layer_vol[k] / 65536.0); }
        else                   { ImGui::AlignTextToFramePadding(); ImGui::TextDisabled("No level"); }
        ImGui::SameLine();
        if (k < nl) { if (ImGui::SmallButton(playing ? "Stop" : "Play")) { if (playing) redare_audio_stop(); else play_layer(g_target, k); } }
        else ImGui::TextDisabled("Not in the container");
        ImGui::PopID();
    }
    cat_end();
}

static void set_title(void)
{
    char t[1200];
    if (m_open() && g_path[0]) snprintf(t, sizeof t, "reDARE v%s  -  %s%s", REDARE_VERSION, g_path,
                                        (g_proj && dp_dirty(g_proj)) ? " *" : "");
    else                       snprintf(t, sizeof t, "reDARE v%s", REDARE_VERSION);
    redare_set_title(t);
}

static void close_tree(void)
{
    stem_cache_clear();
    drop_clip();
    if (g_tree) dare_tree_close(g_tree);
    if (g_view) dv_close(g_view);
    if (g_proj) dp_close(g_proj);
    g_donor = NULL;
    dare_s3_free(&g_s3);
    g_s3_bank = g_groot = -1; g_recs3.clear(); g_recleaf.clear(); g_recnode.clear(); g_gn.clear(); g_gl.clear();
    g_tree = NULL; g_proj = NULL; g_view = NULL; g_scope = g_target = -1; g_rows.clear(); g_kidbuf.clear();
    set_title();
}

/* an open, close or quit asked for while the project has unsaved edits waits for unsaved_draw */
enum { UNSAVED_NONE, UNSAVED_OPEN, UNSAVED_CLOSE, UNSAVED_QUIT };
static int  g_unsaved_then = UNSAVED_NONE;
static bool g_unsaved_go, g_quit;
static char g_unsaved_path[1024];
static bool unsaved_ok(int then)
{
    if (!g_proj || !dp_dirty(g_proj) || g_unsaved_go) return true;
    g_unsaved_then = then;
    popup_request("Unsaved Changes");
    return false;
}

/* in an install, a container under its Sounds folder takes the install's names; anything else reads
 * the .uax beside it */
static const char* names_for(const char *path)
{
    if (!g_game) return g_uax[0] ? g_uax : NULL;
    size_t L = strlen(g_sounds);
    return (!strncasecmp(path, g_sounds, L) && (path[L] == '\\' || path[L] == '/')) ? g_uax : NULL;
}
static bool proj_editable(void) { return !g_game || (g_proj && M()->dialect == (g_game == GAME_SCCT ? DM_SCCT : DM_SC1)); }

static void open_tree(void)
{
    init_once();
    if (!unsaved_ok(UNSAVED_OPEN)) {
        snprintf(g_unsaved_path, sizeof g_unsaved_path, "%s", g_path);
        snprintf(g_path, sizeof g_path, "%s", dp_path(g_proj));
        return;
    }
    close_tree();
    /* the log is the whole session's, so an error stays readable after whatever came next; an open
     * is marked in it instead of clearing it */
    {   char ts[16] = ""; time_t now = time(NULL); struct tm *lt = localtime(&now);
        if (lt) strftime(ts, sizeof ts, "%H:%M:%S", lt);
        dare_log(DARE_LOG_INFO, "---- %s  opened %s\n", ts, g_path); }
    g_status[0] = 0;
    /* a .redare is a project; anything else is a binary or a folder of them */
    size_t pl = strlen(g_path);
    char err[600] = "";
    if (pl > 7 && !strcasecmp(g_path + pl - 7, ".redare")) {
        g_proj = dp_open(g_path, err, sizeof err);
        /* a project of this install's game takes its names from the install, wherever it was made */
        if (g_proj && g_game && proj_editable() && dp_reload_symbols(g_proj, g_uax))
            dare_log(DARE_LOG_ERR, "the install's names could not be read: %s\n", dp_error(g_proj));
        if (g_proj) g_view = dv_open(g_proj); }
    else g_tree = dare_tree_open(g_path, names_for(g_path));
    if (!m_open()) { set_status_err("Couldn't open %.400s%s%.150s", g_path, err[0] ? ": " : "", err); return; }
    set_status("Opened %s.", g_path);
    set_scope(0);
    recent_push(g_path);
    save_prefs();
    set_title();
    if (g_out_auto || !g_out[0]) {
        DareNode r;
        char dir[1024]; snprintf(dir, sizeof dir, "%s", g_path);
        char sep = strchr(g_path, '\\') ? '\\' : '/';
        if (g_proj || m_get(0, &r) || r.kind != DN_FOLDER) {
            char *s = strrchr(dir, '\\'), *s2 = strrchr(dir, '/');
            if (s2 > s) s = s2;
            if (s) *s = 0; else snprintf(dir, sizeof dir, ".");
        }
        snprintf(g_out, sizeof g_out, "%.1000s%c_extract", dir, sep);
        g_out_auto = true;
    }
}

static void set_volume(int pct)
{
    g_volume = pct < 0 ? 0 : (pct > 100 ? 100 : pct);
    redare_audio_volume((float)g_volume * (float)g_volume / 10000.0f);
    save_prefs();
}
/* a browser's zoom steps; ImGui 1.92 rasterizes each font size on demand, so a step costs nothing */
static void set_zoom(int pct)
{
    g_zoom = pct;
    ImGui::GetStyle().FontScaleMain = (float)g_zoom / 100.0f;
    save_prefs();
}
static void step_zoom(int dir)
{
    static const int Z[] = { 67, 75, 80, 90, 100, 110, 125, 150, 175, 200, 250 };
    const int n = (int)(sizeof Z / sizeof Z[0]);
    if (dir > 0) { for (int i = 0; i < n; i++) if (Z[i] > g_zoom) { set_zoom(Z[i]); return; } }
    else         { for (int i = n - 1; i >= 0; i--) if (Z[i] < g_zoom) { set_zoom(Z[i]); return; } }
}

/* step the selection through the table, the way a file browser's arrow keys do: Up / Down only select
 * (the properties follow, the clip playing goes on), Ctrl+Left / Right audition each row too */
static bool g_list_focus;                  /* the list had the keyboard last frame */
static void step_row(int dir, bool play)
{
    if (g_rows.Size <= 0) return;
    int at = -1;
    for (int i = 0; i < g_rows.Size; i++) if (g_rows[i] == g_target) { at = i; break; }
    at = (at < 0) ? (dir > 0 ? 0 : g_rows.Size - 1) : at + dir;
    if (at < 0) at = 0;
    if (at >= g_rows.Size) at = g_rows.Size - 1;
    g_target = g_rows[at];
    if (play) g_play_req = g_target;
    g_scroll_to = g_target;
}

/* Windows-style hold-to-repeat: ImGui's IsKeyPressed starts repeating after only 0.275 s */
static const float KEY_DELAY = 0.5f, KEY_RATE = 0.08f;
static bool held(ImGuiKey k) { return ImGui::GetKeyPressedAmount(k, KEY_DELAY, KEY_RATE) > 0; }

/* ImGui owns the keyboard while a text field has it, and Space activates whatever nav has focused,
 * so both have to be out of the way before any of this fires */
static void doc_save(void);
static void doc_undo(void);
static void doc_redo(void);
static void open_dialog(void);
static void export_dialog(void);
static bool can_build(void);
static void build_all(void);
static void sync_level(void);
static bool can_author(void);
static void entities_open(int bank_node);
static void theme_open(int bank_node, const char *pkg = NULL);
static void pick_open(int n);
static void donor_begin(int bank_node);
static void move_begin(int n);
static void donor_op_begin(int op, int n);
static void import_wav(int group_node);
static void new_pool(int leaf, uint32_t etype);
static void addbank_begin(void);
static void donor_begin_mode(int bank_node, int mode);
static void import_wav_into(int n);
static void project_title(const char *path, char *out, int cap);
static void group_label(const DareNode *d, char *out, int cap);
static void pkgfromuax_begin(int bank_node);
static void import_sounds_begin(int node, const char *pkg);
static void popup_request(const char *name);
static void rename_begin(int bank_node);
static void newbank_begin(void);
static void stop_begin(int bank_node);
static void cue_add_begin(int bank_node);
static void surfaces_begin(int bank_node);
static int ls0_name(const char *s)              /* the leaf streams from a .LS0 (a dialogue line) */
{ size_t L = s ? strlen(s) : 0; return L > 4 && !strcasecmp(s + L - 4, ".ls0"); }
static void dn_pick_clear(void);          /* the import basket, defined with the dialog's state */
static int inline_apply(void);

static void keyboard(void)
{
    ImGuiIO &io = ImGui::GetIO();
    /* in the list the arrows move the selection; ImGui's own keyboard nav would move a second cursor */
    if (g_list_focus) io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard; else io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    if (io.WantTextInput || ImGui::IsAnyItemActive()) return;

    if (io.KeyCtrl) {
        if (ImGui::IsKeyPressed(ImGuiKey_O, false) && g_job_kind == JOB_NONE) open_dialog();
        if (held(ImGuiKey_Equal) || held(ImGuiKey_KeypadAdd))      step_zoom(1);
        if (held(ImGuiKey_Minus) || held(ImGuiKey_KeypadSubtract)) step_zoom(-1);
        if (ImGui::IsKeyPressed(ImGuiKey_0, false) || ImGui::IsKeyPressed(ImGuiKey_Keypad0, false)) set_zoom(100);
        if (g_proj) {
            if (ImGui::IsKeyPressed(ImGuiKey_S, false)) doc_save();
            if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) doc_undo();
            if (ImGui::IsKeyPressed(ImGuiKey_Y, false)) doc_redo();
            if (ImGui::IsKeyPressed(ImGuiKey_E, false) && can_author()) export_dialog();
            if (ImGui::IsKeyPressed(ImGuiKey_B, false) && can_build()) build_all();
        }
        if (held(ImGuiKey_UpArrow))    set_volume(g_volume + 5);
        if (held(ImGuiKey_DownArrow))  set_volume(g_volume - 5);
        if (held(ImGuiKey_LeftArrow))  step_row(-1, true);
        if (held(ImGuiKey_RightArrow)) step_row(1, true);
        return;
    }
    if (g_list_focus) {
        if (held(ImGuiKey_UpArrow))   step_row(-1, false);
        if (held(ImGuiKey_DownArrow)) step_row(1, false);
    }
    /* Space plays the selection, or stops what is playing */
    if (held(ImGuiKey_Space)) {
        if (redare_audio_playing())  redare_audio_stop();
        else if (g_target >= 0)      g_play_req = g_target;
        else if (g_pcm)              play_leaf(g_pcm_node);   /* so the transport applies the level too */
    }
}

void redare_browser_open(const char *path, const char *uax_dir)
{
    if (!path || !*path) return;
    init_once();                    /* load first, so a command-line path still wins */
    snprintf(g_path, sizeof g_path, "%s", path);
    if (uax_dir) snprintf(g_uax, sizeof g_uax, "%s", uax_dir);
    open_tree();
}

void redare_browser_home(const char *exe_dir)
{
    if (!exe_dir || !*exe_dir) return;
    snprintf(g_ini, sizeof g_ini, "%s\\reDARE.ini", exe_dir);
    static const struct { const char *exe, *sounds; int game; } G[] = {
        { "SplinterCell.exe",  "Sounds",       GAME_SC1  },
        { "SplinterCell2.exe", "Data\\Sounds", GAME_SCPT },
        { "SplinterCell3.exe", "Data\\Sounds", GAME_SCCT } };
    char root[1024]; snprintf(root, sizeof root, "%s", exe_dir);
    { char *s = strrchr(root, '\\'), *s2 = strrchr(root, '/'); if (s2 > s) s = s2; if (s) *s = 0; }
    for (int i = 0; i < 3 && !g_game; i++) {
        char p[1100]; snprintf(p, sizeof p, "%s\\%s", exe_dir, G[i].exe);
        FILE *f = fopen(p, "rb"); if (!f) continue; fclose(f);
        g_game = G[i].game; snprintf(g_sounds, sizeof g_sounds, "%.1000s\\%s", root, G[i].sounds);
    }
    if (g_game) {
        snprintf(g_uax, sizeof g_uax, "%s", g_sounds);
        op_set_edit_dialects(g_game == GAME_SCCT ? 1 << DM_SCCT : 1 << DM_SC1);
    }
    ImGui::GetIO().IniFilename = g_ini;
    init_once();
}

static void queue_extract(int n, const char *dir)      /* dir NULL: the extract folder */
{
    DareNode d;
    if (!g_tree || n < 0 || m_get(n, &d)) return;
    const char *dst = dir ? dir : g_out;
    if (!dst[0]) { set_status("Pick a folder with Extract To... first."); return; }
    g_pending = n;
    snprintf(g_pending_dir, sizeof g_pending_dir, "%s", dst);
    char gl[96]; group_label(&d, gl, sizeof gl);
    set_status("Extracting %s...", gl);
}

/* File > Extract To...: the folder picked becomes the extract folder */
static void extract_to(int n)
{
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", g_out);
    if (!redare_pick_folder(dir, (int)sizeof dir)) return;
    snprintf(g_out, sizeof g_out, "%s", dir); g_out_auto = false;
    save_prefs();
    queue_extract(n, NULL);
}


static void path_split(const char *path, char *dir, size_t dcap, char *base, size_t bcap)
{
    const char *a = strrchr(path, '\\'), *b = strrchr(path, '/');
    const char *cut = b > a ? b : a;
    if (cut) { size_t n = (size_t)(cut - path); if (n >= dcap) n = dcap - 1; memcpy(dir, path, n); dir[n] = 0; }
    else       snprintf(dir, dcap, ".");
    snprintf(base, bcap, "%s", cut ? cut + 1 : path);
}
static bool is_dir(const char *p)
{
    struct stat st;
    return p && *p && !stat(p, &st) && (st.st_mode & S_IFDIR);
}
/* the same file under two spellings */
static bool same_path(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a == '/' ? '\\' : *a, y = *b == '/' ? '\\' : *b;
        if ((x | 32) != (y | 32)) return false;
    }
    return *a == *b;
}

/* the project's UAX folder: the only folder its symbols are read from, so the only one an export can
 * be written into and still be resolvable by name. Shared by the cue and dialogue-import popups. */
static const char* proj_uaxdir(void) { return g_proj && *dp_uax_dir(g_proj) ? dp_uax_dir(g_proj) : g_uax; }

/* worker thread: check over the written container, and whether it came out as its source. It reads
 * its own copies of the paths and writes its own result; the log goes through log_sink's queue. */
static void job_stage(const char *what)
{
    std::lock_guard<std::mutex> lk(g_jobmx);
    snprintf(g_job_stage, sizeof g_job_stage, "%s", what);
}
static int files_same(const char *a, const char *b)
{
    FILE *x = fopen(a, "rb"), *y = fopen(b, "rb"); int same = x && y;
    static char bx[1 << 16], by[1 << 16];
    while (same) { size_t na = fread(bx, 1, sizeof bx, x), nb = fread(by, 1, sizeof by, y);
        if (na != nb || memcmp(bx, by, na)) same = 0; if (!na) break; }
    if (x) fclose(x); if (y) fclose(y);
    return same;
}
static void job_main(void)
{
    job_stage("check");
    g_job_rc = dare_maps_check(g_job_out, g_job_uax[0] ? g_job_uax : NULL);
    g_job_warn = dare_maps_check_warnings();
    job_stage("compare");
    g_job_same = g_job_src[0] ? files_same(g_job_out, g_job_src) : 0;
    g_job_running = 0;
}

/* a container a project can be made of: SC1's own, which the model reads and writes back */
static bool can_make_project(void)
{
    if (!g_tree || g_job_kind != JOB_NONE) return false;
    DareNode r;
    if (m_get(0, &r) || r.kind != DN_ARCHIVE) return false;
    size_t L = strlen(g_path);
    if (L < 4) return false;
    const char *ext = g_path + L - 4;
    return (!strncasecmp(ext, ".SM", 3) || !strncasecmp(ext, ".LM", 3)) && (!g_game || names_for(g_path));
}
static bool can_author(void) { return g_proj && g_job_kind == JOB_NONE; }

static int export_to(const char *out)
{
    if (!g_proj) { set_status("Open a project first."); return 1; }
    if (g_job_kind != JOB_NONE) { set_status("The last export is still being checked."); return 1; }
    if (!out || !*out) return 1;
    if (same_path(out, dp_source_path(g_proj))) { set_status_err("Export can't overwrite the container the project was made from."); return 1; }
    if (dp_export(g_proj, out)) { set_status_err("Export failed: %s", dp_error(g_proj)); return 1; }
    if (dp_export_files(g_proj) > 0)
        dare_log(DARE_LOG_INFO, "Also wrote %d stream file%s. Copy %s to the game folder with the container.\n",
                 dp_export_files(g_proj), dp_export_files(g_proj) == 1 ? "" : "s", dp_export_files(g_proj) == 1 ? "it" : "them");
    snprintf(g_job_src, sizeof g_job_src, "%s", dp_source_path(g_proj));
    snprintf(g_job_uax, sizeof g_job_uax, "%s", proj_uaxdir());
    snprintf(g_job_out, sizeof g_job_out, "%s", out);
    { char d[8]; path_split(out, d, sizeof d, g_job_name, sizeof g_job_name); }
    g_job_rc = 0; g_job_warn = 0; g_job_same = 0;
    { std::lock_guard<std::mutex> lk(g_jobmx); g_job_stage[0] = 0; g_job_result[0] = 0; }
    g_job_kind = JOB_CHECK;
    g_job_t0 = ImGui::GetTime();
    g_job_running = 1;
    g_job = std::thread(job_main);
    set_status("%s written. Checking...", g_job_name);
    return 0;
}

/* UI thread, once per frame: collect a finished check into the status line */
static void job_poll(void)
{
    if (g_job_kind == JOB_NONE || g_job_running) return;
    if (g_job.joinable()) g_job.join();
    log_drain();                                /* the tail, including the RESULT line */
    char result[512];
    { std::lock_guard<std::mutex> lk(g_jobmx); snprintf(result, sizeof result, "%s", g_job_result); }
    char warn[64] = "";
    if (g_job_warn && !result[0]) snprintf(warn, sizeof warn, ", %ld warning%s", g_job_warn, g_job_warn == 1 ? "" : "s");
    (g_job_rc ? set_status_err : set_status)("%s exported. Check: %s%s.%s", g_job_name,
             result[0] ? result : (g_job_rc == 0 ? "clean" : "failed"), warn, g_job_same ? " Identical to the source." : "");
    g_job_kind = JOB_NONE;
}

/* Export... keeps the source's file name: the game only loads MAPS.SM0 / MAPS.LM0 under those names */
static void export_dialog(void)
{
    if (!g_proj) return;
    char dir[1024], base[256], seed[1024];
    path_split(dp_source_path(g_proj), dir, sizeof dir, base, sizeof base);
    if (!base[0]) snprintf(base, sizeof base, "%s", dp_source_name(g_proj));
    if (g_export_to[0]) { char b2[256]; path_split(g_export_to, dir, sizeof dir, b2, sizeof b2); }
    else if (is_dir(g_out)) snprintf(dir, sizeof dir, "%s", g_out);
    char sep = strchr(dir, '\\') ? '\\' : '/';
    snprintf(seed, sizeof seed, "%.760s%c%.255s", dir, sep, base);
    if (!redare_pick_save(seed, (int)sizeof seed)) return;
    snprintf(g_export_to, sizeof g_export_to, "%s", seed);
    save_prefs();
    export_to(seed);
}

/* the level a project belongs to: Sounds\<Map>, for MAPS.SM0.redare there or English\MAPS.LM0.redare
 * under it. Build All writes over the containers the game loads, which Export... never does. */
/* a map's dialogue languages: the folder the game reads (Ubisoft's French-made "Italien" kept) and the name shown.
 * Chaos Theory's are its language codes; org (original voices) falls back to int in game, so a custom map skips it. */
static const struct { const char *folder, *label; } LANGS_SC1[5] = {
    { "English", "English" }, { "French", "French" }, { "German", "German" }, { "Italien", "Italian" }, { "Spanish", "Spanish" } },
    LANGS_CT[5] = { { "int", "English" }, { "fra", "French" }, { "deu", "German" }, { "ita", "Italian" }, { "esp", "Spanish" } };
#define LANGS (g_game == GAME_SCCT ? LANGS_CT : LANGS_SC1)
static int lang_of_folder(const char *f) { for (int i = 0; i < 5; i++) if (!strcasecmp(f, LANGS[i].folder)) return i; return -1; }
static bool level_dir_of(const DareProj *p, char *out, size_t cap)
{
    if (!p || g_game == GAME_NONE) return false;
    char dir[1024], base[256];
    path_split(dp_path(p), dir, sizeof dir, base, sizeof base);
    const bool lm0 = !strcasecmp(base, "MAPS.LM0.redare");
    if (!lm0 && strcasecmp(base, "MAPS.SM0.redare")) return false;
    if (lm0) {
        char up[1024], lang[256]; path_split(dir, up, sizeof up, lang, sizeof lang);
        if (lang_of_folder(lang) < 0) return false;
        snprintf(dir, sizeof dir, "%s", up);
    }
    char sounds[1024], map[256];
    path_split(dir, sounds, sizeof sounds, map, sizeof map);
    if (!map[0] || !same_path(sounds, g_sounds)) return false;
    snprintf(out, cap, "%s", dir);
    return true;
}
static bool can_build(void) { char d[1024]; return can_author() && level_dir_of(g_proj, d, sizeof d); }

/* the tree's Sounds / Dialogue switch between a level's two projects; a side with a container but no project
 * gets one */
static int group_node_of(int bank, uint32_t pkg);
static int dm_bank_named(const DmModel *m, const char *name);
static char     g_lv_keep_bank[2][64];      /* per side: the package being listed when it was left */
static uint32_t g_lv_keep_pkg[2];
static int      g_lv_want = -1;             /* the side being opened, until it is the open project */
static char     g_lv_want_path[1100];
static int      g_lv_lang;                  /* the language the Dialogue side opens, LANGS index */
/* which side the open project is (0 Sounds, 1 Dialogue), and its language */
static int level_side(int *lang)
{
    char dir[1024], base[256], up[1024], lf[256];
    path_split(dp_path(g_proj), dir, sizeof dir, base, sizeof base);
    if (strcasecmp(base, "MAPS.LM0.redare")) { if (lang) *lang = -1; return 0; }
    path_split(dir, up, sizeof up, lf, sizeof lf);
    if (lang) *lang = lang_of_folder(lf);
    return 1;
}
static void level_switch(int to, int lang)  /* to: 0 Sounds, 1 Dialogue in LANGS[lang] */
{
    char dir[1024]; if (!g_proj || !level_dir_of(g_proj, dir, sizeof dir)) return;
    {   int cl = -1; const int from = level_side(&cl);
        if (from == to && (!to || cl == lang)) return;
        DareNode s; g_lv_keep_bank[from][0] = 0;
        if (g_scope >= 0 && !m_get(g_scope, &s) && s.kind == DN_GROUP) {
            snprintf(g_lv_keep_bank[from], sizeof g_lv_keep_bank[from], "%s", bank_name_ix(bank_index_of_node(g_scope)));
            g_lv_keep_pkg[from] = s.pkg; } }
    const char sep = strchr(dir, '\\') ? '\\' : '/';
    char box[1100];
    if (to) snprintf(box, sizeof box, "%.1000s%c%s%cMAPS.LM0", dir, sep, LANGS[lang].folder, sep);
    else    snprintf(box, sizeof box, "%.1000s%cMAPS.SM0", dir, sep);
    /* a language the map lacks starts as its English dialogue, to re-record */
    if (to && lang > 0) {
        FILE *f = fopen(box, "rb");
        if (f) fclose(f);
        else if (op_make_language(dir, LANGS[lang].folder)) { set_status_err("%s not made: %s", LANGS[lang].label, op_error()); return; }
        else dare_log(DARE_LOG_INFO, "%s dialogue made from English: %s\n", LANGS[lang].label, box);
    }
    if (to) g_lv_lang = lang;
    snprintf(g_lv_want_path, sizeof g_lv_want_path, "%.1090s.redare", box);
    { FILE *f = fopen(box, "rb");
      if (!f) { if (to) set_status_err("This map has no %s\\MAPS.LM0. Make it with File > New Map Container.", LANGS[lang].folder);
                else set_status_err("This map has no MAPS.SM0. Make it with File > New Map Container."); return; }
      fclose(f); }
    g_lv_want = to;
    FILE *pf = fopen(g_lv_want_path, "rb");
    if (pf) fclose(pf);
    else {   /* made first, so the open below asks about unsaved edits the same way either way */
        char err[600] = "";
        DareProj *np = op_new_project(box, names_for(box), g_lv_want_path, NULL, err, sizeof err);
        if (!np) { g_lv_want = -1; set_status_err("Couldn't make the project: %s", err); return; }
        dp_close(np);
    }
    snprintf(g_path, sizeof g_path, "%s", g_lv_want_path); open_tree();
}
static void level_tabs(void)
{
    char dir[1024]; if (!g_proj || !level_dir_of(g_proj, dir, sizeof dir)) return;
    const char *mine = dp_path(g_proj);
    int cl = -1; const int cur = level_side(&cl);
    if (cur && cl >= 0) g_lv_lang = cl;
    /* the side just opened lists the package it was left on */
    if (g_lv_want == cur && same_path(mine, g_lv_want_path)) {
        g_lv_want = -1;
        if (g_lv_keep_bank[cur][0]) {
            const int b = dm_bank_named(M(), g_lv_keep_bank[cur]);
            const int g = b >= 0 ? group_node_of(b, g_lv_keep_pkg[cur]) : -1;
            if (g >= 0) set_scope(g); }
    }
    static const char *const T[2] = { "Sounds", "Dialogue" };
    const float w = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    for (int i = 0; i < 2; i++) {
        if (i) ImGui::SameLine();
        if (ImGui::Selectable(T[i], i == cur, 0, ImVec2(w, 0.0f)) && i != cur) level_switch(i, g_lv_lang);
    }
    /* Dialogue: the language, a missing one offered as a copy of English */
    if (cur) {
        const char sep = strchr(dir, '\\') ? '\\' : '/';
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##lang", LANGS[g_lv_lang].label)) {
            for (int i = 0; i < 5; i++) {
                char box[1100]; snprintf(box, sizeof box, "%.1000s%c%s%cMAPS.LM0", dir, sep, LANGS[i].folder, sep);
                FILE *f = fopen(box, "rb"); const bool have = f != NULL; if (f) fclose(f);
                char lb[64]; snprintf(lb, sizeof lb, have || !i ? "%s" : "%s (make from English)", LANGS[i].label);
                if (ImGui::Selectable(lb, i == g_lv_lang) && i != g_lv_lang) level_switch(1, i);
            }
            ImGui::EndCombo();
        }
    }
    ImGui::Separator();
}
static DareBuildReport g_build;
static void build_all(void)
{
    char dir[1024];
    if (!can_author() || !level_dir_of(g_proj, dir, sizeof dir)) return;
    const int rc = op_build_level(dir, g_sounds, g_proj, &g_build);
    set_title();
    if (rc)                    set_status_err("Build All failed: see the report.");
    else if (g_build.warnings) set_status("Built, with %d warning%s.", g_build.warnings, g_build.warnings == 1 ? "" : "s");
    else                       set_status("Built.");
    popup_request("Level Report");
}
/* the open project's model changes under the tree, so the view is rebuilt from it */
static void sync_level(void)
{
    char dir[1024];
    if (!can_author() || !level_dir_of(g_proj, dir, sizeof dir)) return;
    const int rc = op_sync_level(dir, g_sounds, g_proj, &g_build);
    set_title();
    open_tree();
    if (rc) set_status_err("Sync failed: see the report.");
    else    set_status("Sync complete.");
    popup_request("Level Report");
}

/* a project made of the open container -- all its banks, or the comma-separated set in keep -- and
 * opened. What setting it up took is not history to undo. */
static int make_project(const char *src, const char *keep, const char *path)
{
    char err[600] = "";
    DareProj *p = op_new_project(src, names_for(src), path, keep, err, sizeof err);
    if (!p) { set_status_err("Couldn't make the project: %s", err); return 1; }
    int nb = dp_model(p)->nb;
    dp_close(p);
    snprintf(g_project_to, sizeof g_project_to, "%s", path); save_prefs();
    snprintf(g_path, sizeof g_path, "%s", path);
    open_tree();
    if (m_open() && same_path(g_path, path)) set_status("Project made with %d sound map%s.", nb, nb == 1 ? "" : "s");
    return m_open() ? 0 : 1;
}
/* Save as project...: the open project to another file, or the open container (all of it, or the
 * banks in keep) as a new project -- by default beside it, named after it or after the one bank */
static void project_dialog(const char *keep)
{
    char path[1100];
    if (g_proj) snprintf(path, sizeof path, "%s", dp_path(g_proj));
    else {
        char d[1024], b[256]; path_split(g_path, d, sizeof d, b, sizeof b);
        char sep = strchr(d, '\\') ? '\\' : '/';
        if (keep && *keep && !strchr(keep, ',')) snprintf(path, sizeof path, "%.900s%c%.60s.redare", d, sep, keep);
        else                                     snprintf(path, sizeof path, "%.1000s.redare", g_path);
    }
    if (!redare_pick_save_project(path, (int)sizeof path)) return;
    size_t L = strlen(path); if (L < 7 || strcasecmp(path + L - 7, ".redare")) snprintf(path + L, sizeof path - L, ".redare");
    if (g_proj) {
        if (dp_save_as(g_proj, path)) { set_status_err("Save As failed: %s", dp_error(g_proj)); return; }
        snprintf(g_path, sizeof g_path, "%s", path); snprintf(g_project_to, sizeof g_project_to, "%s", path);
        recent_push(path); save_prefs(); set_title();
        set_status("Saved as %s.", path);
        return;
    }
    char src[1024]; snprintf(src, sizeof src, "%s", g_path);
    make_project(src, keep, path);
}

static void doc_save(void)
{
    if (!g_proj) return;
    if (!dp_dirty(g_proj)) { set_status("Nothing to save."); return; }
    if (dp_save(g_proj)) set_status_err("Save failed: %s", dp_error(g_proj));
    else                 set_status("Saved.");
    set_title();
}
/* the node table is rebuilt whole after an undo, so the ids on screen may name other nodes */
static void doc_after_change(void)
{
    stem_cache_clear();
    set_scope(g_scope >= 0 ? 0 : -1);
    g_s3_bank = -1;
    set_title();
}
static void doc_undo(void)
{
    if (!g_proj || !dp_can_undo(g_proj)) return;
    char lbl[120]; snprintf(lbl, sizeof lbl, "%s", dp_undo_label(g_proj));
    if (!dp_undo(g_proj)) { doc_after_change(); set_status("Undo %s.", lbl); }
}
static void doc_redo(void)
{
    if (!g_proj || !dp_can_redo(g_proj)) return;
    char lbl[120]; snprintf(lbl, sizeof lbl, "%s", dp_redo_label(g_proj));
    if (!dp_redo(g_proj)) { doc_after_change(); set_status("Redo %s.", lbl); }
}
/* File > Open...: a container or a project, from one picker */
static void open_dialog(void)
{
    char path[1024];
    /* the trailing separator makes the seed a folder, not a file named Sounds */
    if (g_path[0] || g_project_to[0]) snprintf(path, sizeof path, "%s", g_path[0] ? g_path : g_project_to);
    else if (g_sounds[0])             snprintf(path, sizeof path, "%.1000s\\", g_sounds);
    else                              path[0] = 0;
    if (!redare_pick_open(path, (int)sizeof path)) return;
    snprintf(g_path, sizeof g_path, "%s", path);
    open_tree();
}

/* the donor container a donor dialog reads, loaded once and kept */
static void donor_ready(void);
static bool donor_load(const char *path)
{
    g_donor = op_donor(path);
    if (!g_donor) { set_status_err("%s", op_error()); return false; }
    snprintf(g_donor_path, sizeof g_donor_path, "%s", path);
    donor_ready();
    return true;
}
static int dm_bank_named(const DmModel *m, const char *name) { if (!m) return -1; for (int i = 0; i < m->nb; i++) if (!strcasecmp(m->b[i].name, name)) return i; return -1; }

/* a new container: a map's empty bank beside the fix bank -- the install's own (from MAPS.SM0 one
 * folder up) or an empty one -- written into dir, checked, and opened as a project beside it */
/* a Chaos Theory install mints its own containers: the map's bank alone, and the LM0 under int\ */
static int nb_ct(void) { return g_game == GAME_SCCT; }
static const char *nb_lang(void) { return nb_ct() ? "int" : "English"; }
static int mint_container(const char *name, int lm0, int fix, const char *dir)
{
    char out[1400];
    if (op_mint_map(name, lm0, fix, nb_ct(), dir, out, (int)sizeof out)) { set_status_err("Couldn't create the container: %s", op_error()); return 1; }
    char path[1500]; snprintf(path, sizeof path, "%s.redare", out);
    if (make_project(out, NULL, path)) return 1;
    set_status("%s created.", name);
    return 0;
}
static bool file_is(const char *p)
{
    struct stat st;
    return p && *p && !stat(p, &st) && (st.st_mode & S_IFREG);
}
/* a playable level needs English\MAPS.LM0 and MAPS.SM0; the sound map takes every surface before its first write,
 * so the container the game loads already answers them */
static int mint_level(const char *name, int fix, int surfaces, const char *dir)
{
    const char sep = strchr(dir, '\\') ? '\\' : '/';
    char sm0[1400], lm0[1400], out[1400], path[1500], err[600] = "";
    snprintf(sm0, sizeof sm0, "%.1300s%cMAPS.SM0", dir, sep);
    snprintf(lm0, sizeof lm0, "%.1300s%c%s%cMAPS.LM0", dir, sep, nb_lang(), sep);
    if (!file_is(lm0)) {
        if (op_mint_map(name, 1, 0, nb_ct(), dir, out, (int)sizeof out)) { set_status_err("Couldn't create the dialogue container: %s", op_error()); return 1; }
        snprintf(path, sizeof path, "%s.redare", out);
        DareProj *p = op_new_project(out, names_for(out), path, NULL, err, sizeof err);
        if (!p) { set_status_err("Couldn't make the dialogue project: %s", err); return 1; }
        dp_close(p);
    }
    if (!file_is(sm0)) {
        if (op_mint_map(name, 0, fix, nb_ct(), dir, out, (int)sizeof out)) { set_status_err("Couldn't create the sound container: %s", op_error()); return 1; }
        snprintf(path, sizeof path, "%s.redare", out);
        DareProj *p = op_new_project(out, names_for(out), path, NULL, err, sizeof err);
        if (!p) { set_status_err("Couldn't make the sound project: %s", err); return 1; }
        if (surfaces) {
            const int b = dm_bank_named(dp_model(p), name);
            int nr = 0;
            if (b < 0 || op_surface_universal(p, b, NULL, &nr)) snprintf(err, sizeof err, "%s", b < 0 ? "the new container has no sound map of that name" : op_error());
            else if (dp_export(p, out) || dp_save(p)) snprintf(err, sizeof err, "%s", dp_error(p));
        }
        dp_close(p);
        if (err[0]) { set_status_err("%s was created without its surfaces: %s", name, err); return 1; }
    }
    snprintf(path, sizeof path, "%s.redare", sm0);
    snprintf(g_path, sizeof g_path, "%s", file_is(path) ? path : sm0);
    open_tree();
    if (m_open()) set_status("%s created: MAPS.SM0%s and %s\\MAPS.LM0.", name, surfaces ? " with every surface" : "", nb_lang());
    return m_open() ? 0 : 1;
}

/* the Splinter Cell icon's olive in place of the dark style's blue; fills under white text stay dark enough
 * for a 3:1 contrast */
static void olive_of(float v, float cap, float &s2, float &v2)
{
    if (v < 0.48f) { s2 = -1.0f; v2 = v * 0.808f; return; }   /* s2 < 0: scale the original */
    float t = (v - 0.48f) / 0.50f; if (t > 1.0f) t = 1.0f;
    v2 = 0.388f + 0.40f * t;
    if (cap > 0.0f && v2 > cap) { v2 = cap; t = (cap - 0.388f) / 0.40f; }
    s2 = 0.526f + (0.259f - 0.526f) * t;
}
void redare_browser_apply_theme(void)
{
    ImGuiStyle &style = ImGui::GetStyle();
    float cap[ImGuiCol_COUNT]; for (int i = 0; i < ImGuiCol_COUNT; i++) cap[i] = 0.0f;
    cap[ImGuiCol_ButtonHovered] = 0.58f; cap[ImGuiCol_ButtonActive] = 0.52f;
    cap[ImGuiCol_HeaderHovered] = 0.58f; cap[ImGuiCol_HeaderActive] = 0.55f;
    cap[ImGuiCol_TabHovered] = 0.58f;    cap[ImGuiCol_TabSelected] = 0.52f;  cap[ImGuiCol_TabDimmedSelected] = 0.52f;
    for (int i = 0; i < ImGuiCol_COUNT; i++) {
        ImVec4 &c = style.Colors[i]; float h, sv, v;
        ImGui::ColorConvertRGBtoHSV(c.x, c.y, c.z, h, sv, v);
        if (sv < 0.25f || h < 0.50f || h > 0.70f) continue;
        float s2, v2; olive_of(v, cap[i], s2, v2);
        if (s2 < 0.0f) s2 = sv * 0.789f;
        ImGui::ColorConvertHSVtoRGB(0.2238f, s2 > 1.0f ? 1.0f : s2, v2 > 1.0f ? 1.0f : v2, c.x, c.y, c.z);
    }
    style.Colors[ImGuiCol_PlotHistogram]        = ImVec4(0x84 / 255.0f, 0x99 / 255.0f, 0x58 / 255.0f, 1.0f);   /* #849958 */
    style.Colors[ImGuiCol_PlotHistogramHovered] = ImVec4(0x95 / 255.0f, 0xAA / 255.0f, 0x6A / 255.0f, 1.0f);   /* #95AA6A */
    style.Colors[ImGuiCol_PopupBg].w = 1.0f;
    style.FrameRounding = style.GrabRounding = style.PopupRounding = style.TabRounding = 2.0f;
    style.FramePadding = ImVec2(6.0f, 4.0f);
    style.ItemSpacing = ImVec2(8.0f, 5.0f);
    style.ScrollbarSize = 12.0f;
    /* the system's UI font, as an editor of the era used; ImGui's own bitmap font where it is missing */
    static const char *const ui_fonts[] = { "C:\\Windows\\Fonts\\segoeui.ttf", "C:\\Windows\\Fonts\\tahoma.ttf" };
    for (const char *f : ui_fonts) {
        FILE *t = fopen(f, "rb"); if (!t) continue; fclose(t);
        if (ImGui::GetIO().Fonts->AddFontFromFileTTF(f, 15.0f)) { style.FontSizeBase = 15.0f; break; }
    }
}

/* every edit is one op_* undo step; the view is rebuilt after, so the panes find the edited row again by its uid
 * in its bank, never by node id */
/* the package the list showed at the start of this frame, before any edit rebuilt the view */
static int g_sk_bank = -1; static uint32_t g_sk_pkg;
static void scope_key_note(void)
{
    DareNode s; g_sk_bank = -1;
    if (g_view && g_scope >= 0 && !m_get(g_scope, &s) && s.kind == DN_GROUP) { g_sk_bank = dv_bank_of(g_view, g_scope); g_sk_pkg = s.pkg; }
}
/* a sound map's package row by its package number, or -1 */
static int group_node_of(int bank, uint32_t pkg)
{
    const int bn = g_view ? dv_bank_node(g_view, bank) : -1; if (bn < 0) return -1;
    const int k = m_children(bn, NULL, 0); if (k <= 0) return -1;
    ImVector<int> kids; kids.resize(k); m_children(bn, kids.Data, k);
    for (int i = 0; i < k; i++) { DareNode g; if (!m_get(kids[i], &g) && g.kind == DN_GROUP && g.pkg == pkg) return kids[i]; }
    return -1;
}
static void edit_reselect(int keep_bank, uint32_t uid, bool event)
{
    int want = -1;
    if (keep_bank >= 0 && keep_bank < M()->nb) {
        if (uid) want = event ? dv_find_event(g_view, keep_bank, uid) : dv_find_res(g_view, keep_bank, uid);
        if (want < 0) want = dv_bank_node(g_view, keep_bank);
    }
    /* an edit inside the package being looked at keeps listing that package, while it still exists --
     * also when what was edited is gone (a Delete) and only its sound map is left to select */
    DareNode w;
    if (want >= 0 && keep_bank == g_sk_bank && !m_get(want, &w) && (w.kind == DN_BANK || w.pkg == g_sk_pkg)) {
        const int g = group_node_of(keep_bank, g_sk_pkg);
        if (g >= 0) { set_scope(g); g_target = w.kind == DN_BANK ? g : want; return; }
    }
    if (event && want >= 0) { set_scope(want); return; }
    int scope_parent = want >= 0 ? m_parent(want) : 0;
    set_scope(scope_parent >= 0 ? scope_parent : 0);
    g_target = want;
}
/* what: the status line on success; on a refusal the core's own reason is shown instead */
static void edit_done(int rc, const char *what, int keep_bank, uint32_t keep_res)
{
    stem_cache_clear();
    if (rc) { set_status_err("%s", op_error()); return; }
    set_status("%s", what);
    if (g_view) edit_reselect(keep_bank, keep_res, false);
    g_s3_bank = -1;
    set_title();
}
/* after an edit to an event (a volume cue's words): the panel stays on that event */
static void edit_done_event(int rc, const char *what, int keep_bank, uint32_t ev_uid)
{
    stem_cache_clear();
    if (rc) { set_status_err("%s", op_error()); return; }
    set_status("%s", what);
    if (g_view) edit_reselect(keep_bank, ev_uid, true);
    g_s3_bank = -1;
    set_title();
}
static int bank_node_of(int n) { DareNode d; int p = n; while (p >= 0 && !m_get(p, &d) && d.kind != DN_BANK) p = m_parent(p); return p; }
static int bank_index_of_node(int n) { return g_view ? dv_bank_of(g_view, n) : -1; }

/* an OpenPopup inside the context menu (itself a popup) never matches a pane-level BeginPopupModal, so the
 * menu records the request and the pane opens it */
static const char *g_popup_pending;
static char g_dlg_err[400];                 /* the open dialog's last refusal, shown inside it */
static void popup_request(const char *name) { g_popup_pending = name; g_dlg_err[0] = 0; }
static void popup_open_pending(void) { if (g_popup_pending) { ImGui::OpenPopup(g_popup_pending); g_popup_pending = NULL; } }
static void dlg_fail(const char *fmt, ...) { va_list a; va_start(a, fmt); vsnprintf(g_dlg_err, sizeof g_dlg_err, fmt, a); va_end(a); sentence_case(g_dlg_err); }

/* one label width for every grid, so the fields of a dialog's grids line up */
static bool grid_begin(const char *id)
{
    if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_None)) return false;
    ImGui::TableSetupColumn("##l", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 8.5f);
    ImGui::TableSetupColumn("##f", ImGuiTableColumnFlags_WidthStretch);
    return true;
}
/* a row of the grid: its label, then the next widget fills the field column */
static void grid_row(const char *label)
{
    ImGui::TableNextRow(); ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(label);
    ImGui::TableNextColumn(); ImGui::SetNextItemWidth(-FLT_MIN);
}
static void grid_end(void) { ImGui::EndTable(); }
static void text_colored_wrapped(const ImVec4 &c, const char *s)
{
    ImGui::PushStyleColor(ImGuiCol_Text, c); ImGui::TextWrapped("%s", s); ImGui::PopStyleColor();
}
/* the bottom row: true when OK is pressed (or Enter, with nothing being typed in). Cancel and
 * Escape close the dialog; cancel NULL leaves OK alone, as Close. */
static bool dlg_buttons(const char *ok, bool enabled, const char *cancel = "Cancel")
{
    if (g_dlg_err[0]) text_colored_wrapped(COL_ERR, g_dlg_err);
    ImGui::Separator();
    const ImGuiStyle &st = ImGui::GetStyle();
    const float bw = ImGui::GetFontSize() * 6.0f;
    const float okw = ImMax(bw, ImGui::CalcTextSize(ok, NULL, true).x + st.FramePadding.x * 2.0f);
    const float total = okw + (cancel ? bw + st.ItemSpacing.x : 0.0f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImMax(0.0f, ImGui::GetContentRegionAvail().x - total));
    ImGui::BeginDisabled(!enabled);
    bool r = ImGui::Button(ok, ImVec2(okw, 0.0f));
    if (enabled && !ImGui::IsAnyItemActive() && ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Enter, false)) r = true;
    ImGui::EndDisabled();
    if (cancel) {
        ImGui::SameLine();
        if (ImGui::Button(cancel, ImVec2(bw, 0.0f)) || (ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
            ImGui::CloseCurrentPopup();
    } else if (ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
    return r;
}
/* an edit made from a dialog: done, the status line says so and the dialog closes; refused, the
 * reason stays in the dialog */
static bool dlg_done(int rc, const char *what, int keep_bank, uint32_t keep_res)
{
    if (rc) { dlg_fail("%s", op_error()); return false; }
    edit_done(0, what, keep_bank, keep_res);
    ImGui::CloseCurrentPopup();
    return true;
}

/* the event picker: the package's UAX exports this bank has no event for */
static int      g_pick_node = -1;           /* the resource the new Play plays */
static char     g_pick_filter[64];
static uint32_t g_pick_ids[1024]; static char g_pick_names[1024][128]; static int g_pick_n;
/* after them in the list, UnrealEd's names that have no Id yet; picking one gives it one */
static char     g_pick_ub[256][128]; static int g_pick_nub;
static int      g_pick_sel = -1;            /* into names, then the unbound ones */
static char     g_pick_new[96];             /* or a name the package does not have yet */
/* from a package: the resource the new event plays is picked too -- one of the package's, or a new
 * 1 s Silence as a placeholder to import into */
static ImVector<int> g_pick_res; static int g_pick_res_sel = -1;
static void pick_collect(int n, int depth)
{
    if (depth > 12) return;
    int c = m_children(n, NULL, 0); if (c <= 0) return;
    ImVector<int> k; k.resize(c); m_children(n, k.Data, c);
    for (int i = 0; i < c; i++) {
        DareNode x; if (m_get(k[i], &x)) continue;
        if (x.kind == DN_NODE || x.kind == DN_LEAF) { bool dup = false; uint32_t u = res_uid_of(k[i]); for (int j = 0; j < g_pick_res.Size; j++) if (res_uid_of(g_pick_res[j]) == u) dup = true; if (!dup) g_pick_res.push_back(k[i]); }
        pick_collect(k[i], depth + 1);
    }
}
static void pick_open(int n)
{
    DareNode d; if (!g_proj || m_get(n, &d) || (d.kind != DN_LEAF && d.kind != DN_NODE && d.kind != DN_GROUP)) return;
    g_pick_n = op_events_unused(g_proj, bank_index_of_node(n), d.pkg, g_pick_ids, g_pick_names, 1024);
    if (g_pick_n < 0) g_pick_n = 0;
    {   /* by name, as the rest of the event lists */
        struct PN { uint32_t id; char name[128]; };
        ImVector<PN> v; v.resize(g_pick_n);
        for (int i = 0; i < g_pick_n; i++) { v[i].id = g_pick_ids[i]; memcpy(v[i].name, g_pick_names[i], 128); }
        qsort(v.Data, (size_t)v.Size, sizeof(PN), [](const void *x, const void *y) {
            int c = strcasecmp(((const PN *)x)->name, ((const PN *)y)->name);
            return c ? c : (((const PN *)x)->id < ((const PN *)y)->id ? -1 : 1); });
        for (int i = 0; i < g_pick_n; i++) { g_pick_ids[i] = v[i].id; memcpy(g_pick_names[i], v[i].name, 128); } }
    g_pick_node = n; g_pick_filter[0] = 0; g_pick_res.resize(0); g_pick_res_sel = -1;
    g_pick_sel = -1; g_pick_new[0] = 0;
    g_pick_nub = op_unbound_names(g_proj, g_pick_ub, 256); if (g_pick_nub < 0) g_pick_nub = 0;
    if (d.kind == DN_GROUP) pick_collect(n, 0);
    popup_request("Add Play Event");
}
/* the dialogs that hold a list: sized to their content on open, at least min_em font heights wide, then resizable */
static bool modal_wide(const char *name, float min_em)
{
    const float fs = ImGui::GetFontSize();
    ImGui::SetNextWindowSize(ImVec2(0.0f, 0.0f), ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints(ImVec2(fs * min_em, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    return ImGui::BeginPopupModal(name, NULL, 0);
}
/* the dialogs without a list: they follow their content, never narrower than min_em font heights */
static bool dlg_begin(const char *name, float min_em = 28.0f)
{
    ImGui::SetNextWindowSizeConstraints(ImVec2(ImGui::GetFontSize() * min_em, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    return ImGui::BeginPopupModal(name, NULL, ImGuiWindowFlags_AlwaysAutoResize);
}
/* always true, so its ImGui::EndChild() is always reached; framed: the list-box look */
static bool list_begin(const char *id, float h, bool framed, float w = -FLT_MIN)
{
    ImGui::BeginChild(id, ImVec2(w, h), ImGuiChildFlags_Borders | (framed ? ImGuiChildFlags_FrameStyle : 0), ImGuiWindowFlags_HorizontalScrollbar);
    return true;
}

static void pick_draw(void)
{
    if (!modal_wide("Add Play Event", 40.0f)) return;
    DareNode d; if (!g_proj || g_pick_node < 0 || m_get(g_pick_node, &d)) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    const bool from_pkg = d.kind == DN_GROUP;
    bool add = false;
    if (grid_begin("##pk")) {
        grid_row("Plays");
        if (from_pkg) {
            char cur[200] = "New 1 s Silence";
            if (g_pick_res_sel >= 0) { DareNode r; if (!m_get(g_pick_res[g_pick_res_sel], &r)) res_title(g_pick_res[g_pick_res_sel], &r, cur, sizeof cur); }
            if (ImGui::BeginCombo("##plays", cur)) {
                if (ImGui::Selectable("New 1 s Silence", g_pick_res_sel < 0)) g_pick_res_sel = -1;
                for (int i = 0; i < g_pick_res.Size; i++) { DareNode r; if (m_get(g_pick_res[i], &r)) continue; char lb[200]; res_title(g_pick_res[i], &r, lb, sizeof lb);
                    ImGui::PushID(i); if (ImGui::Selectable(lb, i == g_pick_res_sel)) g_pick_res_sel = i; ImGui::PopID(); }
                ImGui::EndCombo();
            }
        } else { char lb[200]; res_title(g_pick_node, &d, lb, sizeof lb); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(lb); }
        grid_row("Filter");
        ImGui::InputTextWithHint("##pf", "Search names", g_pick_filter, sizeof g_pick_filter);
        grid_row("Name");
        if (list_begin("##pl", ImGui::GetTextLineHeightWithSpacing() * 12.0f, true)) {
            for (int i = 0; i < g_pick_n + g_pick_nub; i++) {
                const char *nm = i < g_pick_n ? g_pick_names[i] : g_pick_ub[i - g_pick_n];
                if (g_pick_filter[0] && !has_text(nm, g_pick_filter)) continue;
                char row[180]; snprintf(row, sizeof row, i < g_pick_n ? "%s##%d" : "%s  (no Id yet)##%d", nm, i);
                if (ImGui::Selectable(row, i == g_pick_sel, ImGuiSelectableFlags_AllowDoubleClick)) {
                    g_pick_sel = i; g_pick_new[0] = 0;
                    if (ImGui::IsMouseDoubleClicked(0)) add = true;
                }
                if (i < g_pick_n && ImGui::IsItemHovered()) ImGui::SetTooltip("0x%08x", g_pick_ids[i]);
            }
            ImGui::EndChild();
        }
        grid_row("New Name");
        const bool mine = pkg_own(bank_index_of_node(g_pick_node), d.pkg);
        if (!mine) g_pick_new[0] = 0;
        ImGui::BeginDisabled(!mine);
        if (ImGui::InputTextWithHint("##nn", "Play_Something", g_pick_new, sizeof g_pick_new) && g_pick_new[0]) g_pick_sel = -1;
        ImGui::EndDisabled();
        if (!mine && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", STOCK_NAMES);
        grid_end();
    }
    if (dlg_buttons("Add", g_pick_sel >= 0 || g_pick_new[0]) || add) {
        uint32_t evid = 0; bool named = true;
        if (g_pick_new[0]) {
            char wr[1500] = ""; DmBank *MB = M_bank(bank_index_of_node(g_pick_node));
            if (op_ct_mint_event(g_proj, d.pkg, MB ? MB->name : NULL, g_pick_new, &evid, wr, (int)sizeof wr)) { dlg_fail("%s", op_error()); named = false; }
            else dare_log(DARE_LOG_INFO, "%s written with %s (0x%08x).\n", wr, g_pick_new, evid);
        } else if (g_pick_sel >= g_pick_n) {
            if (op_bind_name(g_proj, g_pick_ub[g_pick_sel - g_pick_n], &evid)) { dlg_fail("%s", op_error()); named = false; }
            else dare_log(DARE_LOG_INFO, "%s given Id 0x%08x.\n", g_pick_ub[g_pick_sel - g_pick_n], evid);
        } else evid = g_pick_ids[g_pick_sel];
        if (named) {
            int bi = bank_index_of_node(g_pick_node);
            uint32_t res = res_uid_of(g_pick_node); int rc = 0;
            /* an UnrealEd name takes its own package's band, which need not be this one */
            const uint32_t epkg = evid >> 16;
            if (from_pkg) {
                if (g_pick_res_sel >= 0) res = res_uid_of(g_pick_res[g_pick_res_sel]);
                else rc = op_add_silence(g_proj, bi, epkg, 1u << 16, &res);
            }
            if (!rc) rc = op_add_play(g_proj, bi, evid, res, NULL);
            if (from_pkg && !rc && epkg == d.pkg) op_declare_package(g_proj, bi, d.pkg, 0);   /* it holds an event now */
            dlg_done(rc, "Play event added.", bi, res);
        }
    }
    ImGui::EndPopup();
}

/* "Add a Stop event": the target is the Play itself, so it survives every renumber; importing it from a source map is better
 * whenever a retail bank has the Stop, as it carries retail's own fields */
static int   g_st_bank = -1; static uint32_t g_st_tgt, g_st_for;
static float g_st_fade = 1.0f;   /* retail's commonest Stop fade */
static char  g_st_filter[64], g_st_new[96];
static int   g_st_sel = -1;
static uint32_t g_st_pids[2048]; static char g_st_pnames[2048][128]; static int g_st_pn;
static void stop_begin(int n)
{
    int B = bank_node_of(n); if (B < 0 || !g_proj) return;
    g_st_bank = bank_index_of_node(B); g_st_tgt = g_st_for = 0; g_st_fade = 1.0f; g_st_filter[0] = 0; g_st_pn = 0;
    g_st_sel = -1; g_st_new[0] = 0;
    popup_request("Add Stop Event");
}
static void stop_draw(void)
{
    if (!modal_wide("Add Stop Event", 40.0f)) return;
    DmBank *B = M_bank(g_st_bank);
    if (!B) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    const int ti = g_st_tgt ? dm_ev_index(B, g_st_tgt) : -1;
    if (ti >= 0 && g_st_for != g_st_tgt) {
        /* the Play's package's free names, with Stop_<the Play's own name> picked when it is one */
        g_st_for = g_st_tgt; g_st_sel = -1; g_st_new[0] = 0;
        const uint32_t id = dm_rd(B->ev[ti].rec, 0);
        g_st_pn = op_events_unused(g_proj, g_st_bank, id >> 16, g_st_pids, g_st_pnames, 2048); if (g_st_pn < 0) g_st_pn = 0;
        const char *pn = sym_name(id), *dot = strchr(pn, '.');
        if (dot && !strncmp(dot + 1, "Play_", 5)) {
            char want[160]; snprintf(want, sizeof want, "%.*s.Stop_%s", (int)(dot - pn), pn, dot + 6);
            for (int i = 0; i < g_st_pn && g_st_sel < 0; i++) if (!strcasecmp(g_st_pnames[i], want)) g_st_sel = i;
            if (g_st_sel < 0) snprintf(g_st_new, sizeof g_st_new, "Stop_%s", dot + 6);
        }
    }
    bool add = false;
    if (grid_begin("##st")) {
        grid_row("Stops");
        char curlbl[200] = "Pick a Play event";
        if (ti >= 0) { uint32_t id = dm_rd(B->ev[ti].rec, 0); snprintf(curlbl, sizeof curlbl, "%s", *sym_name(id) ? sym_name(id) : "?"); }
        if (ImGui::BeginCombo("##play", curlbl, ImGuiComboFlags_HeightLarge)) {
            static ImVector<int> ord; events_in_order(B, sym_name, ord);
            for (int oi = 0; oi < ord.Size; oi++) { const int i = ord[oi];
                if (dm_rd(B->ev[i].rec, 4) != 1) continue;
                uint32_t id = dm_rd(B->ev[i].rec, 0), u = B->ev[i].uid;
                bool stopped = false;
                for (int k = 0; k < B->nev && !stopped; k++) { uint32_t t = dm_rd(B->ev[k].rec, 4);
                    if ((t == 2 || t == 4) && B->ev[k].a.kind == DM_REF_EV && B->ev[k].a.uid == u) stopped = true; }
                char row[240]; snprintf(row, sizeof row, "%s%s", *sym_name(id) ? sym_name(id) : "?", stopped ? "  (has a Stop)" : "");
                ImGui::PushID(i);
                if (ImGui::Selectable(row, u == g_st_tgt)) g_st_tgt = u;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        if (!proj_ct()) { grid_row("Fade"); ImGui::SliderFloat("##fade", &g_st_fade, 0.0f, 5.0f, "%.2f s"); }
        grid_row("Filter");
        ImGui::InputTextWithHint("##sf", "Search names", g_st_filter, sizeof g_st_filter);
        grid_row("Name");
        if (list_begin("##sl", ImGui::GetTextLineHeightWithSpacing() * 10.0f, true)) {
            for (int i = 0; i < g_st_pn; i++) {
                if (g_st_filter[0] && !has_text(g_st_pnames[i], g_st_filter)) continue;
                ImGui::PushID(i);
                if (ImGui::Selectable(g_st_pnames[i], i == g_st_sel, ImGuiSelectableFlags_AllowDoubleClick)) {
                    g_st_sel = i; g_st_new[0] = 0;
                    if (ImGui::IsMouseDoubleClicked(0)) add = true;
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("0x%08x", g_st_pids[i]);
                ImGui::PopID();
            }
            ImGui::EndChild();
        }
        grid_row("New Name");
        const bool mine = ti < 0 || pkg_own(g_st_bank, dm_rd(B->ev[ti].rec, 0) >> 16);
        if (!mine) g_st_new[0] = 0;
        ImGui::BeginDisabled(!mine);
        if (ImGui::InputTextWithHint("##sn", "Stop_Something", g_st_new, sizeof g_st_new) && g_st_new[0]) g_st_sel = -1;
        ImGui::EndDisabled();
        if (!mine && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", STOCK_NAMES);
        grid_end();
    }
    if ((dlg_buttons("Add", ti >= 0 && (g_st_sel >= 0 || g_st_new[0])) || add) && ti >= 0) {
        uint32_t stid = 0;
        if (g_st_new[0]) {
            char wr[1500] = "";
            if (op_ct_mint_event(g_proj, dm_rd(B->ev[ti].rec, 0) >> 16, B->name, g_st_new, &stid, wr, (int)sizeof wr)) dlg_fail("%s", op_error());
            else dare_log(DARE_LOG_INFO, "%s written with %s (0x%08x).\n", wr, g_st_new, stid);
        } else stid = g_st_pids[g_st_sel];
        if (stid) {
            uint32_t f16 = (uint32_t)(g_st_fade * 65536.0f + 0.5f), su = 0;
            /* +0x14 / +0x18 have no established meaning and vary per event across retail: 0 is the
             * commonest value there and is what a newly authored Stop gets */
            int rc = op_add_stop(g_proj, g_st_bank, stid, g_st_tgt, f16, 0, 0, 0, &su);
            if (rc) dlg_fail("%s", op_error());
            else { edit_done_event(0, "Stop event added.", g_st_bank, su); ImGui::CloseCurrentPopup(); }
        }
    }
    ImGui::EndPopup();
}

/* "Move audio into file": a CT / DA Sample (or every external Sample under a node) reads its audio from
 * another file the bank names, or a new one the export writes beside the container */
static int g_mv_node = -1; static char g_mv_files[64][64]; static int g_mv_n, g_mv_sel; static char g_mv_name[64];
static void move_begin(int n)
{
    if (!g_proj) return;
    g_mv_node = n; g_mv_sel = -1; g_mv_name[0] = 0;
    g_mv_n = op_ct_bank_files(g_proj, bank_index_of_node(n), g_mv_files, 64);
    popup_request("Move Audio into File");
}
static void move_draw(void)
{
    if (!modal_wide("Move Audio into File", 36.0f)) return;
    DareNode d; if (!g_proj || g_mv_node < 0 || m_get(g_mv_node, &d)) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    if (grid_begin("##mv")) {
        char lb[200]; res_title(g_mv_node, &d, lb, sizeof lb);
        grid_row("Resource"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(lb);
        grid_row("File");
        if (list_begin("##mvf", ImGui::GetTextLineHeightWithSpacing() * 9.0f, true)) {
            for (int i = 0; i < g_mv_n; i++) if (ImGui::Selectable(g_mv_files[i], i == g_mv_sel)) { g_mv_sel = i; snprintf(g_mv_name, sizeof g_mv_name, "%s", g_mv_files[i]); }
            ImGui::EndChild();
        }
        grid_row("Name");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputTextWithHint("##mvn", "A file above, or a new one: Amb_<Map>_<Area>.SS0", g_mv_name, sizeof g_mv_name, ImGuiInputTextFlags_CharsNoBlank)) g_mv_sel = -1;
        grid_end();
    }
    if (dlg_buttons("Move", g_mv_name[0] != 0)) {
        int bi = bank_index_of_node(g_mv_node), nmv = 0; uint32_t ru = res_uid_of(g_mv_node);
        int rc = op_ct_move_audio(g_proj, bi, ru, g_mv_name, &nmv);
        char msg[200]; snprintf(msg, sizeof msg, "%d Sample%s now read from %s.", nmv, nmv == 1 ? "" : "s", g_mv_name);
        dlg_done(rc, msg, bi, ru);
    }
    ImGui::EndPopup();
}

/* "Ambient Area": a Chaos Theory area's Ambiance Sounds (looping) and Random FX Sounds from WAVs (op_ct_add_area) */
static int  g_aa_bank = -1, g_aa_nbed, g_aa_none;
static char g_aa_name[32], g_aa_bed[4][1024], g_aa_one[64][1024];
static const char* vi_base(const char *p);
static void area_begin(int bank_node)
{
    if (!g_proj) return;
    g_aa_bank = bank_index_of_node(bank_node); g_aa_name[0] = 0; g_aa_nbed = g_aa_none = 0;
    popup_request("Ambient Area");
}
static void area_draw(void)
{
    if (!modal_wide("Ambient Area", 36.0f)) return;
    DmBank *B = M_bank(g_aa_bank);
    if (!g_proj || !B) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    if (grid_begin("##aa")) {
        grid_row("Area");
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##aan", "Garden", g_aa_name, sizeof g_aa_name, ImGuiInputTextFlags_CharsNoBlank);
        grid_row("File");
        ImGui::AlignTextToFramePadding(); ImGui::Text("Amb_%s_%s.SS0", B->name, g_aa_name[0] ? g_aa_name : "<Area>");
        /* each Add... appends to its list; x takes a file out */
        for (int l = 0; l < 2; l++) {
            char (*f)[1024] = l ? g_aa_one : g_aa_bed; int &n = l ? g_aa_none : g_aa_nbed; const int max = l ? 64 : 4;
            grid_row(l ? "Random FX Sounds" : "Ambiance Sounds");
            ImGui::PushID(l);
            ImGui::BeginDisabled(n >= max);
            if (ImGui::Button("Add...")) { int k = redare_pick_files_filtered(g_out, f[n], 1024, max - n, l ? "Random FX Sounds (16-bit PCM WAV)" : "Ambiance Sounds, looping (16-bit PCM WAV, up to four)", "*.wav"); if (k > 0) n += k; }
            ImGui::EndDisabled();
            for (int i = 0; i < n; i++) {
                ImGui::PushID(i);
                if (ImGui::SmallButton("x")) { memmove(f[i], f[i + 1], (size_t)(n - i - 1) * sizeof f[0]); n--; ImGui::PopID(); break; }
                ImGui::SameLine(); ImGui::TextUnformatted(vi_base(f[i]));
                ImGui::PopID();
            }
            ImGui::PopID();
        }
        grid_end();
    }
    if (dlg_buttons("Create", g_aa_name[0] && (g_aa_nbed || g_aa_none) && g_job_kind == JOB_NONE)) {
        const char *bed[4], *one[64];
        for (int i = 0; i < g_aa_nbed; i++) bed[i] = g_aa_bed[i];
        for (int i = 0; i < g_aa_none; i++) one[i] = g_aa_one[i];
        char msg[400] = "";
        int rc = op_ct_add_area(g_proj, g_aa_bank, g_aa_name, bed, g_aa_nbed, one, g_aa_none, msg, (int)sizeof msg);
        dlg_done(rc, msg, g_aa_bank, 0);
    }
    ImGui::EndPopup();
}

/* "Music": a Chaos Theory map's EMusic Themes from segments (op_ct_add_music), in EMusic's own terms */
static int  g_mu_bank = -1, g_mu_n[4];
static char g_mu_seg[4][32][1024], g_mu_end[4][1024];
static void music_begin(int bank_node)
{
    if (!g_proj) return;
    g_mu_bank = bank_index_of_node(bank_node);
    for (int s = 0; s < 4; s++) { g_mu_n[s] = 0; g_mu_end[s][0] = 0; }
    popup_request("Music");
}
static void music_draw(void)
{
    if (!modal_wide("Music", 40.0f)) return;
    DmBank *B = M_bank(g_mu_bank);
    if (!g_proj || !B) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    static const char *const STATE[4] = { "Explo", "Stress", "StressHigh", "Fight" };
    if (grid_begin("##mu")) {
        grid_row("File");
        ImGui::AlignTextToFramePadding(); ImGui::Text("Mus_%s.SS0", B->name);
        for (int s = 0; s < 4; s++) {
            char lb[48]; snprintf(lb, sizeof lb, "Start_%s", STATE[s]);
            grid_row(lb);
            ImGui::PushID(s);
            ImGui::BeginDisabled(g_mu_n[s] >= 32);
            if (ImGui::Button("Add...")) { int k = redare_pick_files_filtered(g_out, g_mu_seg[s][g_mu_n[s]], 1024, 32 - g_mu_n[s], "Segments, played in turn (.ogg, or .wav through oggenc)", "*.ogg;*.wav"); if (k > 0) g_mu_n[s] += k; }
            ImGui::EndDisabled();
            for (int i = 0; i < g_mu_n[s]; i++) {
                ImGui::PushID(i);
                if (ImGui::SmallButton("x")) { memmove(g_mu_seg[s][i], g_mu_seg[s][i + 1], (size_t)(g_mu_n[s] - i - 1) * sizeof g_mu_seg[s][0]); g_mu_n[s]--; ImGui::PopID(); break; }
                ImGui::SameLine(); ImGui::TextUnformatted(vi_base(g_mu_seg[s][i]));
                ImGui::PopID();
            }
            if (s) {
                snprintf(lb, sizeof lb, "Stop_%s", STATE[s]);
                grid_row(lb);
                if (ImGui::Button("Ending...")) { char f[1024]; snprintf(f, sizeof f, "%s", g_out); if (redare_pick_file_filtered(f, (int)sizeof f, "The ending, played once (.ogg, or .wav)", "*.ogg;*.wav")) snprintf(g_mu_end[s], sizeof g_mu_end[s], "%s", f); }
                if (g_mu_end[s][0]) { ImGui::SameLine(); if (ImGui::SmallButton("x##end")) g_mu_end[s][0] = 0; else { ImGui::SameLine(); ImGui::TextUnformatted(vi_base(g_mu_end[s])); } }
            }
            ImGui::PopID();
        }
        grid_end();
    }
    if (dlg_buttons("Create", g_mu_n[0] > 0 && g_job_kind == JOB_NONE)) {
        static const char *sp[4][32]; const char *const *seg[4]; const char *end[4] = { 0 };
        for (int s = 0; s < 4; s++) { for (int i = 0; i < g_mu_n[s]; i++) sp[s][i] = g_mu_seg[s][i]; seg[s] = sp[s]; if (s && g_mu_end[s][0]) end[s] = g_mu_end[s]; }
        char msg[400] = "";
        int rc = op_ct_add_music(g_proj, g_mu_bank, seg, g_mu_n, end, msg, (int)sizeof msg);
        dlg_done(rc, msg, g_mu_bank, 0);
    }
    ImGui::EndPopup();
}

/* "Dialogue Lines": a Chaos Theory map's voice lines (op_ct_add_voice), each Play_<file name> */
static int   g_vo_bank = -1, g_vo_n, g_vo_rate = 24000, g_vo_kbps = 64;
static float g_vo_db = -12.0f;
static char  g_vo_file[256][1024];
static void voice_ct_begin(int bank_node)
{
    if (!g_proj) return;
    g_vo_bank = bank_index_of_node(bank_node); g_vo_n = 0;
    popup_request("Dialogue Lines");
}
static void voice_ct_draw(void)
{
    if (!modal_wide("Dialogue Lines", 40.0f)) return;
    DmBank *B = M_bank(g_vo_bank);
    if (!g_proj || !B) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    if (grid_begin("##vo")) {
        grid_row("File");
        ImGui::AlignTextToFramePadding(); ImGui::Text("int\\SCX_Voice_%s.LS0", B->name);
        grid_row("Lines");
        ImGui::BeginDisabled(g_vo_n >= 256);
        if (ImGui::Button("Add...")) { int k = redare_pick_files_filtered(g_out, g_vo_file[g_vo_n], 1024, 256 - g_vo_n, "Dialogue lines, each named by its file (.wav, or .ogg as it is)", "*.wav;*.ogg"); if (k > 0) g_vo_n += k; }
        ImGui::EndDisabled();
        for (int i = 0; i < g_vo_n; i++) {
            ImGui::PushID(i);
            if (ImGui::SmallButton("x")) { memmove(g_vo_file[i], g_vo_file[i + 1], (size_t)(g_vo_n - i - 1) * sizeof g_vo_file[0]); g_vo_n--; ImGui::PopID(); break; }
            ImGui::SameLine(); ImGui::TextUnformatted(vi_base(g_vo_file[i]));
            ImGui::PopID();
        }
        grid_row("Sample rate");
        ImGui::InputInt("##rate", &g_vo_rate, 0, 0); ImGui::SameLine(); ImGui::TextDisabled("Hz (retail 24000)");
        grid_row("Bitrate");
        ImGui::InputInt("##kbps", &g_vo_kbps, 0, 0); ImGui::SameLine(); ImGui::TextDisabled("kbps (retail 64)");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("For .wav lines, which oggenc encodes mono. An .ogg is taken as it is.");
        grid_row("Level");
        ImGui::InputFloat("##db", &g_vo_db, 0, 0, "%.2f dB");
        grid_end();
    }
    if (dlg_buttons("Create", g_vo_n > 0 && g_job_kind == JOB_NONE)) {
        static const char *f[256]; for (int i = 0; i < g_vo_n; i++) f[i] = g_vo_file[i];
        char msg[400] = "";
        int rc = op_ct_add_voice(g_proj, g_vo_bank, f, g_vo_n, g_vo_rate, g_vo_kbps, (int32_t)(db_q(g_vo_db) * 65536.0f), msg, (int)sizeof msg);
        dlg_done(rc, msg, g_vo_bank, 0);
    }
    ImGui::EndPopup();
}

/* "Rename bank": the engine asks for the bank by the map package's name, and Special.uax keys the footstep /
 * bullet-hit lookups by its first five characters (check V12) */
static int  g_rn_bank = -1;
static char g_rn_name[40];
static char g_rn_own[40];              /* the name the bank has now */
static void rename_begin(int n)
{
    DareNode d; if (!g_proj || m_get(n, &d) || d.kind != DN_BANK) return;
    g_rn_bank = bank_index_of_node(n); if (g_rn_bank < 0) return;
    snprintf(g_rn_own, sizeof g_rn_own, "%s", bank_name_ix(g_rn_bank));
    snprintf(g_rn_name, sizeof g_rn_name, "%s", g_rn_own);
    popup_request("Rename Sound Map");
}
static int  g_mb_arch = -1;
static ImVector<int>  g_mb_banks; static ImVector<char> g_mb_on;
static void multibank_begin(int bank_node)
{
    g_mb_banks.clear(); g_mb_on.clear();
    g_mb_arch = dare_tree_parent(g_tree, bank_node);
    if (g_mb_arch < 0) return;
    int n = dare_tree_children(g_tree, g_mb_arch, NULL, 0);
    if (n <= 0) return;
    g_mb_banks.resize(n); dare_tree_children(g_tree, g_mb_arch, g_mb_banks.Data, n);
    g_mb_on.resize(n);
    /* a retail map keeps fix beside it: its Stops and Sam's foley point into the fix bank */
    for (int i = 0; i < n; i++) { DareNode b; g_mb_on[i] = (char)(g_mb_banks[i] == bank_node || (!dare_tree_get(g_tree, g_mb_banks[i], &b) && b.name && !strcasecmp(b.name, "fix"))); }
    popup_request("Make Project from Sound Maps");
}
static void multibank_draw(void)
{
    if (!modal_wide("Make Project from Sound Maps", 30.0f)) return;
    if (!g_tree || g_mb_arch < 0) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    int on = 0;
    if (grid_begin("##mb")) {
        grid_row("Sound Maps");
        list_begin("mbl", ImGui::GetTextLineHeightWithSpacing() * 12.0f, true);
        for (int i = 0; i < g_mb_banks.Size; i++) {
            DareNode b; if (dare_tree_get(g_tree, g_mb_banks[i], &b) || b.kind != DN_BANK) continue;
            bool v = g_mb_on[i] != 0;
            char lbl[160]; snprintf(lbl, sizeof lbl, "%s##mb%d", b.name ? b.name : "?", i);
            if (ImGui::Checkbox(lbl, &v)) g_mb_on[i] = (char)v;
            if (g_mb_on[i]) on++;
        }
        ImGui::EndChild();
        grid_end();
    }
    if (dlg_buttons("Save As...", on > 0 && can_make_project())) {
        char list[1024] = ""; size_t L = 0;
        for (int i = 0; i < g_mb_banks.Size; i++) {
            if (!g_mb_on[i]) continue;
            DareNode b; if (dare_tree_get(g_tree, g_mb_banks[i], &b) || !b.name) continue;
            L += (size_t)snprintf(list + L, sizeof list - L, "%s%s", L ? "," : "", b.name);
            if (L >= sizeof list) break;
        }
        ImGui::CloseCurrentPopup();
        project_dialog(list);
    }
    ImGui::EndPopup();
}
/* Add Bank > From Another Container...: a whole bank of any readable container added to this
 * project (before fix), not an audit -- op_add_bank_from */
static char g_ab_names[64][64]; static int g_ab_n, g_ab_sel;
static void addbank_begin(void)
{
    char f[1024]; snprintf(f, sizeof f, "%s", g_ab_src[0] ? g_ab_src : g_out);
    if (!redare_pick_file(f, (int)sizeof f)) return;
    snprintf(g_ab_src, sizeof g_ab_src, "%s", f);
    g_ab_n = 0; g_ab_sel = 0;
    DmModel *src = op_donor(g_ab_src);
    if (!src) { set_status_err("Couldn't read %.400s: %s", g_ab_src, op_error()); return; }
    for (int b = 0; b < src->nb && g_ab_n < 64; b++) snprintf(g_ab_names[g_ab_n++], 64, "%s", src->b[b].name);
    if (!g_ab_n) { set_status_err("%.400s holds no sound maps.", g_ab_src); return; }
    popup_request("Import Sound Map");
}
static bool proj_has_bank(const char *name) { if (!g_proj) return false; for (int b = 0; b < M()->nb; b++) if (!strcasecmp(M()->b[b].name, name)) return true; return false; }
static void addbank_draw(void)
{
    if (!modal_wide("Import Sound Map", 32.0f)) return;
    if (!g_proj) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    if (grid_begin("##ab")) {
        grid_row("From"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(g_ab_src);
        grid_row("Sound Map");
        list_begin("abl", ImGui::GetTextLineHeightWithSpacing() * 10.0f, true);
        for (int i = 0; i < g_ab_n; i++) {
            bool have = proj_has_bank(g_ab_names[i]);
            ImGui::BeginDisabled(have);
            char lbl[128]; snprintf(lbl, sizeof lbl, have ? "%s  (in the project)##ab%d" : "%s##ab%d", g_ab_names[i], i);
            if (ImGui::Selectable(lbl, g_ab_sel == i)) g_ab_sel = i;
            ImGui::EndDisabled();
        }
        ImGui::EndChild();
        grid_end();
    }
    const bool have = g_ab_sel < g_ab_n && proj_has_bank(g_ab_names[g_ab_sel]);
    if (dlg_buttons("Import", !have && g_ab_sel < g_ab_n)) {
        int rc = op_add_bank_from(g_proj, g_ab_src, g_ab_names[g_ab_sel]);
        char msg[160]; snprintf(msg, sizeof msg, "Sound map %s imported.", g_ab_names[g_ab_sel]);
        dlg_done(rc, msg, -1, 0);
    }
    ImGui::EndPopup();
}
/* Add Bank > Empty: an empty bank, before fix */
static char g_nbp_name[40];
static void newbank_in_project_draw(void)
{
    if (!dlg_begin("Add Sound Map")) return;
    if (!g_proj) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    char why[96] = "";
    if (grid_begin("##nbp")) {
        grid_row("Name"); ImGui::InputTextWithHint("##name", "The map's package name", g_nbp_name, sizeof g_nbp_name, ImGuiInputTextFlags_CharsNoBlank);
        grid_end();
    }
    bool ok = dare_mint_name_ok(g_nbp_name, why, sizeof why) != 0;
    if (ok && proj_has_bank(g_nbp_name)) { ok = false; snprintf(why, sizeof why, "The project already has a sound map named %s.", g_nbp_name); }
    if (!ok && g_nbp_name[0]) { sentence_case(why); text_colored_wrapped(COL_ERR, why); }
    if (dlg_buttons("Add", ok && g_nbp_name[0])) {
        char msg[120]; snprintf(msg, sizeof msg, "Sound map %s added.", g_nbp_name);
        dlg_done(op_new_bank(g_proj, g_nbp_name), msg, -1, 0);
    }
    ImGui::EndPopup();
}

/* Create > Package... (a bank's row): a package of the UAX names this bank holds nothing of, declared,
 * empty, until an event goes into it. A new .uax is made by Import Sounds... from its first WAV. */
struct PkgOpt { uint32_t pkg; char name[64]; int n; };
static ImVector<PkgOpt> g_pko; static int g_pko_bank = -1, g_pko_sel = -1;
static void pkgfromuax_begin(int bank_node)
{
    g_pko.resize(0); g_pko_bank = bank_node; g_pko_sel = -1;
    int ns = g_proj ? dp_nsym(g_proj) : 0;
    if (ns <= 0 && M()->dialect != DM_SC1) { set_status_err("The project has no UAX names."); return; }
    int kids[256]; int nk = m_children(bank_node, kids, 256);
    for (int i = 0; i < ns; i++) {
        uint32_t id; const char *full = dp_sym_at(g_proj, i, &id); if (!full || !id) continue;
        uint32_t p = id >> 16; bool have = false;
        for (int k = 0; k < nk && !have; k++) { DareNode g; if (!m_get(kids[k], &g) && g.kind == DN_GROUP && g.pkg == p) have = true; }
        if (have) continue;
        int at = -1; for (int j = 0; j < g_pko.Size; j++) if (g_pko[j].pkg == p) at = j;
        if (at < 0) { PkgOpt o; o.pkg = p; o.n = 0; const char *dot = strchr(full, '.');
                      snprintf(o.name, sizeof o.name, "%.*s", dot ? (int)(dot - full) : 63, full); g_pko.push_back(o); at = g_pko.Size - 1; }
        g_pko[at].n++;
    }
    for (int a = 0; a < g_pko.Size; a++) for (int b = a + 1; b < g_pko.Size; b++) if (strcasecmp(g_pko[a].name, g_pko[b].name) > 0) { PkgOpt t = g_pko[a]; g_pko[a] = g_pko[b]; g_pko[b] = t; }
    popup_request("Add Package");
}
static void pkgfromuax_draw(void)
{
    if (!modal_wide("Add Package", 32.0f)) return;
    if (!g_proj || g_pko_bank < 0) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    if (grid_begin("##pko")) {
        grid_row("Package");
        if (list_begin("##pkol", ImGui::GetTextLineHeightWithSpacing() * 12.0f, true)) {
            for (int i = 0; i < g_pko.Size; i++) {
                char row[120]; snprintf(row, sizeof row, "%s  (%d name%s)##%d", g_pko[i].name, g_pko[i].n, g_pko[i].n == 1 ? "" : "s", i);
                if (ImGui::Selectable(row, i == g_pko_sel)) g_pko_sel = i;
            }
            ImGui::EndChild();
        }
        grid_end();
    }
    if (dlg_buttons("Add", g_pko_sel >= 0)) {
        const int bi = bank_index_of_node(g_pko_bank);
        char msg[160]; snprintf(msg, sizeof msg, "Package %s added.", g_pko[g_pko_sel].name);
        dlg_done(op_declare_package(g_proj, bi, g_pko[g_pko_sel].pkg, 1), msg, bi, 0);
    }
    ImGui::EndPopup();
}

/* Import Sounds...: WAVs one at a time as in UnrealEd, each a Sample, a package name and its Play; the package
 * is the map's <Map>_SFX by default */
enum { IS_MAX = 64 };
static int  g_is_bank = -1;
static char g_is_pkg[64];
static char g_is_wav[IS_MAX][1024];
static char g_is_name[80];
static int  g_is_n, g_is_cur, g_is_added, g_is_skipped;
static bool g_is_stops;
static float g_is_fade = 1.0f;
/* the next file's name, Play_<file name>, as UnrealEd's import dialog does */
static void import_sounds_name(void)
{
    char dir[1024], base[256]; path_split(g_is_wav[g_is_cur], dir, sizeof dir, base, sizeof base);
    char *dot = strrchr(base, '.'); if (dot) *dot = 0;
    for (char *c = base; *c; c++) if (!isalnum((unsigned char)*c) && *c != '_') *c = '_';
    snprintf(g_is_name, sizeof g_is_name, "Play_%.72s", base);
    g_dlg_err[0] = 0;
}
static void import_sounds_begin(int node, const char *pkg)
{
    const int bi = bank_index_of_node(node); DmBank *B = M_bank(bi);
    if (!g_proj || !B) return;
    g_is_n = redare_pick_files_filtered(g_out, g_is_wav[0], 1024, IS_MAX, "Sounds (16-bit mono PCM WAV)", "*.wav");
    if (g_is_n <= 0) return;
    g_is_bank = bi; g_is_cur = g_is_added = g_is_skipped = 0;
    if (pkg && *pkg) snprintf(g_is_pkg, sizeof g_is_pkg, "%s", pkg);
    else             snprintf(g_is_pkg, sizeof g_is_pkg, "%.56s_SFX", B->name);
    import_sounds_name();
    popup_request("Import Sounds");
}
static void import_sounds_draw(void)
{
    if (!dlg_begin("Import Sounds", 30.0f)) return;
    if (!g_proj || g_is_bank < 0 || g_is_cur >= g_is_n) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    if (grid_begin("##is")) {
        char dir[1024], base[256]; path_split(g_is_wav[g_is_cur], dir, sizeof dir, base, sizeof base);
        grid_row("File"); ImGui::TextUnformatted(base);
        if (g_is_n > 1) { ImGui::SameLine(); ImGui::TextDisabled("(%d of %d)", g_is_cur + 1, g_is_n); }
        grid_row("Package"); ImGui::InputText("##ispkg", g_is_pkg, sizeof g_is_pkg, ImGuiInputTextFlags_CharsNoBlank);
        grid_row("Name");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::InputText("##isname", g_is_name, sizeof g_is_name, ImGuiInputTextFlags_CharsNoBlank);
        grid_row("Stop Event"); ImGui::Checkbox("##isstop", &g_is_stops);
        if (g_is_stops) { ImGui::SameLine(); ImGui::SetNextItemWidth(-FLT_MIN); ImGui::SliderFloat("##isfade", &g_is_fade, 0.0f, 5.0f, "Fade %.2f s"); }
        grid_end();
    }
    { DmBank *B = M_bank(g_is_bank);
      if (B && g_is_pkg[0] && !has_text(g_is_pkg, B->name))
          text_colored_wrapped(COL_WARN, "This package isn't named after the map. If other maps use it, they change too."); }
    if (g_dlg_err[0]) text_colored_wrapped(COL_ERR, g_dlg_err);
    ImGui::Separator();
    const ImGuiStyle &st = ImGui::GetStyle();
    const float bw = ImGui::GetFontSize() * 6.0f;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImMax(0.0f, ImGui::GetContentRegionAvail().x - (bw * 4.0f + st.ItemSpacing.x * 3.0f)));
    const bool ok = g_is_pkg[0] && g_is_name[0];
    ImGui::BeginDisabled(!ok);
    bool one = ImGui::Button("Import", ImVec2(bw, 0.0f));
    if (ok && !ImGui::IsAnyItemActive() && ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Enter, false)) one = true;
    ImGui::SameLine(); const bool all = ImGui::Button("Import All", ImVec2(bw, 0.0f));
    ImGui::EndDisabled();
    ImGui::SameLine(); const bool skip = ImGui::Button("Skip", ImVec2(bw, 0.0f));
    ImGui::SameLine(); bool stop = ImGui::Button("Cancel", ImVec2(bw, 0.0f)) || (ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape, false));
    const uint32_t f16 = (uint32_t)(g_is_fade * 65536.0f + 0.5f);
    if (one || all) {
        /* Import: this file under its name, one undo step. Import All: it and every file after it, each named
         * from its file, as one step */
        const char *w[IS_MAX]; const char *nm[IS_MAX] = { g_is_name };
        const int k = all ? g_is_n - g_is_cur : 1;
        for (int i = 0; i < k; i++) w[i] = g_is_wav[g_is_cur + i];
        int added = 0, skipped = 0;
        const int rc = op_import_sounds(g_proj, g_is_bank, g_is_pkg, w, nm, k, g_is_stops, f16, &added, &skipped);
        stem_cache_clear();
        if (rc) dlg_fail("%s", op_error());
        else if (!all && skipped) dlg_fail("%s.%s already plays a sound.", g_is_pkg, g_is_name);
        else {
            g_is_added += added; g_is_skipped += skipped; g_is_cur += k;
            edit_done(0, "Sound imported.", g_is_bank, 0);
            if (g_is_cur < g_is_n) import_sounds_name();
        }
    } else if (skip) {
        if (++g_is_cur < g_is_n) import_sounds_name();
    }
    if (g_is_cur >= g_is_n) stop = true;
    if (stop) {
        if (g_is_added || g_is_skipped) {
            char msg[200];
            if (g_is_skipped) snprintf(msg, sizeof msg, "%d sound%s imported into %s; %d already there.", g_is_added, g_is_added == 1 ? "" : "s", g_is_pkg, g_is_skipped);
            else              snprintf(msg, sizeof msg, "%d sound%s imported into %s.", g_is_added, g_is_added == 1 ? "" : "s", g_is_pkg);
            set_status("%s", msg);
        }
        g_is_bank = -1;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

/* a Random / Switch / Sequence's dialog. A Random's Silence element is retail's way to play nothing (the weights
 * always total 100%); a Sequence repeat is its step listed again, as retail stores it */
static const char *surface_name(uint32_t c);
struct RdItem { uint32_t res; char label[96]; float pct; int value; };   /* value: a Switch's case, a Sequence's repeat */
static ImVector<RdItem> g_rd;
static int      g_rd_bank = -1;
static uint32_t g_rd_et, g_rd_pkg, g_rd_pool, g_rd_play, g_rd_silence_res;
static float    g_rd_silence;
static char     g_rd_name[40];
static char     g_rd_event[80];             /* the Play OK makes for the pool when nothing plays it */
static bool     g_rd_mkplay;
static const char *rd_kind(uint32_t et) { return et == 10 ? "Random" : et == 8 ? "Switch" : et == 4 ? "Sequence" : et == 15 ? "Silence" : et == 1 ? "Sample" : "Resource"; }
/* a Random / Switch / Sequence's name: its own (RA_MetalSound), else what its Samples share, as the
 * properties name it -- retail's tools left one Sample's file name in a pool's record, which is not its name */
static void pool_name(int bi, uint32_t res, char *out, int cap)
{
    const DmBank *B = M_bank(bi); const int i = B ? dm_res_index(B, res) : -1;
    if (i < 0) { snprintf(out, cap, "?"); return; }
    char nm[41] = ""; memcpy(nm, B->rs[i].rec + 0x50, 40);
    const size_t L = strlen(nm);
    if (L && !(L > 4 && !strcasecmp(nm + L - 4, ".wav"))) { snprintf(out, cap, "%s", nm); return; }
    const int row = g_view ? dv_find_res(g_view, bi, res) : -1;
    const char *st = row >= 0 ? content_name(row) : "";
    if (st && *st) { snprintf(out, cap, "%s", st); return; }
    const int k = dm_members(B, &B->rs[i], NULL, NULL, 0);
    snprintf(out, cap, "%d sound%s", k, k == 1 ? "" : "s");
}
static void rd_label(const DmBank *B, uint32_t res, char *out, int cap)
{
    const int i = dm_res_index(B, res);
    if (i >= 0) { const uint32_t t = dm_rd(B->rs[i].rec, 4);
        if (t == 10 || t == 8 || t == 4) { char pn[96]; pool_name((int)(B - M()->b), res, pn, sizeof pn); snprintf(out, cap, "%s %s", rd_kind(t), pn); return; } }
    char nm[41] = ""; if (i >= 0) memcpy(nm, B->rs[i].rec + 0x50, 40);
    if (nm[0] || i < 0) snprintf(out, cap, "%s", nm[0] ? nm : "?");
    else snprintf(out, cap, "%s 0x%08x", rd_kind(dm_rd(B->rs[i].rec, 4)), dm_rd(B->rs[i].rec, 0));
}
static void rd_equal(void)
{
    const float each = g_rd.Size ? (100.0f - g_rd_silence) / (float)g_rd.Size : 0.0f;
    for (int i = 0; i < g_rd.Size; i++) g_rd[i].pct = each;
}
/* a new Switch row's case: the first surface no row has yet */
static int rd_free_case(void)
{
    for (int c = 0; c < 64; c++) { bool used = false; for (int i = 0; i < g_rd.Size && !used; i++) used = g_rd[i].value == c; if (!used) return c; }
    return 0;
}
static void rd_add(const DmBank *B, uint32_t res, float pct)
{
    RdItem it{}; it.res = res; it.pct = pct; rd_label(B, res, it.label, sizeof it.label);
    it.value = g_rd_et == 8 ? rd_free_case() : 1;
    g_rd.push_back(it);
}
/* the new Play's name, checked as it is typed: given, letters, digits and _, and free in the package */
static const char *rd_event_bad(const DmBank *B, char *why, int cap)
{
    if (!g_rd_event[0]) return NULL;
    for (const char *c = g_rd_event; *c; c++) if (!isalnum((unsigned char)*c) && *c != '_') return "An event name takes letters, digits and _ only.";
    const char *pn = dp_package_name(g_proj, g_rd_pkg, B->name); if (!pn) return NULL;
    char full[200]; snprintf(full, sizeof full, "%s.%s", pn, g_rd_event);
    for (int k = 0; k < dp_nsym(g_proj); k++) {
        uint32_t s = 0; const char *nm = dp_sym_at(g_proj, k, &s);
        if (!s || !nm || strcasecmp(nm, full)) continue;
        for (int e = 0; e < B->nev; e++) if (dm_rd(B->ev[e].rec, 0) == s) { snprintf(why, cap, "%s already plays a sound.", g_rd_event); return why; }
    }
    return NULL;
}
/* the package the list showed when the dialog opened: OK lists it again, not the whole sound map */
static int g_rd_scope_bank = -1; static uint32_t g_rd_scope_pkg;
static void rd_reset(int bi, uint32_t et)
{
    g_rd.resize(0); g_rd_pool = g_rd_play = g_rd_silence_res = 0; g_rd_silence = 0.0f; g_rd_name[0] = g_rd_event[0] = 0; g_dlg_err[0] = 0;
    g_rd_et = et; g_rd_mkplay = false; g_rd_bank = bi;
    DareNode s; g_rd_scope_bank = -1;
    if (g_scope >= 0 && !m_get(g_scope, &s) && s.kind == DN_GROUP) { g_rd_scope_bank = bank_index_of_node(g_scope); g_rd_scope_pkg = s.pkg; }
}
static void rd_rescope(uint32_t select_res)
{
    if (g_rd_scope_bank < 0 || !g_view) return;
    const int g = group_node_of(g_rd_scope_bank, g_rd_scope_pkg); if (g < 0) return;
    set_scope(g);
    const int row = select_res ? dv_find_res(g_view, g_rd_scope_bank, select_res) : -1;
    if (row >= 0) g_target = row;
}
/* Edit...: n a pool row, or a Play that plays a pool of this kind (10, 8, 4) */
static void pool_begin(int n, uint32_t et)
{
    DareNode d; if (!g_proj || m_get(n, &d)) return;
    const int bi = bank_index_of_node(n); DmBank *B = M_bank(bi); if (!B) return;
    rd_reset(-1, et);
    if (d.kind == DN_EVENT) {
        const int e = dm_ev_index(B, ev_uid_of(n));
        if (e < 0 || B->ev[e].a.kind != DM_REF_RES) return;
        const int r = dm_res_index(B, B->ev[e].a.uid); if (r < 0 || dm_rd(B->rs[r].rec, 4) != et) return;
        g_rd_pool = B->ev[e].a.uid; g_rd_play = B->ev[e].uid;
    } else if (d.kind == DN_NODE) g_rd_pool = res_uid_of(n);
    const int r = dm_res_index(B, g_rd_pool); if (r < 0) return;
    g_rd_pkg = dm_rd(B->rs[r].rec, 0) >> 16;
    { char pn[96]; pool_name(bi, g_rd_pool, pn, sizeof pn); snprintf(g_rd_name, sizeof g_rd_name, "%s", pn);
      for (char *c = g_rd_name; *c; c++) if (*c == ' ' || *c == '/') *c = '_'; }   /* a name field takes no blanks */
    uint32_t mu[64], mv[64]; const int k = dm_members(B, &B->rs[r], mu, mv, 64);
    for (int i = 0; i < k && i < 64; i++) {
        const int t = dm_res_index(B, mu[i]);
        if (et == 10 && t >= 0 && dm_rd(B->rs[t].rec, 4) == 15 && !g_rd_silence_res) { g_rd_silence_res = mu[i]; g_rd_silence = mv[i] * 100.0f / 65536.0f; continue; }
        if (et == 4 && g_rd.Size && g_rd.back().res == mu[i]) { g_rd.back().value++; continue; }   /* a repeat */
        rd_add(B, mu[i], mv[i] * 100.0f / 65536.0f);
        if (et == 8) g_rd.back().value = (int)mv[i];
    }
    g_rd_mkplay = d.kind == DN_NODE && d.unreached && pkg_own(bi, g_rd_pkg);   /* one nothing reaches gets its Play here */
    g_rd_bank = bi;
    popup_request(et == 10 ? "Random###pool" : et == 8 ? "Switch###pool" : "Sequence###pool");   /* kept by pointer: a literal */
}

/* Create > Random... / Switch... / Sequence...: the Play's name first, then the pool's own dialog; nothing is
 * made until that dialog's OK */
static char g_rd_pkgname[96];
static void pool_new_begin(int group_node, uint32_t et)
{
    DareNode d; if (!g_proj || m_get(group_node, &d) || d.kind != DN_GROUP) return;
    rd_reset(bank_index_of_node(group_node), et);
    if (!M_bank(g_rd_bank)) return;
    g_rd_pkg = d.pkg; g_rd_mkplay = true;
    g_rd_scope_bank = g_rd_bank; g_rd_scope_pkg = d.pkg;   /* OK lists the package it was made in */
    group_label(&d, g_rd_pkgname, sizeof g_rd_pkgname);
    popup_request(et == 10 ? "New Random###poolnew" : et == 8 ? "New Switch###poolnew" : "New Sequence###poolnew");
}
static void pool_new_draw(void)
{
    char title[48]; snprintf(title, sizeof title, "New %s###poolnew", rd_kind(g_rd_et));
    if (!dlg_begin(title, 26.0f)) return;
    DmBank *B = M_bank(g_rd_bank);
    if (!g_proj || !B) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    const char *pre = g_rd_et == 10 ? "RA" : g_rd_et == 8 ? "SW" : "SE";
    if (grid_begin("##rn")) {
        grid_row("Package"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(g_rd_pkgname);
        grid_row("Name");
        if (ImGui::IsWindowAppearing()) { snprintf(g_rd_event, sizeof g_rd_event, "Play_%s_", pre); ImGui::SetKeyboardFocusHere(); }
        ImGui::InputText("##rnev", g_rd_event, sizeof g_rd_event, ImGuiInputTextFlags_CharsNoBlank);
        grid_end();
    }
    char why[200]; const char *bad = rd_event_bad(B, why, sizeof why);
    if (bad) text_colored_wrapped(COL_ERR, bad);
    /* the prefix alone is not a name yet */
    char bare[16]; snprintf(bare, sizeof bare, "Play_%s_", pre);
    if (dlg_buttons("OK", g_rd_event[0] && strcasecmp(g_rd_event, bare) && !bad)) {
        /* the pool takes the Play's name without "Play_": RA_MetalSound for Play_RA_MetalSound */
        snprintf(g_rd_name, sizeof g_rd_name, "%.39s", strncasecmp(g_rd_event, "Play_", 5) ? g_rd_event : g_rd_event + 5);
        ImGui::CloseCurrentPopup();
        popup_request(g_rd_et == 10 ? "Random###pool" : g_rd_et == 8 ? "Switch###pool" : "Sequence###pool");
    }
    ImGui::EndPopup();
}
static void pool_draw(void)
{
    char title[48]; snprintf(title, sizeof title, "%s###pool", rd_kind(g_rd_et));
    if (!modal_wide(title, 36.0f)) return;
    DmBank *B = M_bank(g_rd_bank);
    if (!g_proj || !B) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    const bool rnd = g_rd_et == 10, sw = g_rd_et == 8, seq = g_rd_et == 4;
    if (grid_begin("##rdg")) {
        grid_row("Name"); ImGui::InputText("##rdname", g_rd_name, sizeof g_rd_name, ImGuiInputTextFlags_CharsNoBlank);
        if (g_rd_mkplay) {
            grid_row("Event"); ImGui::InputTextWithHint("##rdev", "Play_Something", g_rd_event, sizeof g_rd_event, ImGuiInputTextFlags_CharsNoBlank);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Nothing plays this yet: OK makes this Play for it.");
        }
        grid_end();
    }
    char ev_why[200]; const char *ev_bad = g_rd_mkplay ? rd_event_bad(B, ev_why, sizeof ev_why) : NULL;
    if (ev_bad) text_colored_wrapped(COL_ERR, ev_bad);
    float total = g_rd_silence; for (int i = 0; i < g_rd.Size; i++) total += g_rd[i].pct;
    int drop = -1, up = -1;
    const float fs = ImGui::GetFontSize();
    if (ImGui::BeginTable("##rdt", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                          ImVec2(0.0f, ImGui::GetTextLineHeightWithSpacing() * 10.0f))) {
        ImGui::TableSetupColumn("Sound", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(rnd ? "Weight" : sw ? "Surface Type" : "Repeat", ImGuiTableColumnFlags_WidthFixed, fs * (sw ? 10.0f : 6.0f));
        ImGui::TableSetupColumn("##x", ImGuiTableColumnFlags_WidthFixed, fs * (seq ? 9.0f : 4.5f));
        ImGui::TableSetupScrollFreeze(0, 1); ImGui::TableHeadersRow();
        for (int i = 0; i < g_rd.Size; i++) {
            RdItem &r = g_rd[i];
            ImGui::PushID(i); ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(r.label);
            ImGui::TableNextColumn(); ImGui::SetNextItemWidth(-FLT_MIN);
            if (rnd) { ImGui::InputFloat("##w", &r.pct, 0.0f, 0.0f, "%.2f"); if (r.pct < 0.0f) r.pct = 0.0f; }
            else if (seq) { ImGui::InputInt("##rep", &r.value, 1, 1); r.value = r.value < 1 ? 1 : r.value > 64 ? 64 : r.value; }
            else {
                char cur[48]; const char *sn = surface_name((uint32_t)r.value);
                if (sn) snprintf(cur, sizeof cur, "SURFACE_%s", sn); else snprintf(cur, sizeof cur, "case %d", r.value);
                if (ImGui::BeginCombo("##case", cur, ImGuiComboFlags_HeightLarge)) {
                    for (int c = 0; surface_name((uint32_t)c); c++) {
                        char it[48]; snprintf(it, sizeof it, "SURFACE_%s", surface_name((uint32_t)c));
                        if (ImGui::Selectable(it, r.value == c)) r.value = c;
                    }
                    ImGui::EndCombo();
                }
            }
            ImGui::TableNextColumn();
            if (seq) {
                ImGui::BeginDisabled(i == 0); if (ImGui::SmallButton("Up")) up = i; ImGui::EndDisabled(); ImGui::SameLine();
                ImGui::BeginDisabled(i + 1 >= g_rd.Size); if (ImGui::SmallButton("Down")) up = i + 1; ImGui::EndDisabled(); ImGui::SameLine();
            }
            if (ImGui::SmallButton("Remove")) drop = i;
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (up > 0) { RdItem t = g_rd[up - 1]; g_rd[up - 1] = g_rd[up]; g_rd[up] = t; }
    if (drop >= 0) g_rd.erase(g_rd.Data + drop);
    ImGui::SetNextItemWidth(fs * 14.0f);
    if (ImGui::BeginCombo("##rdadd", "Add Sound", ImGuiComboFlags_HeightLarge)) {
        /* the package's own resources: a new sound comes in through Import Sounds, with its Play */
        for (int i = 0; i < B->nrs; i++) {
            const uint8_t *rec = B->rs[i].rec; const uint32_t t = dm_rd(rec, 4);
            if ((dm_rd(rec, 0) >> 16) != g_rd_pkg || B->rs[i].uid == g_rd_pool) continue;
            /* only what retail nests: a Random holds Samples (its Silence is the field below), a Sequence
             * Samples, Randoms and Silences, a Switch Samples, Randoms, Switches and Silences */
            if (!(t == 1 || (!rnd && (t == 10 || t == 15)) || (sw && t == 8))) continue;
            bool have = false; for (int k = 0; k < g_rd.Size && !have; k++) have = g_rd[k].res == B->rs[i].uid;
            char lb[96]; rd_label(B, B->rs[i].uid, lb, sizeof lb);
            ImGui::PushID(i);
            if (ImGui::Selectable(lb, false, have && !seq ? ImGuiSelectableFlags_Disabled : 0) && g_rd.Size < 64) { rd_add(B, B->rs[i].uid, 0.0f); if (rnd) rd_equal(); }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (rnd) {
        ImGui::SameLine();
        if (ImGui::Button("Set Equal Probabilities")) rd_equal();
        if (grid_begin("##rds")) {
            grid_row("Silence"); ImGui::SetNextItemWidth(fs * 6.0f);
            ImGui::InputFloat("##rdsil", &g_rd_silence, 0.0f, 0.0f, "%.2f %%");
            g_rd_silence = g_rd_silence < 0.0f ? 0.0f : g_rd_silence > 100.0f ? 100.0f : g_rd_silence;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("The chance this plays nothing.");
            grid_end();
        }
        if (total < 99.95f || total > 100.05f) {
            char w[96]; snprintf(w, sizeof w, "The weights add up to %.2f%%. OK scales them to 100%%.", total);
            text_colored_wrapped(COL_WARN, w); }
    }
    int steps = 0; for (int i = 0; i < g_rd.Size; i++) steps += seq ? g_rd[i].value : 1;
    bool dup = false; for (int i = 0; sw && i < g_rd.Size; i++) for (int k = i + 1; k < g_rd.Size; k++) dup = dup || g_rd[i].value == g_rd[k].value;
    if (dup) text_colored_wrapped(COL_WARN, "Two sounds share a surface type; only one of them plays on it.");
    if (steps > 64) text_colored_wrapped(COL_ERR, "A Sequence holds at most 64 steps.");
    if (dlg_buttons("OK", g_rd.Size > 0 && g_rd_name[0] && steps <= 64 && (!g_rd_mkplay || (g_rd_event[0] && !ev_bad)))) {
        DarePoolItem it[65]; int n = 0;
        for (int i = 0; i < g_rd.Size && n < 64; i++)
            for (int k = 0; k < (seq ? g_rd[i].value : 1) && n < 64; k++) {
                it[n].res = g_rd[i].res;
                it[n++].value = rnd ? (uint32_t)(g_rd[i].pct * 655.36f + 0.5f) : sw ? (uint32_t)g_rd[i].value : 0;
            }
        if (rnd && g_rd_silence > 0.0f && n < 64) { it[n].res = g_rd_silence_res; it[n++].value = (uint32_t)(g_rd_silence * 655.36f + 0.5f); }
        const bool made = !g_rd_pool; uint32_t pool = 0;
        const int rc = op_pool_set(g_proj, g_rd_bank, g_rd_et, g_rd_pkg, g_rd_pool, g_rd_play, g_rd_mkplay ? g_rd_event : NULL,
                                   g_rd_name, it, n, &pool);
        stem_cache_clear();
        if (rc) dlg_fail("%s", op_error());
        else {
            char msg[160];
            if (g_rd_mkplay) snprintf(msg, sizeof msg, "%s %s, played by %s.", rd_kind(g_rd_et), made ? "created" : "updated", g_rd_event);
            else             snprintf(msg, sizeof msg, "%s %s.", rd_kind(g_rd_et), made ? "created" : "updated");
            if (g_rd_play) edit_done_event(0, msg, g_rd_bank, g_rd_play);
            else           edit_done(0, msg, g_rd_bank, pool);
            rd_rescope(pool);
            g_rd_bank = -1;
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::EndPopup();
}
/* Create > Dialogue Lines from WAV...: each WAV a line of S<Map>_Voice streamed from the map's .LS0, at
 * retail's usual -8 dB unless the map's lines already have a level */
static int   g_dl_bank = -1;
static char  g_dl_pkg[64], g_dl_ls0[64], g_dl_name[96];
static char  g_dl_wav[IS_MAX][1024];
static int   g_dl_n, g_dl_cur, g_dl_added, g_dl_skipped;
static float g_dl_db = -8.0f;
static void dialogue_name(void)
{
    char dir[1024], base[256]; path_split(g_dl_wav[g_dl_cur], dir, sizeof dir, base, sizeof base);
    char *dot = strrchr(base, '.'); if (dot) *dot = 0;
    for (char *c = base; *c; c++) if (!isalnum((unsigned char)*c) && *c != '_') *c = '_';
    snprintf(g_dl_name, sizeof g_dl_name, "Play_%.88s", base);
    g_dlg_err[0] = 0;
}
static void dialogue_begin(int node, const char *pkg)
{
    const int bi = bank_index_of_node(node); DmBank *B = M_bank(bi);
    if (!g_proj || !B) return;
    g_dl_n = redare_pick_files_filtered(g_out, g_dl_wav[0], 1024, IS_MAX, "Dialogue lines (16-bit mono PCM WAV)", "*.wav");
    if (g_dl_n <= 0) return;
    g_dl_bank = bi; g_dl_cur = g_dl_added = g_dl_skipped = 0;
    if (pkg && *pkg) snprintf(g_dl_pkg, sizeof g_dl_pkg, "%s", pkg);
    else             snprintf(g_dl_pkg, sizeof g_dl_pkg, "S%.55s_Voice", B->name);
    /* the map's own stream and level when it has lines already; else <Map>.LS0 at -8 dB */
    snprintf(g_dl_ls0, sizeof g_dl_ls0, "%.59s.LS0", B->name); g_dl_db = -8.0f;
    {   static uint32_t r[4096]; static char st[4096][64];
        const int k = op_voice_lines(g_proj, bi, r, NULL, st, NULL, 4096);
        for (int j = 0; j < k; j++) { if (!strncasecmp(st[j], "Music_", 6)) continue;
            snprintf(g_dl_ls0, sizeof g_dl_ls0, "%s", st[j]);
            const int ri = dm_res_index(B, r[j]); if (ri >= 0) g_dl_db = (float)(int32_t)dm_rd(B->rs[ri].rec, 0x18) / 65536.0f;
            break; } }
    dialogue_name();
    popup_request("Import Dialogue");
}
static void dialogue_draw(void)
{
    if (!dlg_begin("Import Dialogue", 30.0f)) return;
    if (!g_proj || g_dl_bank < 0 || g_dl_cur >= g_dl_n) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    if (grid_begin("##dl")) {
        char dir[1024], base[256]; path_split(g_dl_wav[g_dl_cur], dir, sizeof dir, base, sizeof base);
        grid_row("File"); ImGui::TextUnformatted(base);
        if (g_dl_n > 1) { ImGui::SameLine(); ImGui::TextDisabled("(%d of %d)", g_dl_cur + 1, g_dl_n); }
        grid_row("Package"); ImGui::InputText("##dlpkg", g_dl_pkg, sizeof g_dl_pkg, ImGuiInputTextFlags_CharsNoBlank);
        grid_row("Name");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::InputText("##dlname", g_dl_name, sizeof g_dl_name, ImGuiInputTextFlags_CharsNoBlank);
        grid_row("Level"); ImGui::SliderFloat("##dldb", &g_dl_db, -20.0f, 0.0f, "%.1f dB");
        grid_end();
    }
    const ImGuiStyle &st = ImGui::GetStyle();
    if (g_dlg_err[0]) text_colored_wrapped(COL_ERR, g_dlg_err);
    ImGui::Separator();
    const float bw = ImGui::GetFontSize() * 6.0f;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImMax(0.0f, ImGui::GetContentRegionAvail().x - (bw * 4.0f + st.ItemSpacing.x * 3.0f)));
    const bool ok = g_dl_pkg[0] && g_dl_name[0];
    ImGui::BeginDisabled(!ok);
    bool one = ImGui::Button("Import", ImVec2(bw, 0.0f));
    if (ok && !ImGui::IsAnyItemActive() && ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Enter, false)) one = true;
    ImGui::SameLine(); const bool all = ImGui::Button("Import All", ImVec2(bw, 0.0f));
    ImGui::EndDisabled();
    ImGui::SameLine(); const bool skip = ImGui::Button("Skip", ImVec2(bw, 0.0f));
    ImGui::SameLine(); bool stop = ImGui::Button("Cancel", ImVec2(bw, 0.0f)) || (ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape, false));
    if (one || all) {
        /* Import: this file under its name. Import All: it and every file after it, each named from its file */
        const char *w[IS_MAX]; const char *nm[IS_MAX] = { g_dl_name };
        const int k = all ? g_dl_n - g_dl_cur : 1;
        for (int i = 0; i < k; i++) w[i] = g_dl_wav[g_dl_cur + i];
        int added = 0, skipped = 0;
        const int rc = op_import_voice(g_proj, g_dl_bank, g_dl_pkg, w, nm, k, g_dl_ls0, (long)(g_dl_db * 65536.0f), &added, &skipped);
        stem_cache_clear();
        if (rc) dlg_fail("%s", op_error());
        else if (!all && skipped) dlg_fail("%s.%s already plays a line.", g_dl_pkg, g_dl_name);
        else {
            g_dl_added += added; g_dl_skipped += skipped; g_dl_cur += k;
            edit_done(0, "Line imported.", g_dl_bank, 0);
            if (g_dl_cur < g_dl_n) dialogue_name();
        }
    } else if (skip) {
        if (++g_dl_cur < g_dl_n) dialogue_name();
    }
    if (g_dl_cur >= g_dl_n) stop = true;
    if (stop) {
        if (g_dl_added || g_dl_skipped) {
            char msg[200];
            if (g_dl_skipped) snprintf(msg, sizeof msg, "%d line%s imported into %s; %d already there.", g_dl_added, g_dl_added == 1 ? "" : "s", g_dl_pkg, g_dl_skipped);
            else              snprintf(msg, sizeof msg, "%d line%s imported into %s.", g_dl_added, g_dl_added == 1 ? "" : "s", g_dl_pkg);
            set_status("%s", msg);
        }
        g_dl_bank = -1;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}
static void rename_draw(void)
{
    if (!dlg_begin("Rename Sound Map")) return;
    if (!g_proj || g_rn_bank < 0) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    char why[96] = "";
    const bool ok = dare_mint_name_ok(g_rn_name, why, sizeof why) != 0;
    if (grid_begin("##rn")) {
        grid_row("Sound Map"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(g_rn_own);
        grid_row("New Name"); ImGui::InputTextWithHint("##name", "The map's package name", g_rn_name, sizeof g_rn_name, ImGuiInputTextFlags_CharsNoBlank);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The game loads the sound map named after the level; its first 5 characters are the level code.");
        grid_end();
    }
    if (!ok) { sentence_case(why); text_colored_wrapped(COL_ERR, why); }
    if (dlg_buttons("Rename", ok && strcmp(g_rn_name, g_rn_own))) {
        char msg[260]; snprintf(msg, sizeof msg, "Sound map %s renamed to %s.", g_rn_own, g_rn_name);
        dlg_done(op_rename_bank(g_proj, g_rn_bank, g_rn_name), msg, g_rn_bank, 0);
    }
    ImGui::EndPopup();
}

/* Build All's and Sync from Map's report, as tall as it needs; a build that found sounds the map names
 * but no bank holds offers the sync */
static void build_draw(void)
{
    if (!dlg_begin("Level Report", 34.0f)) return;
    int lines = 1; for (const char *c = g_build.text; *c; c++) lines += *c == '\n';
    ImGui::InputTextMultiline("##report", g_build.text, sizeof g_build.text,
                              ImVec2(-1.0f, ImGui::GetTextLineHeightWithSpacing() * (float)ImMin(lines, 18)), ImGuiInputTextFlags_ReadOnly);
    if (g_build.missing > 0 && !strncmp(g_build.text, "Building", 8) && can_build()) {
        if (ImGui::Button("Sync from Map")) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); sync_level(); return; }
    }
    if (dlg_buttons("Close", true, NULL)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

/* "New Map Container...": a level is both containers, the shape retail ships: an SM0 with the map bank beside
 * fix, an English\MAPS.LM0 with its dialogue bank beside an empty fixLM */
enum { NB_SOUNDS, NB_DIALOGUE, NB_LEVEL };
static int  g_nb_kind = NB_LEVEL;
static bool g_nb_fix = true, g_nb_surf = true;
static char g_nb_name[40];
static char g_nb_dir[1024];
/* in an install the map's folder is <Sounds>\<name>, where the game loads it from and the fix bank is
 * seeded from, until a folder is picked */
static bool g_nb_auto;
/* the install's maps, for the name: the bank must be named after the map package */
static char g_nb_maps[512][64];
static int  g_nb_nmaps;
static void newbank_begin(void)
{
    g_nb_auto = g_game != GAME_NONE;
    if (!g_nb_dir[0] && !g_nb_auto) snprintf(g_nb_dir, sizeof g_nb_dir, "%s", g_out);
    g_nb_nmaps = 0;
    if (g_game) { char md[1100]; snprintf(md, sizeof md, "%.1000s\\..\\Maps", g_sounds); g_nb_nmaps = dare_map_list(md, g_nb_maps, 512); }
    popup_request("New Map Container");
}
static void newbank_draw(void)
{
    if (!dlg_begin("New Map Container", 36.0f)) return;
    char why[96] = "";
    const bool okname = dare_mint_name_ok(g_nb_name, why, sizeof why) != 0;
    if (g_nb_auto) snprintf(g_nb_dir, sizeof g_nb_dir, "%.900s\\%s", g_sounds, g_nb_name);
    const char sep = strchr(g_nb_dir, '\\') ? '\\' : '/';
    char sm0[1100], lm0[1100];
    snprintf(sm0, sizeof sm0, "%.1000s%cMAPS.SM0", g_nb_dir, sep);
    snprintf(lm0, sizeof lm0, "%.1000s%c%s%cMAPS.LM0", g_nb_dir, sep, nb_lang(), sep);
    const bool has_sm0 = g_nb_name[0] && file_is(sm0), has_lm0 = g_nb_name[0] && file_is(lm0);
    const bool sounds = g_nb_kind != NB_DIALOGUE && !nb_ct();
    char lmname[24], msg[160]; snprintf(lmname, sizeof lmname, "%s\\MAPS.LM0", nb_lang());
    if (grid_begin("##nb")) {
        grid_row("Type");
        ImGui::RadioButton("Level (both)", &g_nb_kind, NB_LEVEL); ImGui::SameLine();
        ImGui::RadioButton("Sounds (MAPS.SM0)", &g_nb_kind, NB_SOUNDS); ImGui::SameLine();
        snprintf(msg, sizeof msg, "Dialogue (%s)", lmname);
        ImGui::RadioButton(msg, &g_nb_kind, NB_DIALOGUE);
        grid_row("Sound Map");
        ImGui::SetNextItemWidth(-(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x));
        ImGui::InputTextWithHint("##nm", "Named after the level", g_nb_name, sizeof g_nb_name, ImGuiInputTextFlags_CharsNoBlank);
        ImGui::SameLine();
        ImGui::BeginDisabled(g_nb_nmaps == 0);
        if (ImGui::BeginCombo("##maps", NULL, ImGuiComboFlags_NoPreview | ImGuiComboFlags_PopupAlignLeft)) {
            for (int i = 0; i < g_nb_nmaps; i++)
                if (ImGui::Selectable(g_nb_maps[i], !strcasecmp(g_nb_maps[i], g_nb_name)))
                    snprintf(g_nb_name, sizeof g_nb_name, "%s", g_nb_maps[i]);
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip(g_nb_nmaps ? "The maps in this install (UnrealEd's Auto and Autoplay saves are left out)" : "No maps found in this install");
        if (sounds) {
            grid_row("Map Fix"); ImGui::Checkbox("Copy from this install", &g_nb_fix);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Without fix, global and Fisher sounds are silent on this map.");
        }
        if (g_nb_kind == NB_LEVEL && !nb_ct()) {
            grid_row("Surfaces"); ImGui::Checkbox("Every surface", &g_nb_surf);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Footsteps, NPC footsteps and bullet impacts on every surface type, with the fence ricochet.\n"
                                                          "The game reaches them through EnhancedSC's Special.Play_Switch_*_Custom.");
        }
        grid_row("Folder");
        ImGui::SetNextItemWidth(less_button("Browse..."));
        if (ImGui::InputText("##dir", g_nb_dir, sizeof g_nb_dir)) g_nb_auto = false;
        ImGui::SameLine();
        if (ImGui::Button("Browse...") && redare_pick_folder(g_nb_dir, (int)sizeof g_nb_dir)) g_nb_auto = false;
        grid_end();
    }
    /* like a clone into a folder that is not empty: what is there is opened, never replaced */
    const bool done = g_nb_kind == NB_LEVEL ? has_sm0 && has_lm0 : g_nb_kind == NB_SOUNDS ? has_sm0 : has_lm0;
    if (!okname && g_nb_name[0]) { sentence_case(why); text_colored_wrapped(COL_ERR, why); }
    else if (done) {
        if (g_nb_kind == NB_DIALOGUE) snprintf(msg, sizeof msg, "This level already has %s.", lmname);
        text_colored_wrapped(COL_WARN, g_nb_kind == NB_DIALOGUE ? msg :
                                       g_nb_kind == NB_SOUNDS ? "This level already has MAPS.SM0." : "This level already has both containers.");
    }
    else if (g_nb_kind == NB_LEVEL && (has_sm0 || has_lm0)) {
        if (has_sm0) snprintf(msg, sizeof msg, "MAPS.SM0 is already there and stays as it is: only %s is created.", lmname);
        else snprintf(msg, sizeof msg, "%s is already there and stays as it is: only MAPS.SM0 is created.", lmname);
        text_colored_wrapped(COL_WARN, msg);
    }
    if (dlg_buttons(done ? "Open Existing" : "Create", okname && g_nb_dir[0] && g_job_kind == JOB_NONE)) {
        int rc;
        if (done) {
            const char *c = g_nb_kind == NB_DIALOGUE ? lm0 : sm0;
            char path[1200]; snprintf(path, sizeof path, "%s.redare", c);
            snprintf(g_path, sizeof g_path, "%s", file_is(path) ? path : c);
            open_tree(); rc = m_open() ? 0 : 1;
        }
        else if (g_nb_kind == NB_LEVEL) rc = mint_level(g_nb_name, g_nb_fix ? 1 : 0, g_nb_surf && !nb_ct() ? 1 : 0, g_nb_dir);
        else rc = mint_container(g_nb_name, g_nb_kind == NB_DIALOGUE, g_nb_fix ? 1 : 0, g_nb_dir);
        if (rc) dlg_fail("%s", g_status);
        else ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

static const char* vi_base(const char *p)
{
    const char *a = strrchr(p, '\\'), *b = strrchr(p, '/');
    if (b > a) a = b;
    return a ? a + 1 : p;
}

static void import_wav(int group_node)
{
    DareNode g; if (m_get(group_node, &g) || g.kind != DN_GROUP) return;
    char wav[1024]; snprintf(wav, sizeof wav, "%s", g_out);
    if (!redare_pick_file_filtered(wav, (int)sizeof wav, "WAV (16-bit mono PCM)", "*.wav")) return;
    char dir[1024], base[256]; path_split(wav, dir, sizeof dir, base, sizeof base);
    char *dot = strrchr(base, '.'); if (dot) *dot = 0;
    int bi = bank_index_of_node(group_node);
    uint32_t ref = 0;
    int rc = op_add_sample(g_proj, bi, g.pkg, wav, base, &ref);
    edit_done(rc, "Sample added. Nothing plays it yet.", bi, ref);
}
static void new_pool(int leaf, uint32_t etype)
{
    DareNode d; if (m_get(leaf, &d) || d.kind != DN_LEAF) return;
    int bi = bank_index_of_node(leaf);
    uint32_t mem = res_uid_of(leaf), ref = 0;
    char nick[64]; snprintf(nick, sizeof nick, "%s_%s", etype == 10 ? "RA" : etype == 8 ? "SW" : "SE", d.file ? d.file : "pool");
    char *dot = strrchr(nick, '.'); if (dot) *dot = 0;
    int rc = op_add_pool(g_proj, bi, etype, d.pkg, nick, &mem, 1, &ref);
    edit_done(rc, etype == 10 ? "Random created." : etype == 8 ? "Switch created." : "Sequence created.", bi, ref);
}

/* external entities: every external Sample of one pointed at a new file's segments, at once */
static int  g_dir_bank = -1;
static char g_ent_file[5][1024];            /* common_music, region_music, stream, level_voice, soundbank */
static char g_ent_now[5][64];               /* the file each is pointed at, when this project pointed it */
static const char *ENT_NAMES[5] = { "common_music", "region_music", "stream", "level_voice", "soundbank" };
static void entities_open(int bank_node)
{
    g_dir_bank = bank_index_of_node(bank_node);
    for (int i = 0; i < 5; i++) { g_ent_now[i][0] = 0; op_get_entity(g_proj, g_dir_bank, ENT_NAMES[i], g_ent_now[i], sizeof g_ent_now[i]); }
    popup_request("Stream Files");
}
static void entities_draw(void)
{
    if (!dlg_begin("Stream Files", 40.0f)) return;
    if (!g_proj || !M_bank(g_dir_bank)) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    const int bi = g_dir_bank;
    static const char *const LABEL[4] = { "Common Music", "Region Music", "Level Stream", "Level Voice" };
    if (grid_begin("##ent")) {
        grid_row("Sound Map"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(bank_name_ix(bi));
        for (int i = 0; i < 4; i++) {
            ImGui::PushID(i);
            grid_row(LABEL[i]);
            const ImGuiStyle &st = ImGui::GetStyle();
            ImGui::SetNextItemWidth(less_button("Browse...") + less_button("Apply") + st.ItemSpacing.x);
            ImGui::InputTextWithHint("##f", g_ent_now[i][0] ? g_ent_now[i] : "A file", g_ent_file[i], sizeof g_ent_file[i]);
            ImGui::SameLine();
            if (ImGui::Button("Browse...")) { char f[1024]; snprintf(f, sizeof f, "%s", g_ent_file[i][0] ? g_ent_file[i] : g_out); if (redare_pick_file_filtered(f, (int)sizeof f, i < 2 ? "Music stream (Music_*.SS0 / .LS0)" : i == 2 ? "Level stream (STREAM.SS0)" : "Level voice (<map>.LS0)", "*.SS0;*.LS0")) snprintf(g_ent_file[i], sizeof g_ent_file[i], "%s", f); }
            ImGui::SameLine();
            ImGui::BeginDisabled(!g_ent_file[i][0]);
            if (ImGui::Button("Apply")) {
                int rc = op_set_entity(g_proj, bi, ENT_NAMES[i], g_ent_file[i]);
                if (rc) dlg_fail("%s", op_error());
                else {
                    char msg[300]; snprintf(msg, sizeof msg, "%s now uses %s.", LABEL[i], vi_base(g_ent_file[i]));
                    edit_done(0, msg, bi, 0); g_dlg_err[0] = 0;
                    op_get_entity(g_proj, bi, ENT_NAMES[i], g_ent_now[i], sizeof g_ent_now[i]); g_ent_file[i][0] = 0;
                }
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        grid_end();
    }
    if (dlg_buttons("Close", true, NULL)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

/* the project's Play_Theme_* exports (the symbol DB off the UAX), sorted by name; shared by the
 * donor bind and the Volume Cue dialog */
static uint32_t g_thx_ids[512]; static char g_thx_names[512][128]; static int g_thx_n = -1;
static void theme_exports_load(void)
{
    g_thx_n = 0;
    for (int i = 0; g_proj && i < dp_nsym(g_proj) && g_thx_n < 512; i++) { uint32_t id; const char *nm = dp_sym_at(g_proj, i, &id); const char *dot = nm ? strchr(nm, '.') : NULL;
        if (dot && !strncmp(dot + 1, "Play_Theme", 10)) { g_thx_ids[g_thx_n] = id; snprintf(g_thx_names[g_thx_n], 128, "%s", nm); g_thx_n++; } }
    for (int a = 0; a < g_thx_n; a++) for (int b = a + 1; b < g_thx_n; b++) if (strcmp(g_thx_names[a], g_thx_names[b]) > 0) { uint32_t t = g_thx_ids[a]; g_thx_ids[a] = g_thx_ids[b]; g_thx_ids[b] = t; char tn[128]; memcpy(tn, g_thx_names[a], 128); memcpy(g_thx_names[a], g_thx_names[b], 128); memcpy(g_thx_names[b], tn, 128); }
}
static bool theme_in_bank(int bi, uint32_t id) { return bank_has_event_id(bi, id); }

/* "Add Volume Cue...": writes the export into the .uax, re-reads the names and mints the cue, in that order. The
 * .uax is outside the project's undo, so its writer keeps a .uax.bak. */
static int   g_ca_bank = -1;
static int   g_ca_theme = 0;                 /* 1-based into g_thx_*; 0 = nothing picked */
static int   g_ca_fam = 1;                   /* 0 Init, 1 VolIn, 2 VolOut */
static char  g_ca_name[160];                 /* the cue's export name, editable; refilled when the theme, cue or track changes */
static int   g_ca_track = 1;
static float g_ca_db = -6.0f, g_ca_fade = 1.5f;
static int   g_ca_curve = 0;
static char  g_ca_uax[1024];                 /* the package file the export is written into */
static char  g_ca_sig[1300];                 /* what the cached uax answers below were read for */
static int   g_ca_have;                      /* the package opened and answered */
static int   g_ca_exported;                  /* the .uax already exports this name */
static uint32_t g_ca_exid;                   /* ... with this id */
static uint32_t g_ca_free;                   /* next free id in the package, 0 = could not derive */
static char  g_ca_uaxerr[160];
static const char *CUE_FAM[3] = { "Init", "VolIn", "VolOut" };
/* a cue's fade curve (+0x14), by the shape the engine gives it */
static const char *const g_fade_names[12] = { "linear", "log", "pow 9", "pow 12", "pow 18", "pow 3", "pow 4", "pow 5",
                                              "S-curve 1.5", "S-curve 0.75", "inverse S-curve 5", "inverse S-curve 5.75" };

/* the package and stem the picked theme export names: Water.Play_Theme_MTT_321_1 -> "Water",
 * "Theme_MTT_321_1", which is exactly how op_add_theme_cues reads them */
static bool ca_theme_parts(char *pkg, size_t pcap, char *stem, size_t scap)
{
    if (g_ca_theme < 1 || g_ca_theme > g_thx_n) return false;
    const char *nm = g_thx_names[g_ca_theme - 1], *dot = strchr(nm, '.');
    if (!dot || strncmp(dot + 1, "Play_", 5)) return false;
    snprintf(pkg, pcap, "%.*s", (int)(dot - nm), nm);
    snprintf(stem, scap, "%s", dot + 6);
    return true;
}
/* the cue part of the name, "VolIn2" in VolIn2_Theme_MTT_321_1Track1: a typed number is a variant */
static void ca_prefix(char *out, size_t cap)
{
    const char *us = strchr(g_ca_name, '_');
    if (us && us > g_ca_name) snprintf(out, cap, "%.*s", (int)(us - g_ca_name), g_ca_name);
    else                      snprintf(out, cap, "%s", CUE_FAM[g_ca_fam]);
}
/* the export the engine looks the cue up by: <cue>_<stem>Track<N> */
static void ca_name_reset(void)
{
    char pkg[64], stem[96];
    if (ca_theme_parts(pkg, sizeof pkg, stem, sizeof stem)) snprintf(g_ca_name, sizeof g_ca_name, "%s_%sTrack%d", CUE_FAM[g_ca_fam], stem, g_ca_track);
    else g_ca_name[0] = 0;
}
static bool ca_cue_name(char *out, size_t cap)
{
    snprintf(out, cap, "%s", g_ca_name);
    return g_ca_name[0] != 0;
}
static bool ca_in_bank(const char *event)
{
    DmBank *B = M_bank(g_ca_bank); if (!B) return false;
    for (int k = 0; k < B->nev; k++) { const char *n = sym_name(dm_rd(B->ev[k].rec, 0)), *dot = strchr(n, '.'); if (dot && !strcmp(dot + 1, event)) return true; }
    return false;
}
/* re-read the package for this name: does it export it already, and what id would a new one take */
static void ca_refresh(void)
{
    char ev[160]; ca_cue_name(ev, sizeof ev);
    char sig[1300]; snprintf(sig, sizeof sig, "%s|%s", g_ca_uax, ev);
    if (!strcmp(sig, g_ca_sig)) return;
    snprintf(g_ca_sig, sizeof g_ca_sig, "%s", sig);
    g_ca_have = g_ca_exported = 0; g_ca_exid = 0; g_ca_free = 0; g_ca_uaxerr[0] = 0;
    if (!g_ca_uax[0] || !ev[0]) return;
    DareUaxPkg *u = dare_uaxpkg_open(g_ca_uax);
    if (!u) { snprintf(g_ca_uaxerr, sizeof g_ca_uaxerr, "%s", dare_uaxpkg_error()); return; }
    g_ca_have = 1;
    int i = dare_uaxpkg_find(u, ev);
    if (i >= 0) { g_ca_exported = 1; dare_uaxpkg_get(u, i, NULL, 0, &g_ca_exid, NULL, 0); }
    g_ca_free = g_proj ? op_next_name_id(g_proj, u) : 0;
    dare_uaxpkg_close(u);
}
static void cue_add_begin(int bank_node)
{
    int B = bank_node_of(bank_node);
    DareNode d; if (!g_proj || B < 0 || m_get(B, &d) || d.kind != DN_BANK) return;
    g_ca_bank = bank_index_of_node(B); g_thx_n = -1; theme_exports_load();
    /* default to a theme this bank actually fires -- a cue on a theme it does not play is dead */
    g_ca_theme = 0;
    for (int i = 0; i < g_thx_n && !g_ca_theme; i++) if (theme_in_bank(g_ca_bank, g_thx_ids[i])) g_ca_theme = i + 1;
    if (!g_ca_theme && g_thx_n) g_ca_theme = 1;
    g_ca_sig[0] = 0;
    char pkg[64], stem[96], sep = strchr(proj_uaxdir(), '\\') ? '\\' : '/';
    if (ca_theme_parts(pkg, sizeof pkg, stem, sizeof stem)) snprintf(g_ca_uax, sizeof g_ca_uax, "%s%c%s.uax", proj_uaxdir(), sep, pkg);
    else                                                    snprintf(g_ca_uax, sizeof g_ca_uax, "%s", proj_uaxdir());
    ca_name_reset();
    { long t = 0, f = 0, c = 0; char pre[32]; ca_prefix(pre, sizeof pre);
      op_cue_defaults(pre, g_ca_track, &t, &f, &c);
      g_ca_db = (float)t / 65536.0f; g_ca_fade = (float)f / 65536.0f; g_ca_curve = (int)c; }
    popup_request("Add Volume Cue");
}
/* a stale symbol DB refuses the very cue the write made possible, so the order is load-bearing. `id` is the new
 * export's id, ignored when the package already exports the name. */
static int ca_commit(char *msg, size_t cap, uint32_t id)
{
    if (msg && cap) msg[0] = 0;
    char ev[200]; if (!ca_cue_name(ev, sizeof ev)) { snprintf(msg, cap, "Pick a theme first."); return 1; }
    char pkg[64], stem[96]; if (!ca_theme_parts(pkg, sizeof pkg, stem, sizeof stem)) { snprintf(msg, cap, "The theme's name can't be read."); return 1; }
    char udir[1024], ubase[256]; path_split(g_ca_uax, udir, sizeof udir, ubase, sizeof ubase);
    const bool inproj = same_path(udir, proj_uaxdir());
    int rc = 0, had = 0; char bak[1100] = "";

    DareUaxPkg *u = dare_uaxpkg_open(g_ca_uax);
    if (!u) { snprintf(msg, cap, "%s: %s", ubase, dare_uaxpkg_error()); return 1; }
    int at = dare_uaxpkg_find(u, ev);
    if (at >= 0) { had = 1; dare_uaxpkg_get(u, at, NULL, 0, &id, NULL, 0); }
    else if (dare_uaxpkg_add_sound(u, ev, id, NULL) || dare_uaxpkg_save(u, g_ca_uax, bak, sizeof bak)) {
        snprintf(msg, cap, "%s: %s", ubase, dare_uaxpkg_error()); rc = 1;
    }
    dare_uaxpkg_close(u);
    if (bak[0]) dare_log(DARE_LOG_INFO, "uax: kept the previous package as %s\n", bak);
    g_ca_sig[0] = 0; g_thx_n = -1;
    if (rc) return rc;

    if (!inproj) {
        snprintf(msg, cap, "%s added to %s. It is outside the project's UAX folder, so no cue was added.", ev, ubase);
        return 0;
    }
    if (dp_reload_symbols(g_proj, proj_uaxdir())) { stem_cache_clear();
        snprintf(msg, cap, "%s added to %s, but reloading the names failed. No cue added.", ev, ubase);
        return 1;
    }
    stem_cache_clear();
    int32_t t16 = (int32_t)(db_q(g_ca_db) * 65536.0f);
    uint32_t f16 = (uint32_t)(g_ca_fade > 0 ? g_ca_fade * 65536.0f + 0.5f : 0);
    rc = op_add_cue(g_proj, g_ca_bank, id, t16, f16, (uint32_t)(g_ca_curve > 0 ? g_ca_curve : 0), (uint32_t)g_ca_track, NULL);
    if (rc) snprintf(msg, cap, "%s has %s, but the cue was refused: %s", ubase, ev, op_error());
    else    snprintf(msg, cap, "Volume cue %s added (%.2f dB over %.2f s, track %d)%s.",
                     ev, db_q(g_ca_db), g_ca_fade, g_ca_track, had ? "" : ", name added to the .uax");
    return rc;
}
static void cue_add_draw(void)
{
    if (!dlg_begin("Add Volume Cue", 36.0f)) return;
    if (!g_proj || !M_bank(g_ca_bank)) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    const int bi = g_ca_bank;
    if (g_thx_n < 0) theme_exports_load();
    ca_refresh();
    char ev[160]; const bool named = ca_cue_name(ev, sizeof ev);
    char udir[1024], ubase[256]; path_split(g_ca_uax, udir, sizeof udir, ubase, sizeof ubase);
    const bool inproj = same_path(udir, proj_uaxdir());
    const bool cued = named && ca_in_bank(ev);

    if (grid_begin("##ca")) {
        grid_row("Sound Map"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(bank_name_ix(bi));
        grid_row("Theme");
        { char cur[180];
          if (!g_ca_theme) snprintf(cur, sizeof cur, g_thx_n ? "Pick a theme" : "No Play_Theme names in this project");
          else snprintf(cur, sizeof cur, "%s%s", g_thx_names[g_ca_theme - 1], theme_in_bank(bi, g_thx_ids[g_ca_theme - 1]) ? "  (in this sound map)" : "  (not in this sound map)");
          if (ImGui::BeginCombo("##theme", cur, ImGuiComboFlags_HeightLarge)) {
              for (int i = 0; i < g_thx_n; i++) { char row[180]; snprintf(row, sizeof row, "%s%s##%d", g_thx_names[i], theme_in_bank(bi, g_thx_ids[i]) ? "  (in this sound map)" : "", i);
                  if (ImGui::Selectable(row, g_ca_theme == i + 1)) {
                      g_ca_theme = i + 1;
                      char pkg[64], stem[96], sep = strchr(proj_uaxdir(), '\\') ? '\\' : '/';
                      if (ca_theme_parts(pkg, sizeof pkg, stem, sizeof stem)) snprintf(g_ca_uax, sizeof g_ca_uax, "%s%c%s.uax", proj_uaxdir(), sep, pkg);
                      ca_name_reset();
                  } }
              ImGui::EndCombo(); } }
        grid_row("Cue"); if (ImGui::Combo("##fam", &g_ca_fam, CUE_FAM, 3)) ca_name_reset();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Init mutes a track, VolIn fades it up, VolOut fades it down.");
        grid_row("Track"); if (ImGui::Combo("##layer", &g_ca_track, "0 (music)\0" "1\0" "2\0")) ca_name_reset();
        grid_row("Level"); ImGui::InputFloat("##db", &g_ca_db, 0, 0, "%.2f dB");
        grid_row("Fade"); ImGui::InputFloat("##fade", &g_ca_fade, 0, 0, "%.2f s");
        grid_row("Curve"); { int cv = g_ca_curve >= 0 && g_ca_curve < 12 ? g_ca_curve : 0; if (ImGui::Combo("##curve", &cv, g_fade_names, 12)) g_ca_curve = cv; }
        grid_row("");
        if (ImGui::Button("Retail Values")) {
            long t = 0, f = 0, c = 0; char pre[32]; ca_prefix(pre, sizeof pre);
            op_cue_defaults(pre, g_ca_track, &t, &f, &c);
            g_ca_db = (float)t / 65536.0f; g_ca_fade = (float)f / 65536.0f; g_ca_curve = (int)c;
        }
        grid_row("Package");
        ImGui::SetNextItemWidth(less_button("Browse..."));
        ImGui::InputText("##uax", g_ca_uax, sizeof g_ca_uax);
        ImGui::SameLine();
        if (ImGui::Button("Browse...")) { char f[1024]; snprintf(f, sizeof f, "%s", g_ca_uax[0] ? g_ca_uax : proj_uaxdir());
            if (redare_pick_file_filtered(f, (int)sizeof f, "Unreal sound package (*.uax)", "*.uax")) snprintf(g_ca_uax, sizeof g_ca_uax, "%s", f); }
        if (g_ca_theme) { grid_row("Name"); ImGui::InputText("##name", g_ca_name, sizeof g_ca_name, ImGuiInputTextFlags_CharsNoBlank);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Rename for a variant, e.g. VolIn2_..."); }
        grid_end();
    }
    if (g_ca_uaxerr[0]) text_colored_wrapped(COL_ERR, g_ca_uaxerr);
    else if (cued)      text_colored_wrapped(COL_WARN, "This sound map already has this cue. Edit it in the properties.");
    else if (!inproj)   text_colored_wrapped(COL_WARN, "Not the project's UAX folder: the name is added, but no cue.");

    const uint32_t id = g_ca_exported ? g_ca_exid : g_ca_free;
    if (dlg_buttons(inproj ? "Add Cue" : "Add Name", named && g_ca_have && !cued && id != 0)) {
        char msg[1700];
        if (ca_commit(msg, sizeof msg, id)) dlg_fail("%s", msg);
        else { edit_done(0, msg, bi, 0); ImGui::CloseCurrentPopup(); }
    }
    ImGui::EndPopup();
}

/* Create > Theme...: MultiTracks of three track WAVs played together, parts that play them in order, and volume
 * cues; op_import_theme makes it all. The MultiTrack and Volume Cue windows edit a copy. */
static int   g_th_bank = -1;
static char  g_th_pkg[64], g_th_name[64], g_th_file[32] = "STREAM.SS0", g_th_playlist[256];
static char  g_th_segs[64][3][1024]; static float g_th_lv[64][3], g_th_len[64]; static int g_th_nseg = 0, g_th_mt_sel = -1;
static uint32_t g_th_edit = 0, g_th_keep[64];   /* Edit Theme: the Play it fires, and each MultiTrack kept (0: new) */
static DareThemeCue g_th_cue[32]; static int g_th_ncue = 0, g_th_cue_sel = -1;
static int   g_mt_at = -1; static char g_mt_wav[3][1024]; static float g_mt_lv[3];
static int   g_tc_at = -1; static DareThemeCue g_tc; static float g_tc_db, g_tc_fade;
static char  g_mt_hdr[3][1024]; static int g_mt_hz[3], g_mt_ch[3];   /* what each track's WAV header said */
/* Create / Apply converts the audio on a worker first (op_theme_prepare) behind a progress bar; the
 * op then runs on the UI thread and finds it done */
static std::thread g_th_job; static std::atomic<int> g_th_job_on{0}; static bool g_th_busy = false; static int g_th_job_rc;
static char  g_th_job_segs[64][3][1024]; static int g_th_job_n;
static void theme_job_start(void)
{
    memcpy(g_th_job_segs, g_th_segs, sizeof g_th_job_segs); g_th_job_n = g_th_nseg;
    op_theme_cancel = 0; op_theme_progress[0] = op_theme_progress[1] = 0; g_dlg_err[0] = 0;
    g_th_job_on = 1; g_th_busy = true;
    g_th_job = std::thread([] { g_th_job_rc = op_theme_prepare((const char (*)[3][1024])g_th_job_segs, g_th_job_n); g_th_job_on = 0; });
}

/* a WAV's length from its header (the data chunk over the byte rate), and its sample rate and
 * channels when asked; 0 when unreadable */
static float wav_seconds(const char *path, int *hz = NULL, int *chans = NULL)
{
    if (hz) *hz = 0; if (chans) *chans = 0;
    FILE *f = fopen(path, "rb"); if (!f) return 0.0f;
    unsigned char h[12], c[8]; uint32_t rate = 0; float s = 0.0f;
    if (fread(h, 1, 12, f) == 12 && !memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVE", 4))
        while (fread(c, 1, 8, f) == 8) {
            const uint32_t n = c[4] | c[5] << 8 | c[6] << 16 | (uint32_t)c[7] << 24;
            if (!memcmp(c, "fmt ", 4)) { unsigned char fm[16]; if (n < 16 || fread(fm, 1, 16, f) != 16) break; rate = fm[8] | fm[9] << 8 | fm[10] << 16 | (uint32_t)fm[11] << 24;
                if (hz) *hz = (int)(fm[4] | fm[5] << 8 | fm[6] << 16 | (uint32_t)fm[7] << 24); if (chans) *chans = fm[2] | fm[3] << 8;
                fseek(f, (long)(n - 16 + (n & 1)), SEEK_CUR); }
            else if (!memcmp(c, "data", 4)) { if (rate) s = (float)n / (float)rate; break; }
            else fseek(f, (long)(n + (n & 1)), SEEK_CUR);
        }
    fclose(f); return s;
}
static void theme_open(int bank_node, const char *pkg)
{
    g_th_bank = bank_index_of_node(bank_node); g_th_nseg = 0; g_th_mt_sel = g_th_cue_sel = -1; g_th_playlist[0] = 0; g_thx_n = -1; g_th_edit = 0;
    op_theme_prepared_clear();
    snprintf(g_th_file, sizeof g_th_file, "STREAM.SS0");
    const char *bn = bank_name_ix(g_th_bank);
    if (pkg && *pkg) snprintf(g_th_pkg, sizeof g_th_pkg, "%s", pkg); else snprintf(g_th_pkg, sizeof g_th_pkg, "%s_Ambiance", bn);
    /* retail's Theme_MTT_<level digits>_<n>, at the first n whose Play_ fires nothing here: a removed
     * theme's names are used again instead of piling up in the package */
    char code[16]; int k = 0;
    for (const char *c = bn; *c && !isalpha((unsigned char)*c) && k < 15; c++) if (isdigit((unsigned char)*c)) code[k++] = *c;
    code[k] = 0;
    for (int n = 1; n < 100; n++) {
        snprintf(g_th_name, sizeof g_th_name, "Theme_MTT_%s_%d", code, n);
        char want[160]; snprintf(want, sizeof want, "%s.Play_%s", g_th_pkg, g_th_name); bool used = false;
        for (int i = 0; g_proj && i < dp_nsym(g_proj) && !used; i++) { uint32_t id = 0; const char *x = dp_sym_at(g_proj, i, &id); used = x && !strcasecmp(x, want) && id && theme_in_bank(g_th_bank, id); }
        if (!used) break;
    }
    g_th_ncue = op_theme_cue_set(g_th_cue);
    popup_request("New Theme");
}
/* the ambiance theme a Play event or Theme row stands for: the Play that fires it, or 0 */
static uint32_t theme_play_of(int n)
{
    DareNode d; if (!g_proj || proj_ct() || m_get(n, &d)) return 0;
    const int bi = bank_index_of_node(n); DmBank *B = M_bank(bi); if (!B) return 0;
    uint32_t play = 0;
    if (d.kind == DN_EVENT && d.etype == DARE_EV_PLAY) play = d.id;
    else if (d.kind == DN_NODE && d.s3kind == NK_THEME) { const uint32_t host = res_uid_of(n);
        for (int e = 0; e < B->nev && !play; e++) if (dm_rd(B->ev[e].rec, 4) == 1 && B->ev[e].a.kind == DM_REF_RES && B->ev[e].a.uid == host) play = dm_rd(B->ev[e].rec, 0); }
    char pk[64], nm[64], sf[32];
    return play && !op_theme_info(g_proj, bi, play, pk, nm, sf, NULL) ? play : 0;
}
/* Edit Theme...: the same window over a theme of the sound map. Its MultiTracks keep their audio
 * until given new WAVs; its cues are the package's <cue>_<name>Track<N> events. */
static void theme_edit_open(int n)
{
    const int bi = bank_index_of_node(n); const uint32_t play = theme_play_of(n);
    DmBank *B = M_bank(bi); uint32_t host = 0; char sf[32];
    if (!play || !B || op_theme_info(g_proj, bi, play, g_th_pkg, g_th_name, sf, &host)) return;
    g_th_edit = play; g_th_bank = bi; snprintf(g_th_file, sizeof g_th_file, "%s", sf);
    op_theme_prepared_clear();
    g_th_nseg = 0; g_th_mt_sel = g_th_cue_sel = -1; g_th_playlist[0] = 0;
    const DmRes *T = &B->rs[dm_res_index(B, host)]; int o = 0;
    for (int k = 0; k < dm_elem_count(B, T); k++) {
        const uint32_t u = dm_elem_target(B, T, k, NULL); int g = 0;
        while (g < g_th_nseg && g_th_keep[g] != u) g++;
        if (g == g_th_nseg) {
            if (g >= 64) break;
            const int ri = dm_res_index(B, u); const DmNode *x = ri >= 0 ? dm_node_of(B, &B->rs[ri]) : NULL;
            g_th_keep[g] = u; g_th_segs[g][0][0] = g_th_segs[g][1][0] = g_th_segs[g][2][0] = 0;
            for (int L = 0; L < 3; L++) g_th_lv[g][L] = x ? (float)(int32_t)dm_rd(x->bytes, (size_t)L * 24 + 0x0C) / 65536.0f : 0.0f;
            const uint32_t rt = x ? dm_rd(x->bytes, 0) : 0; g_th_len[g] = rt ? (float)dm_rd(x->bytes, 20) / (float)rt : 0.0f;
            g_th_nseg++;
        }
        o += snprintf(g_th_playlist + o, sizeof g_th_playlist - (size_t)o, "%s%d", k ? " " : "", g + 1);
    }
    g_th_ncue = 0;
    const size_t pl = strlen(g_th_pkg), nl = strlen(g_th_name);
    for (int e = 0; e < B->nev && g_th_ncue < 32; e++) {
        if (dm_rd(B->ev[e].rec, 4) != 10) continue;
        const char *full = dp_event_name_hint(g_proj, dm_rd(B->ev[e].rec, 0), B->name);
        if (!full || strncasecmp(full, g_th_pkg, pl) || full[pl] != '.') continue;
        const char *s = full + pl + 1, *u = strchr(s, '_');
        if (!u || u == s || (size_t)(u - s) >= sizeof g_th_cue[0].prefix || strncmp(u + 1, g_th_name, nl) || strncmp(u + 1 + nl, "Track", 5) || !isdigit((unsigned char)u[6 + nl]) || u[7 + nl]) continue;
        DareThemeCue &c = g_th_cue[g_th_ncue++];
        snprintf(c.prefix, sizeof c.prefix, "%.*s", (int)(u - s), s);
        c.track = u[6 + nl] - '0'; c.target16 = (int32_t)dm_rd(B->ev[e].rec, 0x0C); c.fade16 = dm_rd(B->ev[e].rec, 0x10); c.curve = dm_rd(B->ev[e].rec, 0x14);
    }
    popup_request("Edit Theme");
}
static void theme_mt_open(int at)
{
    g_mt_at = at; g_dlg_err[0] = 0;
    for (int L = 0; L < 3; L++) {
        snprintf(g_mt_wav[L], sizeof g_mt_wav[L], "%s", at >= 0 ? g_th_segs[at][L] : "");
        g_mt_lv[L] = at >= 0 ? g_th_lv[at][L] : g_th_nseg ? g_th_lv[g_th_nseg - 1][L] : L == 0 ? -6.0f : L == 1 ? -2.0f : -10.0f;
    }
    ImGui::OpenPopup("MultiTrack");
}
static void theme_mt_draw(void)
{
    if (!dlg_begin("MultiTrack", 40.0f)) return;
    const float fs = ImGui::GetFontSize();
    if (grid_begin("##mt")) {
        for (int L = 0; L < 3; L++) {
            ImGui::PushID(L);
            char lab[16]; snprintf(lab, sizeof lab, "Track %d", L); grid_row(lab);
            ImGui::SetNextItemWidth(less_button("Browse...") - fs * 6.0f - ImGui::GetStyle().ItemSpacing.x);
            ImGui::InputTextWithHint("##wav", L ? "Silence" : "A WAV", g_mt_wav[L], sizeof g_mt_wav[L]);
            ImGui::SameLine();
            if (ImGui::Button("Browse...")) { char f[1024]; snprintf(f, sizeof f, "%s", g_mt_wav[L][0] ? g_mt_wav[L] : g_mt_wav[0][0] ? g_mt_wav[0] : g_out);
                if (redare_pick_file_filtered(f, (int)sizeof f, "WAV (16-bit PCM)", "*.wav")) snprintf(g_mt_wav[L], sizeof g_mt_wav[L], "%s", f); }
            ImGui::SameLine(); ImGui::SetNextItemWidth(fs * 6.0f); ImGui::InputFloat("##lv", &g_mt_lv[L], 0, 0, "%.1f dB");
            if (strcmp(g_mt_hdr[L], g_mt_wav[L])) {
                snprintf(g_mt_hdr[L], sizeof g_mt_hdr[L], "%s", g_mt_wav[L]); g_mt_hz[L] = g_mt_ch[L] = 0;
                if (g_mt_wav[L][0]) wav_seconds(g_mt_wav[L], &g_mt_hz[L], &g_mt_ch[L]);
            }
            if (g_mt_hz[L] && (g_mt_hz[L] != 36000 || g_mt_ch[L] != 2)) {
                grid_row(""); ImGui::TextDisabled("Will be converted to 36 kHz stereo (from %g kHz %s).", g_mt_hz[L] / 1000.0, g_mt_ch[L] == 1 ? "mono" : "stereo");
            }
            ImGui::PopID();
        }
        grid_end();
    }
    const bool kept = g_mt_at >= 0 && g_th_keep[g_mt_at];
    ImGui::TextDisabled(kept ? "Track 0 left empty keeps the current audio. New audio takes all three tracks; track 1 or 2 left empty is silence."
                             : "The three tracks play together. Track 1 or 2 left empty is silence.");
    if (dlg_buttons(g_mt_at < 0 ? "Add" : "OK", (g_mt_wav[0][0] != 0 || kept) && (g_mt_at >= 0 || g_th_nseg < 64))) {
        const int g = g_mt_at < 0 ? g_th_nseg++ : g_mt_at;
        if (g_mt_at < 0) g_th_keep[g] = 0;
        for (int L = 0; L < 3; L++) { snprintf(g_th_segs[g][L], sizeof g_th_segs[g][L], "%s", g_mt_wav[L]); g_th_lv[g][L] = g_mt_lv[L]; }
        if (g_mt_wav[0][0]) g_th_len[g] = wav_seconds(g_mt_wav[0]);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}
static void theme_cue_open(int at)
{
    g_tc_at = at; g_dlg_err[0] = 0;
    if (at >= 0) g_tc = g_th_cue[at];
    else { memset(&g_tc, 0, sizeof g_tc); snprintf(g_tc.prefix, sizeof g_tc.prefix, "VolOut2"); g_tc.track = 1;
           long t = 0, f = 0, c = 0; op_cue_defaults(g_tc.prefix, g_tc.track, &t, &f, &c); g_tc.target16 = (int32_t)t; g_tc.fade16 = (uint32_t)f; g_tc.curve = (uint32_t)c; }
    g_tc_db = (float)g_tc.target16 / 65536.0f; g_tc_fade = (float)g_tc.fade16 / 65536.0f;
    ImGui::OpenPopup("Volume Cue");
}
static void theme_cue_draw(void)
{
    if (!dlg_begin("Volume Cue", 30.0f)) return;
    if (grid_begin("##tc")) {
        grid_row("Cue"); ImGui::InputTextWithHint("##pre", "Init, VolIn, VolOut, VolOut2 ...", g_tc.prefix, sizeof g_tc.prefix, ImGuiInputTextFlags_CharsNoBlank);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Init mutes a track, VolIn fades it up, VolOut fades it down. A number makes a variant.");
        grid_row("Track"); ImGui::Combo("##tr", &g_tc.track, "0\0" "1\0" "2\0");
        grid_row("Level"); ImGui::InputFloat("##db", &g_tc_db, 0, 0, "%.2f dB");
        grid_row("Fade"); ImGui::InputFloat("##fade", &g_tc_fade, 0, 0, "%.2f s");
        grid_row("Curve"); { int cv = g_tc.curve < 12 ? (int)g_tc.curve : 0; if (ImGui::Combo("##curve", &cv, g_fade_names, 12)) g_tc.curve = (uint32_t)cv; }
        grid_row("");
        if (ImGui::Button("Retail Values")) { long t = 0, f = 0, c = 0; op_cue_defaults(g_tc.prefix, g_tc.track, &t, &f, &c); g_tc_db = (float)t / 65536.0f; g_tc_fade = (float)f / 65536.0f; g_tc.curve = (uint32_t)c; }
        grid_row("Event"); ImGui::AlignTextToFramePadding(); ImGui::Text("%s_%sTrack%d", g_tc.prefix, g_th_name, g_tc.track);
        grid_end();
    }
    if (dlg_buttons(g_tc_at < 0 ? "Add" : "OK", g_tc.prefix[0] != 0 && (g_tc_at >= 0 || g_th_ncue < 32))) {
        g_tc.target16 = (int32_t)(db_q(g_tc_db) * 65536.0f); g_tc.fade16 = (uint32_t)(g_tc_fade > 0 ? g_tc_fade * 65536.0f + 0.5f : 0);
        if (g_tc_at >= 0) g_th_cue[g_tc_at] = g_tc; else g_th_cue[g_th_ncue++] = g_tc;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}
static void theme_draw(void)
{
    if (!modal_wide(g_th_edit ? "Edit Theme" : "New Theme", 46.0f)) return;
    if (!g_proj || !M_bank(g_th_bank)) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    const int bi = g_th_bank;
    const float fs = ImGui::GetFontSize();
    /* the parts are typed as 1-based MultiTrack numbers */
    int pl[256]; int np = 0; bool plok = true; float total = 0.0f;
    { const char *q = g_th_playlist; while (*q && np < 256) { while (*q == ' ' || *q == ',') q++; if (!*q) break; char *e; long v = strtol(q, &e, 10); if (e == q) { plok = false; break; } if (v < 1 || v > g_th_nseg) plok = false; else total += g_th_len[v - 1]; pl[np++] = (int)v - 1; q = e; } }
    if (!np) for (int g = 0; g < g_th_nseg; g++) total += g_th_len[g];

    ImGui::BeginDisabled(g_th_busy);
    if (grid_begin("##th")) {
        grid_row("Sound Map"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(bank_name_ix(bi));
        const ImGuiInputTextFlags ro = ImGuiInputTextFlags_CharsNoBlank | (g_th_edit ? ImGuiInputTextFlags_ReadOnly : 0);
        grid_row("Package"); ImGui::InputText("##pkg", g_th_pkg, sizeof g_th_pkg, ro);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The .uax the theme's events are named in. Made when it does not exist.");
        grid_row("Name"); ImGui::InputText("##name", g_th_name, sizeof g_th_name, ro);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Play_%s starts the theme; Stop_%s ends it over 1.5 s.", g_th_name, g_th_name);
        grid_row("Stream File"); ImGui::BeginDisabled(); ImGui::InputText("##file", g_th_file, sizeof g_th_file, ro); ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("The theme's audio, written beside the container.");
        grid_end();
    }

    ImGui::SeparatorText("MultiTracks");
    if (ImGui::BeginTable("##mts", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2(0.0f, ImGui::GetTextLineHeightWithSpacing() * 6.0f))) {
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, fs * 2.0f);
        ImGui::TableSetupColumn("Track 0", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Track 1", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Track 2", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Length", ImGuiTableColumnFlags_WidthFixed, fs * 4.5f);
        ImGui::TableSetupScrollFreeze(0, 1); ImGui::TableHeadersRow();
        for (int g = 0; g < g_th_nseg; g++) {
            ImGui::PushID(g); ImGui::TableNextRow(); ImGui::TableNextColumn();
            char n[8]; snprintf(n, sizeof n, "%d", g + 1);
            if (ImGui::Selectable(n, g_th_mt_sel == g, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) { g_th_mt_sel = g; if (ImGui::IsMouseDoubleClicked(0)) theme_mt_open(g); }
            for (int L = 0; L < 3; L++) { ImGui::TableNextColumn(); ImGui::Text("%s  %.1f dB", g_th_segs[g][L][0] ? vi_base(g_th_segs[g][L]) : g_th_keep[g] && !g_th_segs[g][0][0] ? "current audio" : "silence", g_th_lv[g][L]); }
            ImGui::TableNextColumn(); ImGui::Text("%.1f s", g_th_len[g]);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::BeginDisabled(g_th_nseg >= 64); if (ImGui::Button("Add...##mt")) theme_mt_open(-1); ImGui::EndDisabled();
    ImGui::SameLine(); ImGui::BeginDisabled(g_th_mt_sel < 0 || g_th_mt_sel >= g_th_nseg);
    if (ImGui::Button("Edit...##mt")) theme_mt_open(g_th_mt_sel);
    ImGui::SameLine();
    if (ImGui::Button("Remove##mt")) {
        for (int g = g_th_mt_sel; g + 1 < g_th_nseg; g++) { memcpy(g_th_segs[g], g_th_segs[g + 1], sizeof g_th_segs[g]); memcpy(g_th_lv[g], g_th_lv[g + 1], sizeof g_th_lv[g]); g_th_len[g] = g_th_len[g + 1]; g_th_keep[g] = g_th_keep[g + 1]; }
        g_th_nseg--; g_th_mt_sel = -1;
    }
    ImGui::EndDisabled();

    ImGui::SeparatorText("Parts");
    ImGui::SetNextItemWidth(less_button("In Order") + less_button("Shuffle"));
    ImGui::InputTextWithHint("##pl", "MultiTrack numbers in play order; empty plays each once", g_th_playlist, sizeof g_th_playlist);
    ImGui::SameLine();
    if (ImGui::Button("In Order")) { int o = 0; g_th_playlist[0] = 0; for (int g = 0; g < g_th_nseg; g++) o += snprintf(g_th_playlist + o, sizeof g_th_playlist - (size_t)o, "%s%d", g ? " " : "", g + 1); }
    ImGui::SameLine();
    if (ImGui::Button("Shuffle") && g_th_nseg) {
        /* retail plays each MultiTrack once, then again in another order */
        static bool seeded = false; if (!seeded) { srand((unsigned)time(NULL)); seeded = true; }
        int o = (int)strlen(g_th_playlist), perm[64];
        if (!o) for (int g = 0; g < g_th_nseg; g++) o += snprintf(g_th_playlist + o, sizeof g_th_playlist - (size_t)o, "%s%d", g ? " " : "", g + 1);
        for (int g = 0; g < g_th_nseg; g++) perm[g] = g + 1;
        for (int g = g_th_nseg - 1; g > 0; g--) { int r = rand() % (g + 1), t = perm[g]; perm[g] = perm[r]; perm[r] = t; }
        for (int g = 0; g < g_th_nseg && o < (int)sizeof g_th_playlist - 4; g++) o += snprintf(g_th_playlist + o, sizeof g_th_playlist - (size_t)o, " %d", perm[g]);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Adds one more pass over the MultiTracks in a random order.");
    ImGui::TextDisabled("%d part%s, %.1f s", np ? np : g_th_nseg, (np ? np : g_th_nseg) == 1 ? "" : "s", total);

    ImGui::SeparatorText("Volume Cues");
    if (ImGui::BeginTable("##cues", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2(0.0f, ImGui::GetTextLineHeightWithSpacing() * 8.0f))) {
        ImGui::TableSetupColumn("Event", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Track", ImGuiTableColumnFlags_WidthFixed, fs * 3.0f);
        ImGui::TableSetupColumn("Level", ImGuiTableColumnFlags_WidthFixed, fs * 5.0f);
        ImGui::TableSetupColumn("Fade", ImGuiTableColumnFlags_WidthFixed, fs * 4.0f);
        ImGui::TableSetupColumn("Curve", ImGuiTableColumnFlags_WidthFixed, fs * 7.0f);
        ImGui::TableSetupScrollFreeze(0, 1); ImGui::TableHeadersRow();
        for (int k = 0; k < g_th_ncue; k++) {
            const DareThemeCue &c = g_th_cue[k];
            ImGui::PushID(k); ImGui::TableNextRow(); ImGui::TableNextColumn();
            char ev[160]; snprintf(ev, sizeof ev, "%s_%sTrack%d", c.prefix, g_th_name, c.track);
            if (ImGui::Selectable(ev, g_th_cue_sel == k, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) { g_th_cue_sel = k; if (ImGui::IsMouseDoubleClicked(0)) theme_cue_open(k); }
            ImGui::TableNextColumn(); ImGui::Text("%d", c.track);
            ImGui::TableNextColumn(); ImGui::Text("%.2f dB", (float)c.target16 / 65536.0f);
            ImGui::TableNextColumn(); ImGui::Text("%.2f s", (float)c.fade16 / 65536.0f);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(c.curve < 12 ? g_fade_names[c.curve] : "?");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::BeginDisabled(g_th_ncue >= 32); if (ImGui::Button("Add...##cue")) theme_cue_open(-1); ImGui::EndDisabled();
    ImGui::SameLine(); ImGui::BeginDisabled(g_th_cue_sel < 0 || g_th_cue_sel >= g_th_ncue);
    if (ImGui::Button("Edit...##cue")) theme_cue_open(g_th_cue_sel);
    ImGui::SameLine();
    if (ImGui::Button("Remove##cue")) { for (int k = g_th_cue_sel; k + 1 < g_th_ncue; k++) g_th_cue[k] = g_th_cue[k + 1]; g_th_ncue--; g_th_cue_sel = -1; }
    ImGui::EndDisabled();
    /* at the far right, away from Remove: it replaces the whole list */
    { const char *lab = "Reset to Default Cues";
      ImGui::SameLine(); ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImMax(0.0f, ImGui::GetContentRegionAvail().x - (ImGui::CalcTextSize(lab).x + ImGui::GetStyle().FramePadding.x * 2.0f)));
      if (ImGui::Button(lab)) { g_th_ncue = op_theme_cue_set(g_th_cue); g_th_cue_sel = -1; }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Replaces the list with Init, VolIn and VolOut on each track, at retail's values."); }

    if (!g_th_edit && !g_th_busy) { char names[16][64]; uint32_t ids[16]; int nsg[16]; int nt = op_themes(g_proj, bi, names, ids, nsg, 16);
      if (nt > 0) ImGui::SeparatorText("Made in This Project");
      for (int i = 0; i < nt; i++) {
          ImGui::PushID(i);
          ImGui::AlignTextToFramePadding(); ImGui::Text("%s  (%d MultiTrack%s)", names[i], nsg[i], nsg[i] == 1 ? "" : "s"); ImGui::SameLine();
          if (ImGui::SmallButton("Remove")) { char nm[64]; snprintf(nm, sizeof nm, "%s", names[i]); int rc = op_remove_theme(g_proj, bi, nm); if (rc) dlg_fail("%s", op_error()); else edit_done(0, "Theme removed.", bi, 0); ImGui::PopID(); break; }
          ImGui::PopID();
      } }

    ImGui::EndDisabled();

    if (!plok) text_colored_wrapped(COL_ERR, "The parts name a MultiTrack that does not exist.");
    bool go = false;
    if (g_th_busy) {
        if (!g_th_job_on) {
            if (g_th_job.joinable()) g_th_job.join();
            g_th_busy = false;
            if (op_theme_cancel) { op_theme_prepared_clear(); dlg_fail("Cancelled."); }
            else if (g_th_job_rc) dlg_fail("%s", op_error());
            else go = true;
        } else {
            const float f = (float)((op_theme_progress[0] + op_theme_progress[1] / 1000.0) / (3.0 * (g_th_job_n > 0 ? g_th_job_n : 1)));
            ImGui::Separator();
            ImGui::ProgressBar(f < 1.0f ? f : 1.0f, ImVec2(less_button("Cancel"), 0.0f), op_theme_cancel ? "Cancelling..." : "Converting audio...");
            ImGui::SameLine(); ImGui::BeginDisabled(op_theme_cancel != 0); if (ImGui::Button("Cancel")) op_theme_cancel = 1; ImGui::EndDisabled();
        }
    } else if (dlg_buttons(g_th_edit ? "Apply" : "Create Theme", g_th_nseg && g_th_pkg[0] && g_th_name[0] && g_th_file[0] && plok)) theme_job_start();
    if (go) {
        static int32_t lv[64][3];
        for (int g = 0; g < g_th_nseg; g++) for (int L = 0; L < 3; L++) lv[g][L] = (int32_t)(db_q(g_th_lv[g][L]) * 65536.0f);
        if (g_th_edit) {
            int rc = op_edit_theme(g_proj, bi, g_th_edit, (const char (*)[3][1024])g_th_segs, g_th_keep, (const int32_t (*)[3])lv, g_th_nseg, np ? pl : NULL, np, g_th_cue, g_th_ncue);
            if (rc) dlg_fail("%s", op_error());
            else { op_theme_prepared_clear(); char msg[200]; snprintf(msg, sizeof msg, "Theme %s.Play_%s updated.", g_th_pkg, g_th_name); edit_done(0, msg, bi, 0); ImGui::CloseCurrentPopup(); }
        } else {
            uint32_t play = 0;
            int rc = op_import_theme(g_proj, bi, g_th_pkg, g_th_name, g_th_file, (const char (*)[3][1024])g_th_segs, (const int32_t (*)[3])lv, g_th_nseg,
                                     np ? pl : NULL, np, 1, 0, g_th_cue, g_th_ncue, &play);
            if (rc) dlg_fail("%s", op_error());
            else {
                g_thx_n = -1; op_theme_prepared_clear();
                char msg[220]; snprintf(msg, sizeof msg, "Theme %s.Play_%s created: %d MultiTrack%s, %d volume cue%s.", g_th_pkg, g_th_name, g_th_nseg, g_th_nseg == 1 ? "" : "s", g_th_ncue, g_th_ncue == 1 ? "" : "s");
                edit_done(0, msg, bi, 0);
                ImGui::CloseCurrentPopup();
            }
        }
    }
    theme_mt_draw();
    theme_cue_draw();
    ImGui::EndPopup();
}

/* "Surfaces...": the engine reaches footsteps and bullet impacts only through three exports keyed by the bank's
 * level code, so all of it is addressed by that code and the ESurfaceType case, never by record name */
static const char *SURFACE_NAME[26]={
    "Generic","Carpet","RoofCanevas","SnowPowder","Grass","ConcreteHard","ConcreteDirt","WoodHard",
    "WoodBoomy","RoofTile","Conveyor","Scaffolding","WaterPuddle","Snow","MetalHard","DeepWater",
    "MetalReverb","MetalSheet","MediumWater","BreakingGlass","Gravel","Sand","FenceMetal","Bush",
    "FenceVine","None" };
/* the surfaces no shipped level has a recording for: free cases, and the only ones worth recording for */
static bool surface_silent(int c){
    return c==0||c==3||c==10||c==13||c==15||c==22||c==23||c==24||c==25;
}
static const int  SF_TIER[7]   = { 0, 1, 2, 4, 6, 7, 8 };
static const char *SF_TIERN[7] = { "Pivot", "Crouch Walk", "Walk", "Run", "Land", "Quiet Land", "Body Fall" };
static const char *SF_FAMN[3]  = { "Footsteps (Fisher)", "Footsteps (NPC)", "Bullet Impacts" };
static const char *sf_name(int c) { return c >= 0 && c < 26 ? SURFACE_NAME[c] : "?"; }

static int   g_sf_bank = -1;
static int   g_sf_fam = 0, g_sf_tier = 2;
static char  g_sf_donor[1024], g_sf_dbank[64] = "4_1_1ChineseEmbassy";   /* the widest retail set */
static DmModel *g_sf_dm;                     /* the donor container, read when it is picked */
static int   g_sf_pick = 13;                 /* the surface a new case would take */
static int   g_sf_from = 18;                 /* the case an alias borrows from */
static char  g_sf_wav[16][1024]; static int g_sf_nwav;
static char  g_sf_note[420];
enum { SF_CAP = 64 };
static int   g_sf_cases[SF_CAP], g_sf_nrec[SF_CAP], g_sf_n;
static int   g_sf_have[3];                   /* which families the bank holds */

static void surfaces_refresh(void)
{
    g_sf_n = 0;
    for (int f = 0; f < 3; f++) g_sf_have[f] = 0;
    if (!g_proj || !M_bank(g_sf_bank)) return;
    for (int f = 0; f < 3; f++) {
        int c[SF_CAP], r[SF_CAP];
        int n = op_surfaces(g_proj, g_sf_bank, f, f == 2 ? 0 : 2, c, r, SF_CAP);
        g_sf_have[f] = (n > 0);
    }
    g_sf_n = op_surfaces(g_proj, g_sf_bank, g_sf_fam, g_sf_fam == 2 ? 0 : g_sf_tier, g_sf_cases, g_sf_nrec, SF_CAP);
    if (g_sf_n < 0) g_sf_n = 0;
}
/* the donor's banks for the list; the bank picked stays when the new donor has one of that name */
static bool sf_donor_load(void)
{
    g_sf_dm = (g_sf_donor[0] && !is_dir(g_sf_donor)) ? op_donor(g_sf_donor) : NULL;
    if (g_sf_dm && dm_bank_named(g_sf_dm, g_sf_dbank) < 0 && g_sf_dm->nb) snprintf(g_sf_dbank, sizeof g_sf_dbank, "%s", g_sf_dm->b[0].name);
    return g_sf_dm != NULL;
}
static void surfaces_begin(int bank_node)
{
    int B = bank_node_of(bank_node);
    DareNode d; if (!g_proj || B < 0 || m_get(B, &d) || d.kind != DN_BANK) return;
    g_sf_bank = bank_index_of_node(B); g_sf_nwav = 0; g_sf_note[0] = 0;
    sf_donor_load();
    surfaces_refresh();
    popup_request("Surfaces");
}
static void surfaces_draw(void)
{
    if (!modal_wide("Surfaces", 40.0f)) return;
    if (!g_proj || !M_bank(g_sf_bank)) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    const int bi = g_sf_bank;
    char code[8] = ""; dare_level_code(bank_name_ix(bi), code, sizeof code);
    int op = 0, opcase = 0;

    if (grid_begin("##sf")) {
        grid_row("Sound Map"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(bank_name_ix(bi));
        grid_row("Level Code"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(code[0] ? code : "None");
        for (int f = 0; f < 3; f++) {
            grid_row(SF_FAMN[f]); ImGui::AlignTextToFramePadding();
            if (g_sf_have[f]) ImGui::TextUnformatted("In this sound map"); else ImGui::TextDisabled("Not in this sound map");
        }
        grid_row("Container");
        ImGui::SetNextItemWidth(less_button("Browse..."));
        if (ImGui::InputText("##donor", g_sf_donor, sizeof g_sf_donor, ImGuiInputTextFlags_EnterReturnsTrue) && !sf_donor_load()) dlg_fail("%s", op_error());
        ImGui::SameLine();
        if (ImGui::Button("Browse...")) { char f[1024]; snprintf(f, sizeof f, "%s", g_sf_donor[0] ? g_sf_donor : g_out);
            if (redare_pick_file_filtered(f, (int)sizeof f, "Container (MAPS.SM0 / MAPS.LM0)", "*.SM0;*.LM0")) {
                snprintf(g_sf_donor, sizeof g_sf_donor, "%s", f);
                if (!sf_donor_load()) dlg_fail("%s", op_error()); } }
        grid_row("Source Map");
        ImGui::BeginDisabled(!g_sf_dm);
        if (ImGui::BeginCombo("##dbank", g_sf_dm ? g_sf_dbank : "Choose a container", ImGuiComboFlags_HeightLarge)) {
            for (int i = 0; g_sf_dm && i < g_sf_dm->nb; i++)
                if (ImGui::Selectable(g_sf_dm->b[i].name, !strcasecmp(g_sf_dm->b[i].name, g_sf_dbank))) snprintf(g_sf_dbank, sizeof g_sf_dbank, "%s", g_sf_dm->b[i].name);
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        grid_row("");
        ImGui::BeginDisabled(!g_sf_dm || dm_bank_named(g_sf_dm, g_sf_dbank) < 0);
        if (ImGui::Button("Copy Surface Set")) op = 4;
        ImGui::EndDisabled();
        grid_row("Family"); if (ImGui::Combo("##fam", &g_sf_fam, SF_FAMN, 3)) surfaces_refresh();
        if (g_sf_fam < 2) {
            grid_row("Movement");
            int ti = 0; for (int i = 0; i < 7; i++) if (SF_TIER[i] == g_sf_tier) ti = i;
            if (ImGui::Combo("##tier", &ti, SF_TIERN, 7)) { g_sf_tier = SF_TIER[ti]; surfaces_refresh(); }
        }
        grid_end();
    }

    if (g_sf_n > 0 && ImGui::BeginTable("sfc", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter)) {
        ImGui::TableSetupColumn("Surface", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Recordings", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("##rm", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableHeadersRow();
        for (int i = 0; i < g_sf_n; i++) {
            ImGui::TableNextRow(); ImGui::PushID(i);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(sf_name(g_sf_cases[i]));
            ImGui::TableNextColumn(); ImGui::Text("%d", g_sf_nrec[i]);
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(g_sf_n < 2);
            if (ImGui::SmallButton("Remove")) { op = 1; opcase = g_sf_cases[i]; }
            ImGui::EndDisabled();
            if (g_sf_n < 2 && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("A movement keeps at least one surface.");
            ImGui::PopID();
        }
        ImGui::EndTable();
    } else if (!g_sf_n) ImGui::TextDisabled("This family is not in the sound map.");

    if (g_sf_n > 0 && grid_begin("##sfadd")) {
        grid_row("Surface");
        { char cur[64]; snprintf(cur, sizeof cur, "%s%s", sf_name(g_sf_pick), surface_silent(g_sf_pick) ? "  (no retail audio)" : "");
          if (ImGui::BeginCombo("##pick", cur, ImGuiComboFlags_HeightLarge)) {
              for (int c = 0; c < 26; c++) {
                  char row[80]; snprintf(row, sizeof row, "%s%s##%d", SURFACE_NAME[c], surface_silent(c) ? "  (no retail audio)" : "", c);
                  bool taken = false; for (int i = 0; i < g_sf_n; i++) if (g_sf_cases[i] == c) taken = true;
                  ImGui::BeginDisabled(taken);
                  if (ImGui::Selectable(row, g_sf_pick == c)) g_sf_pick = c;
                  ImGui::EndDisabled();
              }
              ImGui::EndCombo(); } }
        grid_row("Borrow From");
        ImGui::SetNextItemWidth(less_button("Borrow"));
        { char cur[64]; snprintf(cur, sizeof cur, "%s", sf_name(g_sf_from));
          if (ImGui::BeginCombo("##from", cur, ImGuiComboFlags_HeightLarge)) {
              for (int i = 0; i < g_sf_n; i++) { char row[64]; snprintf(row, sizeof row, "%s  (%d)##%d", sf_name(g_sf_cases[i]), g_sf_nrec[i], i);
                  if (ImGui::Selectable(row, g_sf_from == g_sf_cases[i])) g_sf_from = g_sf_cases[i]; }
              ImGui::EndCombo(); } }
        ImGui::SameLine();
        if (ImGui::Button("Borrow")) { op = 2; opcase = g_sf_pick; }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Use another surface's recordings for this one.");
        grid_row("Recordings");
        ImGui::BeginDisabled(g_sf_nwav >= 16);
        if (ImGui::Button("Add WAVs...")) {
            char seed[1024]; snprintf(seed, sizeof seed, "%s", g_sf_nwav ? g_sf_wav[g_sf_nwav - 1] : g_out);
            g_sf_nwav += redare_pick_files_filtered(seed, g_sf_wav[g_sf_nwav], 1024, 16 - g_sf_nwav, "Surface recordings (16-bit mono PCM WAV)", "*.wav");
        }
        ImGui::EndDisabled();
        ImGui::SameLine(); ImGui::BeginDisabled(!g_sf_nwav);
        if (ImGui::Button("Clear")) g_sf_nwav = 0;
        ImGui::SameLine(); if (ImGui::Button("Use Recordings")) { op = 3; opcase = g_sf_pick; }
        ImGui::EndDisabled();
        for (int i = 0; i < g_sf_nwav; i++) { grid_row(""); ImGui::TextUnformatted(vi_base(g_sf_wav[i])); }
        grid_end();
    }

    if (op) {
        int rc = 0;
        if (op == 4) {
            DareSurfaceSet2 ss; memset(&ss, 0, sizeof ss);
            rc = op_surface_set(g_proj, bi, g_sf_dm, dm_bank_named(g_sf_dm, g_sf_dbank), &ss);
            snprintf(g_sf_note, sizeof g_sf_note, "%d surface famil%s copied from %s.", ss.nfam, ss.nfam == 1 ? "y" : "ies", g_sf_dbank);
        } else if (op == 1) { int g = 0;
            rc = op_surface_remove(g_proj, bi, g_sf_fam, g_sf_fam == 2 ? 0 : g_sf_tier, opcase, &g);
            snprintf(g_sf_note, sizeof g_sf_note, "%s removed with %d resource%s.", sf_name(opcase), g, g == 1 ? "" : "s");
        } else if (op == 2) {
            rc = op_surface_alias(g_proj, bi, g_sf_fam, g_sf_fam == 2 ? 0 : g_sf_tier, opcase, g_sf_from);
            snprintf(g_sf_note, sizeof g_sf_note, "%s now uses %s's recordings.", sf_name(opcase), sf_name(g_sf_from));
        } else {
            const char *w[16]; for (int i = 0; i < g_sf_nwav; i++) w[i] = g_sf_wav[i];
            int32_t vol16 = 0;
            rc = op_surface_sounds(g_proj, bi, g_sf_fam, g_sf_fam == 2 ? 0 : g_sf_tier, opcase, w, g_sf_nwav, &vol16);
            snprintf(g_sf_note, sizeof g_sf_note, "%s uses %d recording%s at %.1f dB.", sf_name(opcase), g_sf_nwav, g_sf_nwav == 1 ? "" : "s", (double)vol16 / 65536.0);
            if (!rc) g_sf_nwav = 0;
        }
        if (rc) dlg_fail("%s", op_error());
        else { g_dlg_err[0] = 0; edit_done(0, g_sf_note, bi, 0); }
        surfaces_refresh();
    }

    if (dlg_buttons("Close", true, NULL)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

/* import from a source container: pick the file (read once by op_donor, kept as g_donor), then a
 * bank of it and the events to carry over -- by package, only what the target lacks by default */
static int  g_dn_bank = 0; static bool g_dn_only_missing = true; static char g_dn_filter[64];
/* The basket. Picks are held by (donor bank, id), which survives switching banks; the commit imports
 * every bank's picks in one step, so one Undo takes it all back. */
typedef struct { int bank; uint32_t id; uint32_t count; char label[176]; } DnPick;
static ImVector<DnPick> g_dn_pick;
static int dn_pick_find(int bank, uint32_t id)
{
    for (int i = 0; i < g_dn_pick.Size; i++) if (g_dn_pick[i].bank == bank && g_dn_pick[i].id == id) return i;
    return -1;
}
/* one id is one event across donor banks (shared packages appear in many): bringing it twice is a duplicate id (V6) */
static int dn_pick_find_id(uint32_t id)
{
    for (int i = 0; i < g_dn_pick.Size; i++) if (g_dn_pick[i].id == id) return i;
    return -1;
}
static int dn_pick_count(int bank)
{
    int n = 0; for (int i = 0; i < g_dn_pick.Size; i++) if (g_dn_pick[i].bank == bank) n++;
    return n;
}
static void dn_pick_clear(void) { g_dn_pick.clear(); }
/* returns 0 added, 1 removed, -1 refused (already in the basket from another bank) */
static int dn_pick_toggle(int bank, uint32_t id, uint32_t count, const char *label)
{
    int at = dn_pick_find(bank, id);
    if (at >= 0) { g_dn_pick.erase(g_dn_pick.Data + at); return 1; }
    if (dn_pick_find_id(id) >= 0) return -1;
    DnPick p; p.bank = bank; p.id = id; p.count = count;
    snprintf(p.label, sizeof p.label, "%s", label ? label : "");
    g_dn_pick.push_back(p);
    return 0;
}
static uint32_t g_dn_bind;                 /* "bind to": this map's own export id for a single picked Play */
static const char* dn_bank_name(int db) { return g_donor && db >= 0 && db < g_donor->nb ? g_donor->b[db].name : ""; }
/* a donor event's "Package.Event": the donor shares the game's UAX, and its bank name settles ids
 * two maps both use */
static const char* dn_event_name(int db, uint32_t id)
{
    const char *n = g_proj ? dp_event_name_hint(g_proj, id, dn_bank_name(db)) : NULL;
    return n && *n ? n : "?";
}
static const char* dn_name_cur(uint32_t id) { return dn_event_name(g_dn_bank, id); }
static void donor_begin_mode(int bank_node, int mode)
{
    g_donor_target = bank_node; g_donor_mode = mode;
    char f[1024]; snprintf(f, sizeof f, "%s", g_donor_path[0] ? g_donor_path : g_out);
    if (!redare_pick_file(f, (int)sizeof f)) return;
    g_dn_bank = 0; g_dn_filter[0] = 0; dn_pick_clear(); g_dn_bind = 0;
    donor_load(f);
}
static void donor_begin(int bank_node) { donor_begin_mode(bank_node, 0); }
/* the donor is in memory: open what the mode asked for */
static void donor_ready(void)
{
    if (!g_donor) return;
    if (g_donor_mode == 1)      popup_request("Replace Samples by Name");
    else if (g_donor_mode == 2) { g_pk_bank = -1; popup_request("Replace Package from Container"); }
    else if (g_donor_mode == 3) { g_au_bank = -1; popup_request("Compare with Sound Map"); }
    else if (g_donor_mode == 4) { g_ra_bank = -1; popup_request("Events Also in Another Sound Map"); }
    else if (g_donor_mode == 5) { g_dop_bank = -1; g_dop_sel = -1; popup_request("From Container###dop"); }
    else popup_request("Import Events");
}
/* Replace Samples by Name: every inline Sample of the bank takes the donor's Sample of the same file
 * name; the counts go to the log */
static int inline_apply(void)
{
    DareInlineReplace2 r; memset(&r, 0, sizeof r); int bi = bank_index_of_node(g_donor_target);
    int rc = op_replace_inline(g_proj, bi, g_donor, &r);
    if (!rc) dare_log(DARE_LOG_INFO, "Replace Samples by Name: %d of %d matched, %d took the source map's level, %d its loop point, %d unmatched, %d skipped by codec.\n",
                      r.matched, r.inline_total, r.relevelled, r.loop_differs, r.unmatched, r.skipped_codec);
    char msg[200]; snprintf(msg, sizeof msg, "%d of %d Samples replaced (%d not matched).", r.matched, r.inline_total, r.unmatched);
    edit_done(rc, msg, bi, 0);
    return rc;
}
static void inline_draw(void)
{
    if (!dlg_begin("Replace Samples by Name", 32.0f)) return;
    DareNode tb; if (!g_donor || !g_proj || g_donor_target < 0 || m_get(g_donor_target, &tb)) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    if (grid_begin("##inl")) {
        grid_row("Sound Map"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(tb.name);
        grid_row("Container"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(g_donor_path);
        grid_end();
    }
    if (dlg_buttons("Replace", true)) { if (inline_apply()) dlg_fail("%s", op_error()); else ImGui::CloseCurrentPopup(); }
    ImGui::EndPopup();
}
static bool g_dn_cues = true;               /* theme import: also mint the map's Init/VolIn/VolOut cues */
/* Plays, and Stop / StopGo: a Stop alone binds to the local Play, which is how a bank that never had one gets it */
static bool dn_offered(const DmEvent *e, uint32_t *cnt) { *cnt = dm_rd(e->rec, 4); return *cnt == 1 || *cnt == 2 || *cnt == 4; }
static const char *dn_kind_tag(uint32_t cnt) { return cnt == 2 ? "  (Stop)" : cnt == 4 ? "  (StopGo)" : ""; }
static void donor_draw(void)
{
    if (!modal_wide("Import Events", 60.0f)) return;
    DareNode tb; if (!g_donor || !g_proj || g_donor_target < 0 || m_get(g_donor_target, &tb)) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    int nb = g_donor->nb; if (g_dn_bank >= nb) g_dn_bank = 0;
    const int tbi = bank_index_of_node(g_donor_target);
    const DmBank *DB = &g_donor->b[g_dn_bank];
    if (grid_begin("##dn")) {
        grid_row("Into"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(tb.name);
        grid_row("Container"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(g_donor_path);
        grid_row("Source Map");
        {   char cur[128]; int pc = dn_pick_count(g_dn_bank);
            snprintf(cur, sizeof cur, pc ? "%s  (%d picked)" : "%s", dn_bank_name(g_dn_bank), pc);
            if (ImGui::BeginCombo("##dbank", cur, ImGuiComboFlags_HeightLarge)) {
                for (int i = 0; i < nb; i++) {
                    char row[128]; int c = dn_pick_count(i);
                    snprintf(row, sizeof row, c ? "%s  (%d picked)##%d" : "%s##%d", dn_bank_name(i), c, i);
                    if (ImGui::Selectable(row, i == g_dn_bank)) g_dn_bank = i;   /* the picks survive the move */
                }
                ImGui::EndCombo();
            } }
        grid_row("Show"); ImGui::Checkbox("Only events this sound map lacks", &g_dn_only_missing);
        grid_row("Filter"); ImGui::InputTextWithHint("##df", "Search events", g_dn_filter, sizeof g_dn_filter);
        grid_end();
    }

    const float lh = ImGui::GetTextLineHeightWithSpacing() * 16.0f;
    const float dn_lw = ImGui::GetContentRegionAvail().x * 0.6f;   /* the event list 60%, the picks the rest */
    ImGui::BeginGroup();
    ImGui::TextUnformatted("Events");
    if (list_begin("##dl", lh, true, dn_lw)) {
        static ImVector<int> ord; events_in_order(DB, dn_name_cur, ord);
        for (int oi = 0; oi < ord.Size; oi++) { const int i = ord[oi];
            uint32_t cnt; if (!dn_offered(&DB->ev[i], &cnt)) continue;
            uint32_t idv = dm_rd(DB->ev[i].rec, 0);
            const char *label = dn_event_name(g_dn_bank, idv);
            char row[220]; snprintf(row, sizeof row, "%s%s", label, dn_kind_tag(cnt));
            if (g_dn_filter[0] && !has_text(row, g_dn_filter)) continue;
            bool have = bank_has_event_id(tbi, idv);
            if (have && g_dn_only_missing) continue;
            if (have) snprintf(row + strlen(row), sizeof row - strlen(row), "  (in this sound map)");
            bool sel = dn_pick_find(g_dn_bank, idv) >= 0;
            int elsewhere = (!sel && dn_pick_find_id(idv) >= 0) ? dn_pick_find_id(idv) : -1;
            if (elsewhere >= 0)
                snprintf(row + strlen(row), sizeof row - strlen(row), "  (picked from %s)", dn_bank_name(g_dn_pick[elsewhere].bank));
            ImGui::PushID(i);
            ImGui::BeginDisabled(elsewhere >= 0);
            if (ImGui::Selectable(row, &sel)) dn_pick_toggle(g_dn_bank, idv, cnt, label);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip(elsewhere >= 0 ? "Already picked from another sound map. Remove it there to use this one." : "0x%08x", idv);
            ImGui::PopID();
        }
        ImGui::EndChild();
    }
    ImGui::EndGroup();

    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::Text("To Import (%d)", g_dn_pick.Size);
    if (list_begin("##dnbasket", lh, true)) {
        int drop_bank = -1; uint32_t drop_id = 0;
        for (int b = 0; b < nb; b++) {
            if (!dn_pick_count(b)) continue;
            ImGui::PushID(b);
            const bool here = (b == g_dn_bank);
            if (ImGui::Selectable(dn_bank_name(b), here)) g_dn_bank = b;
            for (int i = 0; i < g_dn_pick.Size; i++) {
                if (g_dn_pick[i].bank != b) continue;
                ImGui::PushID(i);
                if (ImGui::SmallButton("x")) { drop_bank = b; drop_id = g_dn_pick[i].id; }
                ImGui::SameLine();
                ImGui::Text("%s%s", g_dn_pick[i].label, dn_kind_tag(g_dn_pick[i].count));
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("0x%08x", g_dn_pick[i].id);
                ImGui::PopID();
            }
            ImGui::PopID();
        }
        if (drop_bank >= 0) dn_pick_toggle(drop_bank, drop_id, 0, NULL);
        ImGui::EndChild();
    }
    ImGui::EndGroup();

    if (ImGui::Button("Add All Shown")) {
        static ImVector<int> ord; events_in_order(DB, dn_name_cur, ord);
        for (int oi = 0; oi < ord.Size; oi++) { const int i = ord[oi];
            uint32_t c; if (!dn_offered(&DB->ev[i], &c)) continue;
            uint32_t idv = dm_rd(DB->ev[i].rec, 0);
            const char *label = dn_event_name(g_dn_bank, idv);
            char row[220]; snprintf(row, sizeof row, "%s%s", label, dn_kind_tag(c));
            if (g_dn_filter[0] && !has_text(row, g_dn_filter)) continue;
            if (g_dn_only_missing && bank_has_event_id(tbi, idv)) continue;
            if (dn_pick_find_id(idv) < 0) dn_pick_toggle(g_dn_bank, idv, c, label);   /* skips ids another bank already contributes */
        }
    }
    ImGui::SameLine(); if (ImGui::Button("Remove This Map's")) {
        for (int i = g_dn_pick.Size - 1; i >= 0; i--) if (g_dn_pick[i].bank == g_dn_bank) g_dn_pick.erase(g_dn_pick.Data + i);
    }
    ImGui::SameLine(); ImGui::BeginDisabled(!g_dn_pick.Size); if (ImGui::Button("Clear")) g_dn_pick.clear(); ImGui::EndDisabled();

    /* a theme from another map plays under this map's own Play_Theme name */
    static int th_sel = 0; static int th_loaded = -1;
    const bool theme = g_dn_pick.Size == 1 && strstr(g_dn_pick[0].label, ".Play_Theme");
    if (!theme) { th_loaded = -1; g_dn_bind = 0; }
    else if (grid_begin("##dnth")) {
        if (g_thx_n < 0 || th_loaded < 0) { theme_exports_load(); th_loaded = 1; th_sel = 0; g_dn_bind = 0; }
        grid_row("Bind To Theme");
        char cur[160];
        if (th_sel == 0) snprintf(cur, sizeof cur, "Keep Original Id");
        else snprintf(cur, sizeof cur, "%s%s", g_thx_names[th_sel - 1], theme_in_bank(tbi, g_thx_ids[th_sel - 1]) ? "  (in this sound map)" : "");
        if (ImGui::BeginCombo("##bind", cur, ImGuiComboFlags_HeightLarge)) {
            if (ImGui::Selectable("Keep Original Id", th_sel == 0)) { th_sel = 0; g_dn_bind = 0; }
            for (int i = 0; i < g_thx_n; i++) { char row[160]; snprintf(row, sizeof row, "%s##%d", g_thx_names[i], i); if (ImGui::Selectable(row, th_sel == i + 1)) { th_sel = i + 1; g_dn_bind = g_thx_ids[i]; } }
            ImGui::EndCombo();
        }
        if (th_sel > 0) {
            grid_row("Volume Cues"); ImGui::Checkbox("Also add volume cues", &g_dn_cues);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Init, VolIn and VolOut for each track: the source map's values, or retail's.");
        }
        grid_end();
    }
    char btn[96]; snprintf(btn, sizeof btn, "Import %d Event%s###copy", g_dn_pick.Size, g_dn_pick.Size == 1 ? "" : "s");
    if (dlg_buttons(btn, g_dn_pick.Size > 0)) {
        ImVector<int> banks; ImVector<uint32_t> ids;
        for (int i = 0; i < g_dn_pick.Size; i++) { banks.push_back(g_dn_pick[i].bank); ids.push_back(g_dn_pick[i].id); }
        uint32_t to = g_dn_pick.Size == 1 ? g_dn_bind : 0;
        int nres = 0, ncue = 0;
        int rc = op_graft_basket(g_proj, tbi, g_donor, banks.Data, ids.Data, ids.Size, to, to && g_dn_cues, &nres, &ncue);
        char msg[260];
        if (to && g_dn_cues && ncue < 0) snprintf(msg, sizeof msg, "%d event%s imported, no volume cues: %s", ids.Size, ids.Size == 1 ? "" : "s", op_error());
        else if (to && g_dn_cues)        snprintf(msg, sizeof msg, "%d event%s imported with %d volume cue%s.", ids.Size, ids.Size == 1 ? "" : "s", ncue, ncue == 1 ? "" : "s");
        else                             snprintf(msg, sizeof msg, "%d event%s imported, with %d resource%s.", ids.Size, ids.Size == 1 ? "" : "s", nres, nres == 1 ? "" : "s");
        if (dlg_done(rc, msg, tbi, 0)) g_dn_pick.clear();
    }
    ImGui::EndPopup();
}

/* audit: the donor bank's Play / Stop events this bank lacks, by package; Add imports the selection with its closures */
static ImVector<DareAuditItem2> g_au; static ImVector<char> g_au_sel; static int g_au_total = 0; static char g_au_filter[64];
static void audit_refresh(void)
{
    g_au.resize(0); g_au_sel.resize(0); g_au_total = 0;
    if (!g_donor || g_au_bank < 0) return;
    static DareAuditItem2 buf[8192];
    int n = op_audit(g_proj, bank_index_of_node(g_donor_target), g_donor, g_au_bank, buf, 8192, &g_au_total);
    if (n < 0) { set_status("audit: %s", op_error()); return; }
    /* by package then donor order, so a package reads as one block */
    for (int i = 0; i < n; i++) g_au.push_back(buf[i]);
    qsort(g_au.Data, (size_t)g_au.Size, sizeof(DareAuditItem2), [](const void *x, const void *y) {
        const DareAuditItem2 *a = (const DareAuditItem2 *)x, *b = (const DareAuditItem2 *)y;
        int c = strcasecmp(a->package, b->package); if (c) return c;
        c = strcasecmp(a->event, b->event); return c ? c : (a->id < b->id ? -1 : a->id > b->id); });
    g_au_sel.resize(g_au.Size); for (int i = 0; i < g_au.Size; i++) g_au_sel[i] = 1;
}
static void audit_draw(void)
{
    if (!modal_wide("Compare with Sound Map", 44.0f)) return;
    DareNode tb; if (!g_donor || g_donor_target < 0 || m_get(g_donor_target, &tb)) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    int nb = g_donor->nb;
    if (g_au_bank < 0) {
        /* default to the donor's fix bank when it has one: Sam's gear, the usual audit */
        g_au_bank = dm_bank_named(g_donor, "fix"); if (g_au_bank < 0) g_au_bank = 0;
        audit_refresh();
    }
    if (grid_begin("##au")) {
        grid_row("Sound Map"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(tb.name);
        grid_row("Container"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(g_donor_path);
        grid_row("Source Map");
        if (ImGui::BeginCombo("##dbank", dn_bank_name(g_au_bank), ImGuiComboFlags_HeightLarge)) {
            for (int i = 0; i < nb; i++) { ImGui::PushID(i); if (ImGui::Selectable(dn_bank_name(i), i == g_au_bank)) { g_au_bank = i; audit_refresh(); } ImGui::PopID(); }
            ImGui::EndCombo();
        }
        grid_row("Filter"); ImGui::InputTextWithHint("##af", "Search events", g_au_filter, sizeof g_au_filter);
        grid_end();
    }
    const int tbi = bank_index_of_node(g_donor_target);
    int nsel = 0; for (int i = 0; i < g_au.Size; i++) if (g_au_sel[i]) nsel++;
    ImGui::Text("%d of %d missing, %d selected", g_au.Size, g_au_total, nsel);
    if (list_begin("aul", ImGui::GetTextLineHeightWithSpacing() * 16.0f, true)) {
        const char *cur = NULL; int shown = 0;
        for (int i = 0; i < g_au.Size; i++) {
            DareAuditItem2 &a = g_au[i];
            char row[240]; snprintf(row, sizeof row, "%s.%s", a.package, a.event[0] ? a.event : "-");
            if (g_au_filter[0] && !has_text(row, g_au_filter)) continue;
            if (!cur || strcmp(cur, a.package)) {
                cur = a.package;
                int inpk = 0, selpk = 0; for (int j = 0; j < g_au.Size; j++) if (!strcmp(g_au[j].package, cur)) { inpk++; if (g_au_sel[j]) selpk++; }
                ImGui::PushID(i);
                bool all = selpk == inpk;
                if (ImGui::Checkbox("##pk", &all)) for (int j = 0; j < g_au.Size; j++) if (!strcmp(g_au[j].package, cur)) g_au_sel[j] = all ? 1 : 0;
                ImGui::SameLine(); ImGui::Text("%s  (%d)", cur[0] ? cur : "No package name", inpk);
                ImGui::PopID();
            }
            ImGui::PushID(1000000 + i); ImGui::Indent(24.0f);
            bool v = g_au_sel[i] != 0;
            char lab[300]; snprintf(lab, sizeof lab, "%s%s%s%s", a.event[0] ? a.event : "-", a.count == 2 ? "  (Stop)" : "", a.kind[0] ? "  plays a " : "", a.kind);
            if (ImGui::Checkbox(lab, &v)) g_au_sel[i] = v ? 1 : 0;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("0x%08x", a.id);
            ImGui::Unindent(24.0f); ImGui::PopID(); shown++;
        }
        if (!shown && g_au.Size) ImGui::TextDisabled("Nothing matches the filter.");
    }
    ImGui::EndChild();
    if (ImGui::Button("Select All")) for (int i = 0; i < g_au.Size; i++) g_au_sel[i] = 1;
    ImGui::SameLine(); if (ImGui::Button("Select None")) for (int i = 0; i < g_au.Size; i++) g_au_sel[i] = 0;
    char btn[64]; snprintf(btn, sizeof btn, "Import %d Event%s###copy", nsel, nsel == 1 ? "" : "s");
    if (dlg_buttons(btn, nsel > 0, "Close")) {
        static uint32_t ids[8192]; int n = 0;
        for (int i = 0; i < g_au.Size && n < 8192; i++) if (g_au_sel[i]) ids[n++] = g_au[i].id;
        int nres = 0;
        int rc = op_graft(g_proj, tbi, g_donor, g_au_bank, ids, n, NULL, NULL, 0, &nres);
        if (rc) dlg_fail("%s", op_error());
        else {
            char msg[200]; snprintf(msg, sizeof msg, "%d event%s imported from %s, with %d resource%s.", n, n == 1 ? "" : "s", dn_bank_name(g_au_bank), nres, nres == 1 ? "" : "s");
            edit_done(0, msg, tbi, 0); g_dlg_err[0] = 0;
            audit_refresh();
        }
    }
    ImGui::EndPopup();
}

/* reverse-audit: the events shared by Id with a donor bank, all selected; Remove takes them and what only they play */
struct RaItem { uint32_t id; char package[48], event[96]; };
static ImVector<RaItem> g_ra; static ImVector<char> g_ra_sel;
static void ra_refresh(void)
{
    g_ra.resize(0); g_ra_sel.resize(0);
    if (!g_donor || g_ra_bank < 0) return;
    static uint32_t ids[8192];
    const int bi = bank_index_of_node(g_donor_target); if (bi < 0) return;
    int n = op_shared_events(g_proj, bi, g_donor, g_ra_bank, ids, 8192);
    for (int k = 0; k < n; k++) {
        RaItem it; it.id = ids[k]; it.package[0] = it.event[0] = 0;
        const char *full = g_proj ? dp_event_name_hint(g_proj, ids[k], bank_name_ix(bi)) : NULL;
        const char *dot = full ? strchr(full, '.') : NULL;
        if (dot) { snprintf(it.package, sizeof it.package, "%.*s", (int)(dot - full), full); snprintf(it.event, sizeof it.event, "%s", dot + 1); }
        else snprintf(it.event, sizeof it.event, "0x%08x", ids[k]);
        g_ra.push_back(it);
    }
    for (int a = 0; a < g_ra.Size; a++) for (int b = a + 1; b < g_ra.Size; b++)
        if (strcasecmp(g_ra[a].package, g_ra[b].package) > 0 || (!strcasecmp(g_ra[a].package, g_ra[b].package) && strcasecmp(g_ra[a].event, g_ra[b].event) > 0)) { RaItem t = g_ra[a]; g_ra[a] = g_ra[b]; g_ra[b] = t; }
    g_ra_sel.resize(g_ra.Size); for (int i = 0; i < g_ra.Size; i++) g_ra_sel[i] = 1;
}
static void reverse_audit_draw(void)
{
    if (!modal_wide("Events Also in Another Sound Map", 44.0f)) return;
    DareNode tb; if (!g_donor || g_donor_target < 0 || m_get(g_donor_target, &tb)) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    int nb = g_donor->nb;
    if (g_ra_bank < 0) {
        g_ra_bank = dm_bank_named(g_donor, "fix"); if (g_ra_bank < 0) g_ra_bank = 0;
        ra_refresh();
    }
    if (grid_begin("##ra")) {
        grid_row("Sound Map"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(tb.name);
        grid_row("Container"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(g_donor_path);
        grid_row("Source Map");
        if (ImGui::BeginCombo("##dbank", dn_bank_name(g_ra_bank), ImGuiComboFlags_HeightLarge)) {
            for (int i = 0; i < nb; i++) { ImGui::PushID(i); if (ImGui::Selectable(dn_bank_name(i), i == g_ra_bank)) { g_ra_bank = i; ra_refresh(); } ImGui::PopID(); }
            ImGui::EndCombo();
        }
        grid_end();
    }
    int nsel = 0; for (int i = 0; i < g_ra.Size; i++) if (g_ra_sel[i]) nsel++;
    ImGui::Text("%d in both, %d selected", g_ra.Size, nsel);
    if (list_begin("ral", ImGui::GetTextLineHeightWithSpacing() * 16.0f, true)) {
        const char *cur = NULL;
        for (int i = 0; i < g_ra.Size; i++) {
            RaItem &a = g_ra[i];
            if (!cur || strcmp(cur, a.package)) {
                cur = a.package;
                int inpk = 0, selpk = 0; for (int j = 0; j < g_ra.Size; j++) if (!strcmp(g_ra[j].package, cur)) { inpk++; if (g_ra_sel[j]) selpk++; }
                ImGui::PushID(i); bool all = selpk == inpk;
                if (ImGui::Checkbox("##pk", &all)) for (int j = 0; j < g_ra.Size; j++) if (!strcmp(g_ra[j].package, cur)) g_ra_sel[j] = all ? 1 : 0;
                ImGui::SameLine(); ImGui::Text("%s  (%d)", cur[0] ? cur : "No package name", inpk);
                ImGui::PopID();
            }
            ImGui::PushID(1000000 + i); ImGui::Indent(24.0f);
            bool v = g_ra_sel[i] != 0;
            if (ImGui::Checkbox(a.event[0] ? a.event : "-", &v)) g_ra_sel[i] = v ? 1 : 0;
            ImGui::Unindent(24.0f); ImGui::PopID();
        }
    }
    ImGui::EndChild();
    if (ImGui::Button("Select All")) for (int i = 0; i < g_ra.Size; i++) g_ra_sel[i] = 1;
    ImGui::SameLine(); if (ImGui::Button("Select None")) for (int i = 0; i < g_ra.Size; i++) g_ra_sel[i] = 0;
    char btn[64]; snprintf(btn, sizeof btn, "Remove %d Event%s###rm", nsel, nsel == 1 ? "" : "s");
    if (dlg_buttons(btn, nsel > 0)) {
        static uint32_t ids[8192]; int n = 0;
        for (int i = 0; i < g_ra.Size && n < 8192; i++) if (g_ra_sel[i]) ids[n++] = g_ra[i].id;
        const int tbi = bank_index_of_node(g_donor_target);
        int nev = 0, nres = 0;
        int rc = op_remove_events_by_id(g_proj, tbi, ids, n, 1, &nev, &nres);
        char msg[200]; snprintf(msg, sizeof msg, "%d event%s and %d resource%s removed.", nev, nev == 1 ? "" : "s", nres, nres == 1 ? "" : "s");
        dlg_done(rc, msg, tbi, 0);
    }
    ImGui::EndPopup();
}

/* Remove > Bank: an edit like any other (Undo brings it back). Taking out fix leaves its Stops in the
 * other banks pointing nowhere; they are paired by name to a local Play where one exists. */
static void removebank_draw(void)
{
    if (!dlg_begin("Delete Sound Map", 24.0f)) return;
    if (!g_proj) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    ImGui::Text("Delete sound map %s from the project?", g_rb_name);
    if (M()->nb < 2) text_colored_wrapped(COL_WARN, "A container keeps at least one sound map.");
    if (dlg_buttons("Delete", M()->nb >= 2)) {
        int b = dm_bank_named(M(), g_rb_name);
        char msg[160]; snprintf(msg, sizeof msg, "Sound map %s deleted.", g_rb_name);
        if (b < 0) dlg_fail("No sound map %s.", g_rb_name);
        else dlg_done(op_remove_bank(g_proj, b), msg, -1, 0);
    }
    ImGui::EndPopup();
}

/* the donor dialog for one row: the same-named counterpart (same Id, event name or file) is pre-selected */
static void donor_op_begin(int op, int n)
{
    DareNode d; if (m_get(n, &d)) return;
    g_dop = op; g_dop_node = n; g_dop_kind = d.kind; g_dop_pkg = d.pkg; g_dop_id = d.id;
    g_dop_uid = d.kind == DN_EVENT ? ev_uid_of(n) : res_uid_of(n);
    g_dop_bi = bank_index_of_node(n); g_dop_filter[0] = 0;
    const char *nm = (d.kind == DN_LEAF && d.file && strcmp(d.file, "-")) ? d.file : d.name;
    snprintf(g_dop_name, sizeof g_dop_name, "%s", nm ? nm : "");
    donor_begin_mode(bank_node_of(n), 5);
}
/* the donor bank's items for the operation: Play events (with the resource each plays) or Samples */
struct DopItem { uint32_t res, id; char label[200], key[160]; };
static ImVector<DopItem> g_dop_items;
static bool dop_wants_samples(void) { return g_dop == DOP_IMPORT_SAMPLE || g_dop == DOP_REPLACE_SAMPLE; }
static void rec_name(const DmRes *r, char *out, int cap)   /* +0x50..+0x77; +0x78 is a word of its own */
{
    int i = 0; for (; i < 0x28 && i < cap - 1; i++) { char c = (char)r->rec[0x50 + i]; if (!c || (unsigned char)c < 0x20) break; out[i] = c; } out[i] = 0;
}
static bool rec_streamed(const DmRes *r)
{
    char f[48]; rec_name(r, f, sizeof f); size_t L = strlen(f);
    return dm_rd(r->rec, 4) == 1 && L >= 4 && (!strcasecmp(f + L - 4, ".ss0") || !strcasecmp(f + L - 4, ".ls0") || !strcasecmp(f + L - 4, ".ss2") || !strcasecmp(f + L - 4, ".ls2"));
}
static const char* etype_name(uint32_t et)
{
    if (proj_ct()) return et == 1 ? "Sample" : et == 2 ? "Sequence" : et == 3 ? "Switch" : et == 4 ? "Random" : et == 5 ? "Theme" : et == 6 ? "MultiTrack" : et == 7 ? "MultiLayer" : et == 8 ? "Silence" : "resource";
    return et == 1 ? "Sample" : et == 10 ? "Random" : et == 8 ? "Switch" : et == 4 ? "Sequence" : et == 12 ? "Theme" : et == 14 ? "MultiLayer" : et == 13 ? "MultiTrack" : et == 15 ? "Silence" : "resource";
}
/* what a donor resource holds, for its row: a Sample's file; a pool's first members' files (a pool's
 * own name field is whatever the authoring tool left there); nothing for the rest */
static void dop_res_label(const DmBank *B, int ri, char *out, int cap)
{
    out[0] = 0;
    const DmRes *r = &B->rs[ri]; uint32_t et = dm_rd(r->rec, 4);
    if (et == 1) { rec_name(r, out, cap); return; }
    if (et != 4 && et != 8 && et != 10) return;
    uint32_t mu[64]; int n = dm_members(B, r, mu, NULL, 64), shown = 0;
    for (int k = 0; k < n && shown < 2; k++) {
        int mi = dm_res_index(B, mu[k]); if (mi < 0 || dm_rd(B->rs[mi].rec, 4) != 1) continue;
        char f[48]; rec_name(&B->rs[mi], f, sizeof f);
        size_t L = strlen(out); snprintf(out + L, (size_t)cap - L, "%s%s", shown ? " / " : "", f); shown++;
    }
    if (n > shown && shown) { size_t L = strlen(out); snprintf(out + L, (size_t)cap - L, " (+%d)", n - shown); }
}
static void dop_refresh(void)
{
    g_dop_items.resize(0); g_dop_sel = -1;
    if (!g_donor || g_dop_bank < 0 || g_dop == DOP_REPLACE_BANK) return;
    const DmBank *DB = &g_donor->b[g_dop_bank];
    if (dop_wants_samples()) {
        for (int i = 0; i < DB->nrs; i++) {
            const DmRes *r = &DB->rs[i]; if (dm_rd(r->rec, 4) != 1 || rec_streamed(r)) continue;
            DopItem it; it.res = r->uid; it.id = 0;
            char nk[48]; rec_name(r, nk, sizeof nk);
            snprintf(it.label, sizeof it.label, "Sample %s", nk[0] ? nk : "(unnamed)");
            snprintf(it.key, sizeof it.key, "%s", nk); { char *dot = strrchr(it.key, '.'); if (dot) *dot = 0; }
            g_dop_items.push_back(it);
        }
    } else {
        for (int i = 0; i < DB->nev; i++) {
            const DmEvent *e = &DB->ev[i]; if (dm_rd(e->rec, 4) != 1 || e->a.kind != DM_REF_RES) continue;
            int ri = dm_res_index(DB, e->a.uid); if (ri < 0) continue;
            DopItem it; it.res = e->a.uid; it.id = dm_rd(e->rec, 0);
            char nk[100]; dop_res_label(DB, ri, nk, sizeof nk);
            const char *full = dn_event_name(g_dop_bank, it.id);
            snprintf(it.label, sizeof it.label, "%s  ->  %s %s", full, etype_name(dm_rd(DB->rs[ri].rec, 4)), nk);
            snprintf(it.key, sizeof it.key, "%s", full);
            g_dop_items.push_back(it);
        }
    }
    /* as a person reads them: package then event (the key is "Package.Event"), or the Sample's file */
    qsort(g_dop_items.Data, (size_t)g_dop_items.Size, sizeof(DopItem), [](const void *x, const void *y) {
        const DopItem *a = (const DopItem *)x, *b = (const DopItem *)y;
        int ea = !a->key[0] || a->key[0] == '?', eb = !b->key[0] || b->key[0] == '?';
        if (ea != eb) return ea - eb;
        int c = strcasecmp(a->key, b->key); if (c) return c;
        c = strcasecmp(a->label, b->label); return c ? c : (a->id < b->id ? -1 : a->id > b->id); });
    /* the same-named counterpart: same Id, then same event name / file name */
    const char *want = g_dop_name;
    for (int i = 0; i < g_dop_items.Size && g_dop_sel < 0; i++) if (!dop_wants_samples() && g_dop_kind == DN_EVENT && g_dop_items[i].id == g_dop_id) g_dop_sel = i;
    for (int i = 0; i < g_dop_items.Size && g_dop_sel < 0; i++) {
        const char *k = g_dop_items[i].key;
        if (dop_wants_samples()) { char st[96]; snprintf(st, sizeof st, "%s", want); char *dot = strrchr(st, '.'); if (dot) *dot = 0; if (!strcasecmp(k, st)) g_dop_sel = i; }
        else if (!strcasecmp(k, want)) g_dop_sel = i;
    }
}
/* after an import the clicked row takes the copy, as a pool element or what the event plays; one undo step from d0 */
static const char *g_place_from = "the imported copy";
static void dop_place(uint32_t newres, int d0)
{
    const int bi = g_dop_bi;
    int row = g_dop_kind == DN_EVENT ? dv_find_event(g_view, bi, g_dop_uid) : dv_find_res(g_view, bi, g_dop_uid);
    DareNode d; int target = -1;
    if (row >= 0 && g_dop_kind == DN_NODE) target = row;
    else if (row >= 0 && g_dop_kind == DN_EVENT) {
        int k[1]; if (m_children(row, k, 1) == 1 && !m_get(k[0], &d) && d.kind == DN_NODE &&
                       (d.s3kind == NK_RANDOM || d.s3kind == NK_SWITCH || d.s3kind == NK_SEQUENCE)) target = k[0];
    }
    char msg[240]; int rc = 0;
    if (target >= 0 && !m_get(target, &d)) {
        int n = m_children(target, NULL, 0);
        rc = op_elem_add(g_proj, bi, res_uid_of(target), newres, d.s3kind == NK_RANDOM ? 0x1000 : n > 0 ? n : 0);
        /* a Random's weights total 100% in every retail map: the newcomer's share is taken from the rest */
        if (!rc && d.s3kind == NK_RANDOM) rc = op_rebalance(g_proj, bi, res_uid_of(target));
        snprintf(msg, sizeof msg, "Added %s to the %s.", g_place_from, s3_kind_name(d.s3kind));
    } else if (row >= 0 && g_dop_kind == DN_EVENT) {
        rc = op_set_event_resource(g_proj, bi, g_dop_uid, newres);
        snprintf(msg, sizeof msg, "Added %s. The event now plays it.", g_place_from);
    } else snprintf(msg, sizeof msg, "Added %s. Nothing plays it yet.", g_place_from);
    if (!rc) dp_merge(g_proj, dp_undo_depth(g_proj) - d0, "Import");
    edit_done(rc, msg, bi, newres);
    g_place_from = "the imported copy";
}
/* Create > Sample from WAV on a Play event or a pool: placed the way a donor import is */
static void import_wav_into(int n)
{
    DareNode d; if (!g_proj || m_get(n, &d)) return;
    char wav[1024]; snprintf(wav, sizeof wav, "%s", g_out);
    if (!redare_pick_file_filtered(wav, (int)sizeof wav, "WAV (16-bit mono PCM)", "*.wav")) return;
    char dir[1024], base[256]; path_split(wav, dir, sizeof dir, base, sizeof base);
    char *dot = strrchr(base, '.'); if (dot) *dot = 0;
    const int bi = bank_index_of_node(n), d0 = dp_undo_depth(g_proj);
    g_dop_kind = d.kind; g_dop_node = n; g_dop_bi = bi; g_dop_id = d.id; g_dop_uid = d.kind == DN_EVENT ? ev_uid_of(n) : res_uid_of(n);
    uint32_t res = 0;
    int rc = op_add_sample(g_proj, bi, d.pkg, wav, base, &res);
    if (rc) { edit_done(rc, "", bi, 0); return; }
    g_place_from = "the WAV";
    dop_place(res, d0);
}
/* the row dialog's button: the selected donor item applied to the row */
static int dop_apply(void)
{
    if (!g_donor || !g_proj || g_dop_bank < 0) return 1;
    const bool listed = g_dop != DOP_REPLACE_BANK;
    if (listed && (g_dop_sel < 0 || g_dop_sel >= g_dop_items.Size)) return 1;
    char tbank[64]; snprintf(tbank, sizeof tbank, "%s", bank_name_ix(g_dop_bi));
    const char *dbank = dn_bank_name(g_dop_bank); const int bi = g_dop_bi, db = g_dop_bank;
    const DopItem *it = listed ? &g_dop_items[g_dop_sel] : NULL;
    int rc = 0; char msg[260] = "";
    switch (g_dop) {
    case DOP_IMPORT_RESOURCE: case DOP_IMPORT_SAMPLE: {
        const int d0 = dp_undo_depth(g_proj); uint32_t nr = 0;
        rc = op_import_resource(g_proj, bi, g_donor, db, it->res, g_dop_pkg, &nr);
        if (rc) edit_done(rc, "", bi, 0); else dop_place(nr, d0); break; }
    case DOP_REPLACE_EVENT: { int gone = 0; rc = op_replace_event(g_proj, bi, g_dop_uid, g_donor, db, it->id, &gone);
                              snprintf(msg, sizeof msg, "Event replaced from %s.", dbank); edit_done(rc, msg, bi, 0); break; }
    case DOP_REPLACE_RESOURCE: {
        const int d0 = dp_undo_depth(g_proj); uint32_t nr = 0; int gone = 0;
        rc = op_import_resource(g_proj, bi, g_donor, db, it->res, g_dop_pkg, &nr);
        if (!rc) { rc = op_swap_resource(g_proj, bi, g_dop_uid, nr, &gone); if (rc) dp_undo(g_proj); }
        if (!rc) dp_merge(g_proj, dp_undo_depth(g_proj) - d0, "Replace resource");
        snprintf(msg, sizeof msg, "Resource replaced from %s.", dbank); edit_done(rc, msg, bi, nr); break; }
    case DOP_REPLACE_SAMPLE: { DareInlineReplace2 r; memset(&r, 0, sizeof r);
        rc = op_replace_sample(g_proj, bi, g_dop_uid, g_donor, db, it->res, &r);
        snprintf(msg, sizeof msg, "Sample now uses %s's audio.", it->label + 7); edit_done(rc, msg, bi, g_dop_uid); break; }
    case DOP_REPLACE_BANK: {
        rc = op_replace_bank(g_proj, bi, g_donor, db);
        snprintf(msg, sizeof msg, "Sound map %s replaced with %s from the other container.", tbank, dbank); edit_done(rc, msg, bi, 0); break; }
    }
    return rc;
}
static void donor_op_draw(void)
{
    static const char *const what[] = { "Import Resource", "Import Sample", "Replace Event", "Replace Resource", "Replace Sample", "Replace Sound Map" };
    char title[96]; snprintf(title, sizeof title, "%s from Container###dop", what[g_dop]);
    if (!modal_wide(title, 40.0f)) return;
    if (!g_donor || !g_proj || g_dop_bi < 0) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    int nb = g_donor->nb;
    char tbank[64]; snprintf(tbank, sizeof tbank, "%s", bank_name_ix(g_dop_bi));
    if (g_dop_bank < 0) {
        g_dop_bank = dm_bank_named(g_donor, tbank); if (g_dop_bank < 0) g_dop_bank = 0;   /* the same-named bank first */
        dop_refresh();
    }
    const bool listed = g_dop != DOP_REPLACE_BANK;
    if (grid_begin("##dop")) {
        grid_row(g_dop == DOP_REPLACE_BANK ? "Sound Map" : "Target"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(g_dop_name[0] ? g_dop_name : tbank);
        grid_row("Container"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(g_donor_path);
        grid_row("Source Map");
        if (ImGui::BeginCombo("##dbank", dn_bank_name(g_dop_bank), ImGuiComboFlags_HeightLarge)) {
            for (int i = 0; i < nb; i++) { ImGui::PushID(i); if (ImGui::Selectable(dn_bank_name(i), i == g_dop_bank)) { g_dop_bank = i; dop_refresh(); } ImGui::PopID(); }
            ImGui::EndCombo();
        }
        if (listed) {
            grid_row("Filter"); ImGui::InputTextWithHint("##dopf", "Search", g_dop_filter, sizeof g_dop_filter);
            grid_row(dop_wants_samples() ? "Sample" : "Event");
            if (list_begin("dopl", ImGui::GetTextLineHeightWithSpacing() * 14.0f, true)) {
                for (int i = 0; i < g_dop_items.Size; i++) {
                    if (g_dop_filter[0] && !has_text(g_dop_items[i].label, g_dop_filter)) continue;
                    ImGui::PushID(i);
                    if (ImGui::Selectable(g_dop_items[i].label, i == g_dop_sel)) g_dop_sel = i;
                    if (i == g_dop_sel && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY(0.3f);
                    ImGui::PopID();
                }
                if (!g_dop_items.Size) ImGui::TextDisabled(dop_wants_samples() ? "No inline Samples in the source map." : "No Play events in the source map.");
                ImGui::EndChild();
            }
        }
        grid_end();
    }
    if (g_dop == DOP_REPLACE_BANK) { char w[200]; snprintf(w, sizeof w, "Sound map %s is replaced with %s from the other container, keeping the name %s.", tbank, dn_bank_name(g_dop_bank), tbank); text_colored_wrapped(COL_WARN, w); }
    if (dlg_buttons(what[g_dop], !listed || g_dop_sel >= 0)) {
        if (dop_apply()) dlg_fail("%s", op_error());
        else ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

/* replace a whole package with a donor bank's: ids preserved, codec-4 bodies carried raw */
static void pkgrep_draw(void)
{
    if (!modal_wide("Replace Package from Container", 40.0f)) return;
    DareNode tb; if (!g_donor || !g_proj || g_donor_target < 0 || m_get(g_donor_target, &tb)) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    const float fs = ImGui::GetFontSize();
    const char *pkname = dp_package_name(g_proj, g_donor_pkg, tb.name);
    char pk[96]; snprintf(pk, sizeof pk, "%s", pkname ? pkname : "?");
    int shown = 0;
    bool open = grid_begin("##pr");
    if (open) {
        grid_row("Package"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(pk);
        grid_row("Sound Map"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(tb.name);
        grid_row("Container"); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(g_donor_path);
        grid_row("Source Map");
    }
    if (open && list_begin("##pkb", ImGui::GetTextLineHeightWithSpacing() * 14.0f, true)) {
        for (int b = 0; b < g_donor->nb; b++) {
            const DmBank *DB = &g_donor->b[b]; int n = 0; ImGuiTextBuffer evs;
            for (int i = 0; i < DB->nev; i++) {
                uint32_t id = dm_rd(DB->ev[i].rec, 0);
                if (dm_rd(DB->ev[i].rec, 4) != 1 || (id >> 16) != g_donor_pkg) continue;
                const char *full = dn_event_name(b, id), *dot = strchr(full, '.');
                evs.appendf("%s%s", n ? ", " : "", dot ? dot + 1 : full);
                n++;
            }
            if (!n) continue;
            char row[96]; snprintf(row, sizeof row, "%s  (%d event%s)", DB->name, n, n == 1 ? "" : "s");
            ImGui::PushID(b);
            if (ImGui::Selectable(row, g_pk_bank == b)) g_pk_bank = b;
            if (ImGui::IsItemHovered()) {
                ImGui::BeginTooltip(); ImGui::PushTextWrapPos(fs * 40.0f);
                ImGui::TextUnformatted(evs.c_str());
                ImGui::PopTextWrapPos(); ImGui::EndTooltip(); }
            ImGui::PopID();
            shown++;
        }
        if (!shown) ImGui::TextDisabled("No sound map there has this package.");
        ImGui::EndChild();
    }
    if (open) grid_end();
    const int bi = bank_index_of_node(g_donor_target);
    if (dlg_buttons("Replace", g_pk_bank >= 0)) {
        DarePackageReplace2 r; memset(&r, 0, sizeof r);
        int rc = op_replace_package(g_proj, bi, g_donor, g_pk_bank, g_donor_pkg, &r);
        char msg[300]; snprintf(msg, sizeof msg, "Package %s replaced: %d event%s in, %d out.", pk, r.events_grafted, r.events_grafted == 1 ? "" : "s", r.events_removed);
        dlg_done(rc, msg, bi, 0);
    }
    ImGui::EndPopup();
}

/* a volume cue (type-10 event): +0x0C rNewVolume_dB (16.16), +0x10 rFadeDuration (16.16 s), +0x14 eFadeType,
 * +0x18 lTrackID */
static void draw_cue(int bi, uint32_t ev)
{
    DmBank *B = M_bank(bi); int k = B ? dm_ev_index(B, ev) : -1; if (k < 0) return;
    const uint8_t *rec = B->ev[k].rec;
    uint32_t vol = dm_rd(rec, 0x0C), fade = dm_rd(rec, 0x10), curve = dm_rd(rec, 0x14), track = dm_rd(rec, 0x18);
    int off = 0; uint32_t val = 0;
    if (!cat_begin("Cue")) return;
    prop_row("Level");
    float db = (float)(int32_t)vol / 65536.0f;
    if (ImGui::InputFloat("##db", &db, 0, 0, "%.2f dB", ImGuiInputTextFlags_EnterReturnsTrue)) { off = 0x0C; val = (uint32_t)(int32_t)(db_q(db) * 65536.0f); }
    prop_row("Fade");
    float fs = (float)fade / 65536.0f;
    if (ImGui::InputFloat("##fs", &fs, 0, 0, "%.2f s", ImGuiInputTextFlags_EnterReturnsTrue) && fs >= 0.0f) { off = 0x10; val = (uint32_t)(fs * 65536.0f + 0.5f); }
    prop_row("Curve");
    int cv = (int)curve < 12 ? (int)curve : 0;
    if (ImGui::Combo("##cv", &cv, g_fade_names, 12) && cv != (int)curve) { off = 0x14; val = (uint32_t)cv; }
    prop_row("Track");
    int tr = (int)track;
    if (ImGui::Combo("##tr", &tr, "0 (music)\0" "1\0" "2\0") && tr != (int)track) { off = 0x18; val = (uint32_t)tr; }
    cat_end();
    if (off) edit_done_event(op_set_event_word(g_proj, bi, ev, off, val), "Cue changed.", bi, ev);
}

/* Chaos Theory: every word of the record, settable unless the writer owns it (op_ct_word_locked); one undo step
 * per Enter */
static void draw_ct_words(int bi, int is_ev, uint32_t uid)
{
    DmBank *B = M_bank(bi); if (!B) return;
    int k = is_ev ? dm_ev_index(B, uid) : dm_res_index(B, uid); if (k < 0) return;
    const uint8_t *rec = is_ev ? B->ev[k].rec : B->rs[k].rec;
    const int n = (int)(is_ev ? dm_ev_size(B) : dm_res_size(B));
    if (!ImGui::CollapsingHeader("Record Words")) return;
    int set_off = -1; uint32_t set_val = 0;
    if (ImGui::BeginTable("ctw", 4, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
        ImGui::TableSetupColumn("Word"); ImGui::TableSetupColumn("Value"); ImGui::TableSetupColumn("Int / 16.16"); ImGui::TableSetupColumn("Name");
        ImGui::TableHeadersRow();
        for (int o = 0; o < n; o += 4) {
            uint32_t v = dm_rd(rec, (size_t)o);
            const char *lk = op_ct_word_locked(B, is_ev, rec, o), *nm = op_ct_word_name(B, is_ev, rec, o);
            ImGui::TableNextRow(); ImGui::PushID(o);
            ImGui::TableNextColumn(); ImGui::Text("+0x%02X", o);
            ImGui::TableNextColumn(); ImGui::SetNextItemWidth(90);
            if (lk) { ImGui::TextDisabled("%08X", v); if (ImGui::IsItemHovered()) ImGui::SetTooltip("Locked: %s", lk); }
            else {
                /* the widget keeps its own text while it is being typed in; the word is set on Enter */
                uint32_t tmp = v;
                if (ImGui::InputScalar("##v", ImGuiDataType_U32, &tmp, NULL, NULL, "%08X",
                                       ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_EnterReturnsTrue) && tmp != v) {
                    set_off = o; set_val = tmp; }
            }
            ImGui::TableNextColumn(); ImGui::TextDisabled("%d / %.4f", (int32_t)v, (double)(int32_t)v / 65536.0);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(nm && *nm ? nm : "");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (set_off >= 0) {
        uint32_t was = dm_rd(rec, (size_t)set_off);
        char what[160]; snprintf(what, sizeof what, "Word +0x%02X changed from %08X to %08X.", set_off, was, set_val);
        if (is_ev) edit_done_event(op_ct_set_word(g_proj, bi, 1, uid, set_off, set_val), what, bi, uid);
        else       edit_done(op_ct_set_word(g_proj, bi, 0, uid, set_off, set_val), what, bi, uid);
    }
}

/* an SC1 / PT pool is changed only in its Properties dialog, which keeps a Random at 100% */
static const char *tier_name(uint32_t c);
static void pool_begin(int n, uint32_t et);
static void draw_elements(const DareNode &d, int bi, uint32_t ru, DmBank *B, DmRes *R)
{
    static ImVector<uint32_t> mu, mv;
    int nm = dm_members(B, R, NULL, NULL, 0); if (nm <= 0) return;
    mu.resize(nm); mv.resize(nm); dm_members(B, R, mu.Data, mv.Data, nm);
    if (!ImGui::CollapsingHeader(d.s3kind == NK_THEME ? "Parts" : "Elements", ImGuiTreeNodeFlags_DefaultOpen)) return;
    const bool ro = !proj_ct() && (d.s3kind == NK_RANDOM || d.s3kind == NK_SWITCH || d.s3kind == NK_SEQUENCE);
    if (ro && ImGui::Button("Properties...")) { const int n = g_target; pool_begin(n, d.s3kind == NK_RANDOM ? 10 : d.s3kind == NK_SWITCH ? 8 : 4); return; }
    if (!ro && d.s3kind == NK_RANDOM) {
        if (ImGui::Button("Rebalance")) edit_done(op_rebalance(g_proj, bi, ru), "Probabilities rebalanced.", bi, ru);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Scale every probability so they total 100%%.");
    }
    const char *vk = d.s3kind == NK_RANDOM ? "Probability" : d.s3kind == NK_SWITCH ? "Case" : d.s3kind == NK_SEQUENCE ? "Step" : d.s3kind == NK_THEME ? "Duration" : "Value";
    int op = 0, opi = -1, opto = -1; long newval = 0;
    /* the edges drag; a Switch's column starts wide enough for the longest SURFACE_ name */
    if (ImGui::BeginTable(d.s3kind == NK_SWITCH ? "elems_sw" : "elems", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable)) {
        const float vw = d.s3kind == NK_SWITCH ? ImGui::CalcTextSize("SURFACE_BreakingGlass").x + ImGui::GetStyle().CellPadding.x * 2.0f + 4.0f
                                               : ImGui::GetFontSize() * 7.0f;
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize);
        ImGui::TableSetupColumn("Resource", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(vk, ImGuiTableColumnFlags_WidthFixed, vw);
        ImGui::TableSetupColumn("##mv", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableHeadersRow();
        for (int idx = 0; idx < nm; idx++) {
            ImGui::TableNextRow(); ImGui::PushID(idx);
            ImGui::TableNextColumn(); ImGui::AlignTextToFramePadding(); ImGui::Text("%d", idx + 1);
            ImGui::TableNextColumn();
            {   int fx = 0; dm_elem_target(B, R, idx, &fx);
                int row = fx ? -1 : dv_find_res(g_view, bi, mu[idx]); DareNode x; char lb[200] = "";
                if (row >= 0 && !m_get(row, &x)) res_title(row, &x, lb, sizeof lb);
                if (!lb[0] && !fx) { int mr = dm_res_index(B, mu[idx]); if (mr >= 0) rec_name(&B->rs[mr], lb, sizeof lb); }
                ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(lb[0] ? lb : fx ? "(Map Fix)" : "?"); }
            ImGui::TableNextColumn(); ImGui::SetNextItemWidth(-FLT_MIN);
            if (ro) {
                ImGui::AlignTextToFramePadding();
                if (d.s3kind == NK_RANDOM) ImGui::Text("%.1f %%", (double)mv[idx] * 100.0 / 65536.0);
                else if (d.s3kind == NK_SEQUENCE) ImGui::Text("%d", idx + 1);
                else {
                    /* Special's footstep Switch keys movement tiers, and its cases are the surface Switches; any
                     * other Switch keys the game's ESurfaceType */
                    bool tiers = d.pkg == 0;
                    for (int q = 0; q < nm && tiers; q++) { const int t = dm_res_index(B, mu[q]); tiers = t >= 0 && dm_rd(B->rs[t].rec, 4) == 8; }
                    const char *cn = tiers ? tier_name(mv[idx]) : surface_name(mv[idx]);
                    if (!cn) ImGui::Text("case %u", mv[idx]); else if (tiers) ImGui::TextUnformatted(cn); else ImGui::Text("SURFACE_%s", cn);
                }
            } else if (d.s3kind == NK_RANDOM) {
                float pct = (float)mv[idx] * 100.0f / 65536.0f;
                if (ImGui::InputFloat("##v", &pct, 0, 0, "%.1f %%", ImGuiInputTextFlags_EnterReturnsTrue) && pct >= 0.0f) { op = 1; opi = idx; newval = (long)(pct * 65536.0f / 100.0f + 0.5f); }
            } else if (d.s3kind == NK_THEME) {
                float sec = (float)(int32_t)mv[idx] / 65536.0f;
                if (ImGui::InputFloat("##v", &sec, 0, 0, "%.2f s", ImGuiInputTextFlags_EnterReturnsTrue) && sec > 0.0f) { op = 1; opi = idx; newval = (long)(sec * 65536.0f + 0.5f); }
            } else if (d.s3kind == NK_SEQUENCE) { ImGui::AlignTextToFramePadding(); ImGui::Text("%d", idx + 1); }
            else {
                int iv = (int)mv[idx];
                if (ImGui::InputInt("##v", &iv, 0, 0, ImGuiInputTextFlags_EnterReturnsTrue) && iv >= 0) { op = 1; opi = idx; newval = iv; }
            }
            ImGui::TableNextColumn();
            if (!ro) {
                if (ImGui::SmallButton("Up") && idx > 0) { op = 2; opi = idx; opto = idx - 1; }
                ImGui::SameLine(); if (ImGui::SmallButton("Down") && idx + 1 < nm) { op = 2; opi = idx; opto = idx + 1; }
                ImGui::SameLine(); if (ImGui::SmallButton("Remove")) { op = 3; opi = idx; }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (op == 1) edit_done(op_elem_set_value(g_proj, bi, ru, opi, (uint32_t)newval), "Element changed.", bi, ru);
    if (op == 2) edit_done(op_elem_move(g_proj, bi, ru, opi, opto), "Element moved.", bi, ru);
    if (op == 3) edit_done(op_elem_remove(g_proj, bi, ru, opi), "Element removed.", bi, ru);
}

static void props_format(const DareNode &d, const char *src)
{
    if (d.kind != DN_LEAF || !cat_begin("Format")) return;
    char len[32] = "-"; if (d.frames && d.rate) fmt_time((double)d.frames / (double)d.rate, len, sizeof len);
    prop_text("Codec", "%s", kind_name(d.codec_kind));
    prop_text("Rate", "%u Hz", d.rate);
    prop_text("Channels", "%u", d.ch);
    prop_text("Length", "%s", len);
    prop_text("Size", "%u bytes", d.size);
    prop_text("Storage", "%s", d.inlined ? "Inline" : "External");
    if (src[0]) prop_text("Source", "%s", src);
    cat_end();
}
/* the properties pane: what the selected row is, what can be set on it, then its format */
static void draw_props(void)
{
    if (g_target < 0) return;
    DareNode d; if (m_get(g_target, &d)) return;
    const bool busy = g_job_kind != JOB_NONE;
    /* the node's strings live in buffers the next node read reuses, so they are copied first */
    char name[200], file[200], src[400];
    snprintf(name, sizeof name, "%s", d.name ? d.name : "-");
    snprintf(file, sizeof file, "%s", (d.file && *d.file && strcmp(d.file, "-")) ? d.file : "-");
    snprintf(src, sizeof src, "%s", (d.source && *d.source && strcmp(d.source, "-")) ? d.source : "");
    if (d.kind == DN_EVENT) {
        static const char *kinds[] = { "?", "Play", "Stop", "Stop All", "StopGo", "Pitch", "Volume", "Pan", "Effect", "Extra", "Volume Cue" };
        if (cat_begin("Event")) {
            prop_text("Name", "%s", name);
            prop_text("Type", "%s", d.etype < 11 ? kinds[d.etype] : "?");
            prop_text("Id", "0x%08x", d.id);
            if (d.etype == DARE_EV_STOP || d.etype == DARE_EV_STOPGO) prop_text("Stops", "%s%s", d.ev_stop ? d.ev_stop : "?", d.ev_xstop ? "  (Map Fix)" : "");
            if (d.etype == DARE_EV_STOPGO) prop_text("Then Starts", "%s%s", d.ev_go ? d.ev_go : "?", d.ev_xgo ? "  (Map Fix)" : "");
            if (d.ev_stop_ref) prop_text("Stored Target", "%s (fix event 0, untested in game)", d.ev_stop_ref);
            int k[1]; if (m_children(g_target, k, 1) == 1) { DareNode r; if (!m_get(k[0], &r)) { char lbl[200]; res_title(k[0], &r, lbl, sizeof lbl); prop_text("Plays", "%s", lbl); } }
            cat_end();
        }
        if (!g_proj) return;
        ImGui::BeginDisabled(busy);
        if (proj_ct()) draw_ct_words(bank_index_of_node(g_target), 1, ev_uid_of(g_target));
        else if (d.etype == DARE_EV_VOLUME) draw_cue(bank_index_of_node(g_target), ev_uid_of(g_target));
        ImGui::EndDisabled();
        return;
    }
    if (d.kind == DN_LEAF && d.codec_kind == DK_STREAM) { draw_layers(d); return; }
    if (d.kind == DN_BANK)  { if (cat_begin("Sound Map")) { prop_text("Name", "%s", name); prop_text("Resources", "%u", d.resources); cat_end(); } return; }
    if (d.kind == DN_GROUP) { if (cat_begin("Package")) { char gl[200]; group_label(&d, gl, sizeof gl); prop_text("Name", "%s", gl); prop_text("Id", "0x%04x", d.pkg); cat_end(); } return; }
    if (d.kind != DN_LEAF && d.kind != DN_NODE) return;

    if (cat_begin(d.kind == DN_LEAF ? "Sample" : "Resource")) {
        if (d.kind == DN_LEAF) prop_text("Name", "%s", file);
        else { char lbl[200]; res_title(g_target, &d, lbl, sizeof lbl); prop_text("Type", "%s", lbl); }
        prop_text("Event", "%s", d.unreached ? "None plays it" : name);
        prop_text("Id", "0x%08x", d.id);
        prop_text("Sound Map", "%s", bank_name_of_node(g_target));
        if (d.kind == DN_NODE && d.s3kind == NK_SILENCE && !g_proj) prop_text("Length", "%.2f s", (double)d.silence / 65536.0);
        cat_end();
    }
    /* what can be set comes before the Format the file has */
    if (!g_proj) { props_format(d, src); return; }
    const int bi = bank_index_of_node(g_target); const uint32_t ru = res_uid_of(g_target);
    DmBank *B = M_bank(bi); int ri = B ? dm_res_index(B, ru) : -1; if (ri < 0) { props_format(d, src); return; }
    DmRes *R = &B->rs[ri];
    const uint8_t *rec = R->rec;
    ImGui::BeginDisabled(busy);
    if (proj_ct()) {
        /* Chaos Theory, Double Agent v2: every resource's level (+0x14), a Silence's length, a Sample's
         * loop point where the codec lets the data be cut, and a node's elements; the raw words last */
        const bool da = B->ct == 2;
        if (cat_begin("Sound")) {
            static float db; static int editing = -1;
            if (editing != g_target) { db = (float)(int32_t)dm_rd(rec, 0x14) / 65536.0f; editing = g_target; }
            prop_row(d.kind == DN_LEAF ? "Volume" : "Level");
            db_slider("##ctvol", &db, -60.0f, 12.0f);
            if (ImGui::IsItemDeactivatedAfterEdit()) edit_done(op_set_volume(g_proj, bi, ru, (int32_t)(db_q(db) * 65536.0f)), "Volume set.", bi, ru);
            if (d.kind == DN_LEAF && d.etype == 1) {
                /* the loop point: intro frames, then a body that repeats. PCM (CT 0/1, DA 1) and DA's Xbox
                 * IMA cut exactly; type-5 (3) is re-encoded as two streams; an Ogg loop is two .ogg files */
                uint32_t codec = dm_rd(rec, da ? 0x48 : 0x50);
                uint32_t fa = dm_rd(rec, da ? 0x28 : 0x30), fb = dm_rd(rec, da ? 0x30 : 0x38), tot = fa + fb;
                bool movable = da ? ((codec == 0 && (!fb || fa % 64 == 0)) || codec == 1 || codec == 3) : (codec <= 1 || codec == 3);
                bool loops = fb != 0;
                prop_row("Loop");
                ImGui::BeginDisabled(!movable);
                if (ImGui::Checkbox("##loop", &loops)) {
                    uint32_t in = loops ? 0 : tot, bo = loops ? tot : 0;
                    edit_done(op_set_loop(g_proj, bi, ru, in, bo), loops ? "Loop on." : "Loop off.", bi, ru);
                }
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip(!movable ? "This Sample's loop can't move." : codec == 3 ? "Each move re-encodes the audio." : da && codec == 0 ? "Moves in steps of 64 frames." : "Loop the whole Sample.");
                if (fb && movable) {
                    prop_row("Loop Start");
                    int at = (int)fa;
                    if (ImGui::InputInt("##loopat", &at, da ? 64 : 100, da ? 640 : 1000, ImGuiInputTextFlags_EnterReturnsTrue)) {
                        if (at < 0) at = 0; if ((uint32_t)at >= tot) at = (int)tot - 1;
                        if (da) at = at / 64 * 64;
                        edit_done(op_set_loop(g_proj, bi, ru, (uint32_t)at, tot - (uint32_t)at), "Loop start set.", bi, ru);
                    }
                    prop_text("Intro", "%.2f s, then %.2f s loops", d.rate ? (double)fa / d.rate : 0.0, d.rate ? (double)fb / d.rate : 0.0);
                }
                if (!da && codec == 4) {
                    prop_row("Ogg Loop");
                    if (ImGui::SmallButton("Set from Intro and Loop .ogg...")) {
                        char f1[1024], f2[1024]; snprintf(f1, sizeof f1, "%s", g_out); snprintf(f2, sizeof f2, "%s", g_out);
                        if (redare_pick_file_filtered(f1, (int)sizeof f1, "The intro, played once (*.ogg)", "*.ogg") &&
                            redare_pick_file_filtered(f2, (int)sizeof f2, "The body that loops (*.ogg)", "*.ogg")) {
                            if (g_pcm_node == g_target) drop_clip();
                            edit_done(op_ct_set_loop_ogg(g_proj, bi, ru, f1, f2), "Intro and loop set.", bi, ru);
                        }
                    }
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Untested in game: no retail Ogg Sample loops.");
                }
            } else if (d.kind == DN_NODE && d.s3kind == NK_SILENCE) {
                static float sec; static int sedit = -1;
                if (sedit != g_target) { sec = (float)d.silence / 65536.0f; sedit = g_target; }
                prop_row("Length");
                if (ImGui::InputFloat("##len", &sec, 0, 0, "%.2f s", ImGuiInputTextFlags_EnterReturnsTrue) && sec > 0.0f)
                    edit_done(op_set_silence(g_proj, bi, ru, (uint32_t)(sec * 65536.0f + 0.5f)), "Silence length set.", bi, ru);
            }
            cat_end();
        }
        if (d.kind == DN_NODE && (d.s3kind == NK_RANDOM || d.s3kind == NK_SWITCH || d.s3kind == NK_SEQUENCE || d.s3kind == NK_THEME))
            draw_elements(d, bi, ru, B, R);
        ImGui::EndDisabled();
        props_format(d, src);
        ImGui::BeginDisabled(busy); draw_ct_words(bi, 0, ru); ImGui::EndDisabled();
        return;
    }
    if (d.kind == DN_LEAF && d.etype == 1) {
        if (cat_begin("Sound")) {
            int32_t v16 = (int32_t)dm_rd(rec, 0x18); uint32_t mode = dm_rd(rec, 0x2C);
            static float db; static int editing = -1;
            if (editing != g_target) { db = (float)v16 / 65536.0f; editing = g_target; }
            prop_row("Volume");
            db_slider("##vol", &db, -60.0f, 12.0f);
            if (ImGui::IsItemDeactivatedAfterEdit()) edit_done(op_set_volume(g_proj, bi, ru, (int32_t)(db_q(db) * 65536.0f)), "Volume set.", bi, ru);
            prop_row("Playback");
            int mi = mode == 1 ? 1 : 0; const char *modes[] = { "Normal", "Loop" };
            if (ImGui::Combo("##mode", &mi, modes, 2)) edit_done(op_set_playback_mode(g_proj, bi, ru, (uint32_t)mi), "Playback set.", bi, ru);
            cat_end();
        }
    } else if (d.kind == DN_NODE && d.s3kind == NK_SILENCE) {
        if (cat_begin("Silence")) {
            uint32_t s16 = dm_rd(rec, 0x1C);
            static float sec; static int editing = -1;
            if (editing != g_target) { sec = (float)s16 / 65536.0f; editing = g_target; }
            prop_row("Length");
            if (ImGui::InputFloat("##len", &sec, 0, 0, "%.2f s", ImGuiInputTextFlags_EnterReturnsTrue) && sec > 0.0f)
                edit_done(op_set_silence(g_proj, bi, ru, (uint32_t)(sec * 65536.0f + 0.5f)), "Silence length set.", bi, ru);
            cat_end();
        }
    } else if (d.kind == DN_NODE) draw_elements(d, bi, ru, B, R);
    ImGui::EndDisabled();
    props_format(d, src);
}

/* Edit > Clear Undo History...: the file keeps whatever an Undo could bring back, so only this lets a save shrink it */
static void forget_history_draw(void)
{
    if (!dlg_begin("Clear Undo History", 24.0f)) return;
    if (!g_proj) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    ImGui::Text("Clear %d undo step%s and save the project?", dp_undo_depth(g_proj), dp_undo_depth(g_proj) == 1 ? "" : "s");
    text_colored_wrapped(COL_WARN, "This can't be undone.");
    if (dlg_buttons("Clear and Save", true)) {
        dp_clear_history(g_proj);
        if (dp_save(g_proj)) dlg_fail("Save failed: %s", dp_error(g_proj));
        else { FILE *f = fopen(dp_path(g_proj), "rb"); long L = 0; if (f) { fseek(f, 0, SEEK_END); L = ftell(f); fclose(f); }
               set_status("Undo history cleared. The project file is %.1f MB.", L / 1048576.0); ImGui::CloseCurrentPopup(); }
        set_title();
    }
    ImGui::EndPopup();
}
/* Delete Unused Names...: every Sound name no event of the project fires; the .uax keeps a .bak */
static int  g_un_bank = -1; static uint32_t g_un_pkg; static char g_un_names[256][128]; static int g_un_n;
static void unused_names_begin(int bank_node, uint32_t pkg)
{
    g_un_bank = bank_index_of_node(bank_node); g_un_pkg = pkg;
    g_un_n = g_proj ? op_unused_names(g_proj, g_un_bank, pkg, g_un_names, 256, 0) : -1;
    if (g_un_n < 0) { set_status_err("%s", op_error()); return; }
    popup_request("Delete Unused Names");
}
static void unused_names_draw(void)
{
    if (!modal_wide("Delete Unused Names", 30.0f)) return;
    if (!g_proj || !M_bank(g_un_bank)) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    if (!g_un_n) ImGui::TextUnformatted("Every name in this package fires an event.");
    else {
        ImGui::Text("%d name%s in this package fire%s nothing in the project:", g_un_n, g_un_n == 1 ? "" : "s", g_un_n == 1 ? "s" : "");
        if (list_begin("##un", ImGui::GetTextLineHeightWithSpacing() * 10.0f, true)) {
            for (int i = 0; i < g_un_n; i++) ImGui::TextUnformatted(g_un_names[i]);
            ImGui::EndChild();
        }
        text_colored_wrapped(COL_WARN, "They are deleted from the .uax (only the package as it was before reDARE first changed it is kept, as .bak). A map that still uses one loses that sound. Restart UnrealEd afterwards.");
    }
    if (dlg_buttons(g_un_n ? "Delete Names" : "Close", true, g_un_n ? "Cancel" : NULL)) {
        if (!g_un_n) ImGui::CloseCurrentPopup();
        else {
            const int n = op_unused_names(g_proj, g_un_bank, g_un_pkg, g_un_names, 256, 1);
            if (n < 0) dlg_fail("%s", op_error());
            else { char msg[96]; snprintf(msg, sizeof msg, "%d unused name%s deleted.", n, n == 1 ? "" : "s"); edit_done(0, msg, g_un_bank, 0); ImGui::CloseCurrentPopup(); }
        }
    }
    ImGui::EndPopup();
}
/* the MIT notices must travel with the binary, and the release ships no license files beside it */
static const char LICENSES[] = R"LIC(reDARE

MIT License

Copyright (c) 2026 Joshhhuaaa

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.


Dear ImGui

The MIT License (MIT)

Copyright (c) 2014-2026 Omar Cornut

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.


imnodes

MIT License

Copyright (c) 2019 Johann Muszynski

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.


stb_vorbis

stb_vorbis by Sean Barrett is used under its public-domain option (the Unlicense).


SQLite

SQLite is in the public domain.)LIC";
/* Help: the keys, and what this is */
static void help_draw(void)
{
    if (dlg_begin("Keyboard Shortcuts", 26.0f)) {
        static const char *const K[][2] = {
            { "Ctrl+O", "Open" }, { "Ctrl+S", "Save" }, { "Ctrl+E", "Export" }, { "Ctrl+B", "Build All" }, { "Ctrl+Z", "Undo" }, { "Ctrl+Y", "Redo" },
            { "Space", "Play or stop the selection" }, { "Up / Down", "Previous / next row in the list" },
            { "Ctrl+Left / Right", "Previous / next row, playing it" },
            { "Ctrl+Up / Down", "Volume" }, { "Shift + Play", "Play at 0 dB, not the Sample's level" },
            { "Ctrl+= / Ctrl+-", "Zoom in / out" }, { "Ctrl+0", "Reset zoom" } };
        if (grid_begin("##keys")) {
            for (const auto &k : K) { grid_row(k[0]); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(k[1]); }
            grid_end();
        }
        if (dlg_buttons("Close", true, NULL)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (dlg_begin("About reDARE", 24.0f)) {
        ImGui::Text("reDARE  Version %s  (Build %s)", REDARE_VERSION, __DATE__);
        ImGui::TextUnformatted("Sound editor for Splinter Cell's DARE containers.");
        ImGui::Separator();
        ImGui::TextUnformatted("Copyright (c) 2026 Joshhhuaaa.");
        ImGui::Separator();
        ImGui::TextDisabled("Splinter Cell and Ubisoft are trademarks of Ubisoft Entertainment in the U.S.\n"
                            "and/or other countries. Unreal is a trademark of Epic Games, Inc.\n"
                            "reDARE is not affiliated with or endorsed by Ubisoft or Epic Games.");
        if (dlg_buttons("Close", true, NULL)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (dlg_begin("Licenses", 44.0f)) {
        if (list_begin("##lic", ImGui::GetTextLineHeightWithSpacing() * 24.0f, true)) ImGui::TextUnformatted(LICENSES);
        ImGui::EndChild();
        if (dlg_buttons("Close", true, NULL)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}
static void unsaved_draw(void)
{
    if (!dlg_begin("Unsaved Changes", 24.0f)) return;
    static bool failed;
    if (!g_proj) { g_unsaved_then = UNSAVED_NONE; ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    char d[1024], b[256]; path_split(dp_path(g_proj), d, sizeof d, b, sizeof b);
    ImGui::Text("Save changes to %s?", b);
    if (failed) { char e[400]; snprintf(e, sizeof e, "Save failed: %s", dp_error(g_proj)); text_colored_wrapped(COL_ERR, e); }
    ImGui::Separator();
    bool go = false;
    {   const ImGuiStyle &st = ImGui::GetStyle(); const float bw = ImGui::GetFontSize() * 6.0f;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImMax(0.0f, ImGui::GetContentRegionAvail().x - 3.0f * bw - 2.0f * st.ItemSpacing.x));
        if (ImGui::Button("Save", ImVec2(bw, 0.0f))) { doc_save(); go = !dp_dirty(g_proj); failed = !go; }
        ImGui::SameLine(); if (ImGui::Button("Don't Save", ImVec2(bw, 0.0f))) go = true;
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(bw, 0.0f)) || (ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
            failed = false; g_unsaved_then = UNSAVED_NONE; ImGui::CloseCurrentPopup(); } }
    if (go) {
        int then = g_unsaved_then; g_unsaved_then = UNSAVED_NONE; failed = false;
        ImGui::CloseCurrentPopup();
        g_unsaved_go = true;
        if (then == UNSAVED_OPEN) { snprintf(g_path, sizeof g_path, "%s", g_unsaved_path); open_tree(); }
        else if (then == UNSAVED_CLOSE) { close_tree(); g_status[0] = 0; }
        else if (then == UNSAVED_QUIT) g_quit = true;
        g_unsaved_go = false;
    }
    ImGui::EndPopup();
}
/* why Make Project is off, for its tooltip; NULL when it is on */
static const char *make_project_why(void)
{
    if (!g_tree) return "Open a container.";
    if (g_job_kind != JOB_NONE) return "An export is being checked.";
    DareNode r; if (m_get(0, &r) || r.kind != DN_ARCHIVE) return "Open a container file, not a folder.";
    if (g_game && !names_for(g_path)) return "Editing is for containers in this install's Sounds folder.";
    return can_make_project() ? NULL : "Only .SM and .LM containers become projects.";
}

/* a package's role, by its .uax stem: the dialogue of a map (S<bank>Voice), its ambiance themes
 * (<bank>Ambiance), or Special (package 0: footsteps, bullet hits) */
static bool pkg_is_voice(const DareNode &d)    { return d.name && strstr(d.name, "Voice") && d.name[0] == 'S'; }
static bool pkg_is_ambiance(const DareNode &d) { return d.name && strstr(d.name, "Ambiance"); }
static bool pkg_is_special(const DareNode &d)  { return d.pkg == 0; }

/* the selected Random / Switch / Sequence / Theme row n can be added to, or false: the tree's
 * selection, in n's bank, of a kind that takes n */
static bool pool_target(int n, const DareNode &d, DareNode &t)
{
    if (g_target < 0 || g_target == n || m_get(g_target, &t) || t.kind != DN_NODE || bank_node_of(g_target) != bank_node_of(n)) return false;
    if (proj_ct()) return (t.s3kind == NK_RANDOM || t.s3kind == NK_SWITCH || t.s3kind == NK_SEQUENCE || t.s3kind == NK_THEME) &&
                          (d.kind == DN_LEAF || d.kind == DN_NODE) && !(d.kind == DN_LEAF && d.codec_kind == DK_STREAM) &&
                          (t.s3kind != NK_THEME || (d.kind == DN_LEAF && d.etype == 1));
    return (d.kind == DN_LEAF || (d.kind == DN_NODE && d.s3kind == NK_SILENCE)) &&
           (t.s3kind == NK_RANDOM || t.s3kind == NK_SEQUENCE || (d.kind == DN_LEAF && (t.s3kind == NK_SWITCH || t.s3kind == NK_THEME)));
}

/* one menu for the tree and the table (and Tools): Create / Import / Replace / Remove / Modify on a
 * project, and what reads; the row it is for is the highlighted one */
static void context_menu_items(int n)
{
    DareNode d;
    if (m_get(n, &d)) return;

    if (d.kind == DN_LEAF) {
        bool playing = (n == g_pcm_node && redare_audio_playing());
        if (ImGui::MenuItem(playing ? "Stop" : "Play", "Space")) g_play_req = n;
        ImGui::Separator();
    }

    const bool busy = g_job_kind != JOB_NONE;
    const bool editable = d.kind == DN_BANK || d.kind == DN_GROUP || d.kind == DN_EVENT || d.kind == DN_NODE || d.kind == DN_LEAF;
    if (!g_proj && editable && g_tree) {
        /* an opened container is not edited: a project of it is */
        const char *why = make_project_why();
        if (ImGui::BeginMenu("Make Project", !why)) {
            if (ImGui::MenuItem("From Whole Container...")) { project_dialog(NULL); ImGui::EndMenu(); return; }
            if (d.kind == DN_BANK) {
                if (ImGui::MenuItem("From This Sound Map...")) { char k[64]; snprintf(k, sizeof k, "%s", d.name); project_dialog(k); ImGui::EndMenu(); return; }
                if (ImGui::MenuItem("From Several Sound Maps...")) { multibank_begin(n); ImGui::EndMenu(); return; }
            }
            ImGui::EndMenu();
        }
        if (why && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", why);
        ImGui::Separator();
    }

    if (g_proj && !busy && d.kind == DN_PROJECT) {
        if (ImGui::MenuItem("Create Sound Map...")) { g_nbp_name[0] = 0; popup_request("Add Sound Map"); return; }
        if (ImGui::MenuItem("Import Sound Map from Container...")) { addbank_begin(); return; }
        ImGui::Separator();
    }

    if (g_proj && !busy && editable) {
        const int B = bank_node_of(n), bi = bank_index_of_node(n);
        const bool ct = proj_ct();
        const bool play = d.kind == DN_EVENT && d.etype == DARE_EV_PLAY;
        const bool pool = d.kind == DN_NODE && (d.s3kind == NK_RANDOM || d.s3kind == NK_SWITCH || d.s3kind == NK_SEQUENCE);
        const bool sample = d.kind == DN_LEAF && d.etype == 1 && d.codec_kind != DK_STREAM;
        DareNode t; const bool to_pool = pool_target(n, d, t);
        /* every op rebuilds the node table, and d's strings live in the old one: return after */

        /* SC1 / PT: a package's sounds come from Import Sounds (a Sample and its Play), into the map's own packages */
        char pname[96]; group_label(&d, pname, sizeof pname);   /* a package's .uax name, without the Id */
        const bool own = d.kind == DN_GROUP && d.name && *d.name && M_bank(bi) && has_text(d.name, M_bank(bi)->name);
        const bool group_create = d.kind == DN_GROUP && (ct || own || pkg_is_voice(d) || pkg_is_ambiance(d));
        if ((d.kind == DN_BANK || group_create || d.kind == DN_NODE || d.kind == DN_LEAF || play) && ImGui::BeginMenu("Create")) {
            if (d.kind == DN_BANK && ct && M()->lm) { if (ImGui::MenuItem("Dialogue Lines...")) { voice_ct_begin(n); ImGui::EndMenu(); return; } }
            else if (d.kind == DN_BANK && ct) { if (ImGui::MenuItem("Ambient Area...")) { area_begin(n); ImGui::EndMenu(); return; }
                                                if (ImGui::MenuItem("Music...")) { music_begin(n); ImGui::EndMenu(); return; } }
            if (d.kind == DN_BANK && !ct) {
                /* a dialogue container's lines go into S<Map>_Voice, made with its first lines */
                if (M()->lm) { if (ImGui::MenuItem("Dialogue Lines from WAV...")) { dialogue_begin(n, NULL); ImGui::EndMenu(); return; } }
                else if (ImGui::MenuItem("Import Sounds...")) { import_sounds_begin(n, NULL); ImGui::EndMenu(); return; }
                if (ImGui::MenuItem("Existing Package...")) { pkgfromuax_begin(n); ImGui::EndMenu(); return; }
                if (ImGui::MenuItem("Stop Event...")) { stop_begin(n); ImGui::EndMenu(); return; }
                if (ImGui::MenuItem("Volume Cue...")) { cue_add_begin(n); ImGui::EndMenu(); return; }
                if (ImGui::MenuItem("Theme...")) { theme_open(n); ImGui::EndMenu(); return; }
            }
            if (d.kind == DN_GROUP) {
                if (ct && ImGui::MenuItem("Play Event...")) { pick_open(n); ImGui::EndMenu(); return; }
                if (!ct && pkg_is_voice(d) && ImGui::MenuItem("Dialogue Lines from WAV...")) { dialogue_begin(n, pname); ImGui::EndMenu(); return; }
                if (!ct && pkg_is_ambiance(d)) {
                    if (ImGui::MenuItem("Theme...")) { theme_open(B, pname); ImGui::EndMenu(); return; }
                    if (ImGui::MenuItem("Volume Cues for All Themes")) {
                        /* every Play_Theme_* event the bank plays: the cues the UAX names and the bank lacks */
                        DmBank *MB = M_bank(bi); int tot = 0, themes = 0; static uint32_t tid[256]; int nt = 0;
                        for (int k = 0; MB && k < MB->nev && nt < 256; k++) {
                            if (dm_rd(MB->ev[k].rec, 4) != 1) continue;
                            uint32_t id = dm_rd(MB->ev[k].rec, 0); const char *full = dp_event_name_hint(g_proj, id, MB->name); const char *dot = full ? strchr(full, '.') : NULL;
                            if (dot && !strncmp(dot + 1, "Play_Theme", 10)) tid[nt++] = id; }
                        const int d0 = dp_undo_depth(g_proj);
                        for (int k = 0; k < nt; k++) { int nc = op_add_theme_cues(g_proj, bi, tid[k], NULL, -1, 0); if (nc > 0) { tot += nc; themes++; } }
                        dp_merge(g_proj, dp_undo_depth(g_proj) - d0, "Theme volume cues");
                        char msg[200];
                        if (nt) snprintf(msg, sizeof msg, "%d volume cue%s added for %d theme%s.", tot, tot == 1 ? "" : "s", themes, themes == 1 ? "" : "s");
                        else    snprintf(msg, sizeof msg, "No Play_Theme event in this sound map.");
                        edit_done(0, msg, bi, 0);
                        ImGui::EndMenu(); return;
                    }
                }
                /* only into the map's own packages: a stock one is shared by every map */
                if (!ct && own) {
                    if (ImGui::MenuItem("Import Sounds...")) { import_sounds_begin(n, pname); ImGui::EndMenu(); return; }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Random..."))   { pool_new_begin(n, 10); ImGui::EndMenu(); return; }
                    if (ImGui::MenuItem("Switch..."))   { pool_new_begin(n, 8);  ImGui::EndMenu(); return; }
                    if (ImGui::MenuItem("Sequence...")) { pool_new_begin(n, 4);  ImGui::EndMenu(); return; }
                }
                if (ct && ImGui::MenuItem("Sample from WAV...")) { import_wav(n); ImGui::EndMenu(); return; }
            }
            if (!ct && (play || pool)) {
                if (ImGui::MenuItem("Sample from WAV...")) { import_wav_into(n); ImGui::EndMenu(); return; }
            }
            /* a Switch's or Sequence's "play nothing" step; a Random's silence is its dialog's */
            if (!ct && pool && d.s3kind != NK_RANDOM && ImGui::MenuItem("Silence (1 s)")) {
                const int d0 = dp_undo_depth(g_proj); uint32_t res = 0;
                g_dop_kind = d.kind; g_dop_node = n; g_dop_bi = bi; g_dop_id = d.id; g_dop_uid = res_uid_of(n);
                int rc = op_add_silence(g_proj, bi, d.pkg, 1u << 16, &res);
                if (rc) edit_done(rc, "", bi, 0); else { g_place_from = "silence"; dop_place(res, d0); }
                ImGui::EndMenu(); return;
            }
            if (play && ImGui::MenuItem("Stop Event...")) { stop_begin(B); g_st_tgt = ev_uid_of(n); ImGui::EndMenu(); return; }
            if (d.kind == DN_NODE || d.kind == DN_LEAF) {
                if (ImGui::MenuItem("Play Event...")) { pick_open(n); ImGui::EndMenu(); return; }
            }
            /* SC1 / PT make a pool from the package's Create menu */
            if (ct && sample) {
                if (ImGui::MenuItem("Random over This"))   { new_pool(n, 10); ImGui::EndMenu(); return; }
                if (ImGui::MenuItem("Switch over This"))   { new_pool(n, 8);  ImGui::EndMenu(); return; }
                if (ImGui::MenuItem("Sequence over This")) { new_pool(n, 4);  ImGui::EndMenu(); return; }
            }
            if (to_pool) {
                /* named: the highlight is on this row while the menu is open, not on the selected target */
                char tl[200], lbl[240]; res_title(g_target, &t, tl, sizeof tl);
                if (m_get(n, &d) || m_get(g_target, &t)) { ImGui::EndMenu(); return; }   /* res_title reads other rows */
                snprintf(lbl, sizeof lbl, "Add to %s", tl);
                if (ImGui::MenuItem(lbl)) {
                    const uint32_t pl = res_uid_of(g_target);
                    const uint32_t v = ct ? 0 : t.s3kind == NK_RANDOM ? 0x1000 : t.s3kind == NK_SWITCH ? (uint32_t)m_children(g_target, NULL, 0) : 0;
                    char msg[96]; snprintf(msg, sizeof msg, t.s3kind == NK_THEME ? "Part added." : "Added to the %s.", s3_kind_name(t.s3kind));
                    edit_done(op_elem_add(g_proj, bi, pl, res_uid_of(n), v), msg, bi, pl);
                    ImGui::EndMenu(); return;
                }
                if (!ct && t.s3kind == NK_THEME && d.codec_kind != DK_STREAM && ImGui::IsItemHovered()) ImGui::SetTooltip("A Theme part plays a MultiTrack.");
            }
            ImGui::EndMenu();
        }

        const bool streamed = !ct && ((d.kind == DN_NODE && d.s3kind == NK_THEME) || (d.kind == DN_LEAF && d.codec_kind == DK_STREAM));
        const bool line_wav = !ct && sample && d.source && strcmp(d.source, "-") && ls0_name(d.source);
        const bool pcm_wav = !ct && sample && d.inlined && !line_wav;
        /* a package is matched in another container by its number: the map's own (0x0095 ...) is in none,
         * so its rows take only their own audio from a WAV */
        const bool mine = !ct && d.kind != DN_BANK && d.kind != DN_GROUP && pkg_own(bi, d.pkg);
        const bool has_ir = d.kind == DN_BANK || (!ct && d.kind == DN_GROUP && !own) || (d.kind == DN_NODE && !mine) || sample || (!ct && play && !mine) || streamed;
        if (has_ir && ImGui::BeginMenu("Import / Replace")) {
            if (d.kind == DN_BANK) {
                if (ImGui::MenuItem("Events from Container...")) { donor_begin(n); ImGui::EndMenu(); return; }
                if (ImGui::MenuItem("Compare with Sound Map...")) { donor_begin_mode(n, 3); ImGui::EndMenu(); return; }
                if (!ct) {
                    ImGui::Separator();
                    if (ImGui::MenuItem("Replace Samples by Name...")) { donor_begin_mode(n, 1); ImGui::EndMenu(); return; }
                    if (ImGui::MenuItem("Replace Sound Map from Container...")) { donor_op_begin(DOP_REPLACE_BANK, n); ImGui::EndMenu(); return; }
                    if (ImGui::MenuItem("Stream Files...")) { entities_open(n); ImGui::EndMenu(); return; }
                }
            }
            /* a map's missing retail events come in with File > Sync from Map, by what it references */
            if (!ct && d.kind == DN_GROUP && !own && ImGui::MenuItem("Replace Package from Container...")) {
                g_donor_pkg = d.pkg; donor_begin_mode(B, 2); ImGui::EndMenu(); return; }
            if (streamed && ImGui::MenuItem("Relink to Stream File")) {
                const uint32_t ru = res_uid_of(n);
                char msg[300] = ""; int cnt = 0;
                int rc = op_relink_streams(g_proj, bi, ru, &cnt, msg, (int)sizeof msg);
                if (!rc && !cnt) set_status("%s", msg); else edit_done(rc, msg, bi, ru);
                ImGui::EndMenu(); return;
            }
            if (!ct && !mine && (pool || play)) {
                if (ImGui::MenuItem("Resource from Container...")) { donor_op_begin(DOP_IMPORT_RESOURCE, n); ImGui::EndMenu(); return; }
                if (ImGui::MenuItem("Sample from Container...")) { donor_op_begin(DOP_IMPORT_SAMPLE, n); ImGui::EndMenu(); return; }
            }
            if (!ct && !mine && play && ImGui::MenuItem("Replace Event from Container...")) { donor_op_begin(DOP_REPLACE_EVENT, n); ImGui::EndMenu(); return; }
            if (d.kind == DN_NODE && !mine && ImGui::MenuItem("Replace Resource from Container...")) { donor_op_begin(DOP_REPLACE_RESOURCE, n); ImGui::EndMenu(); return; }
            if (!ct && !mine && sample && d.inlined && ImGui::MenuItem("Replace from Container...")) { donor_op_begin(DOP_REPLACE_SAMPLE, n); ImGui::EndMenu(); return; }
            if (pcm_wav && ImGui::MenuItem("Replace Audio from WAV...")) {
                /* the Sample's audio only: its name, level and loop stay, so every Play of it is unchanged */
                char f[1024]; snprintf(f, sizeof f, "%s", g_out);
                if (redare_pick_file_filtered(f, (int)sizeof f, "Sound (16-bit mono PCM WAV)", "*.wav")) {
                    if (g_pcm_node == n) drop_clip();
                    const uint32_t ru = res_uid_of(n);
                    char msg[320]; snprintf(msg, sizeof msg, "Audio replaced with %s.", vi_base(f));
                    int rc = op_replace_sample_wav(g_proj, bi, ru, f);
                    edit_done(rc, msg, bi, rc ? 0 : ru);
                }
                ImGui::EndMenu(); return;
            }
            if (line_wav && ImGui::MenuItem("Replace Audio from WAV...")) {
                char f[1024]; snprintf(f, sizeof f, "%s", g_out);
                if (redare_pick_file_filtered(f, (int)sizeof f, "Dialogue recording (16-bit mono PCM WAV)", "*.wav")) {
                    const uint32_t ru = res_uid_of(n);
                    char msg[320]; snprintf(msg, sizeof msg, "Line replaced with %s.", vi_base(f));
                    int rc = op_set_voice_wav(g_proj, bi, ru, f, 0);
                    edit_done(rc, msg, bi, rc ? 0 : ru);
                }
                ImGui::EndMenu(); return;
            }
            if (ct && (d.kind == DN_NODE || sample) && ImGui::MenuItem("Move Audio into File...")) { move_begin(n); ImGui::EndMenu(); return; }
            if (ct && sample) {
                /* new audio in the Sample's own codec (an Ogg Sample takes a finished .ogg) */
                const DmRes *rr = res_of(n);
                bool da = M() && M()->dialect == DM_SCDA2X;
                uint32_t codec = rr ? dm_rd(rr->rec, da ? 0x48 : 0x50) : 99;
                bool ogg = !da && codec == 4, ok = da ? (codec <= 1 || codec == 3) : (codec <= 1 || codec == 3 || codec == 4);
                if (ImGui::MenuItem(ogg ? "Replace Audio from .ogg..." : "Replace Audio from WAV...", NULL, false, ok)) {
                    char f[1024]; snprintf(f, sizeof f, "%s", g_out);
                    if (redare_pick_file_filtered(f, (int)sizeof f, ogg ? "Ogg Vorbis (*.ogg)" : "WAV (16-bit PCM)", ogg ? "*.ogg" : "*.wav")) {
                        if (g_pcm_node == n) drop_clip();
                        char msg[300] = "";
                        const uint32_t ru = res_uid_of(n);
                        int rc = op_ct_replace_sample(g_proj, bi, ru, f, msg, (int)sizeof msg);
                        edit_done(rc, msg, bi, ru);
                    }
                    ImGui::EndMenu(); return;
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip(!ok ? "reDARE doesn't write this Sample's codec yet." : ogg ? "A finished .ogg with the same channel count." : "Encoded as %s; mono and stereo are converted.",
                                      da ? (codec == 0 ? "Xbox IMA" : codec == 1 ? "PCM" : "type-5") : (codec <= 1 ? "PCM" : "type-5"));
            }
            ImGui::EndMenu();
        }

        if (!ct && d.kind == DN_NODE && (d.s3kind == NK_RANDOM || d.s3kind == NK_SWITCH || d.s3kind == NK_SEQUENCE) && ImGui::MenuItem("Properties...")) {
            pool_begin(n, d.s3kind == NK_RANDOM ? 10 : d.s3kind == NK_SWITCH ? 8 : 4); return; }
        if (!ct && play) {
            /* a Play of a pool edits that pool from its own row too */
            int k[1]; DareNode c; const DareS3Kind pk = m_children(n, k, 1) == 1 && !m_get(k[0], &c) && c.kind == DN_NODE ? c.s3kind : NK_NONE;
            if (m_get(n, &d)) return;
            if (pk == NK_RANDOM || pk == NK_SWITCH || pk == NK_SEQUENCE) {
                if (ImGui::MenuItem(pk == NK_RANDOM ? "Random Properties..." : pk == NK_SWITCH ? "Switch Properties..." : "Sequence Properties...")) {
                    pool_begin(n, pk == NK_RANDOM ? 10 : pk == NK_SWITCH ? 8 : 4); return; }
            }
        }

        /* a package, Sample or resource has one way to go: Remove itself, no submenu */
        if (d.kind == DN_GROUP) {
            if (ImGui::MenuItem("Delete")) {
                int nev = 0, nres = 0, kept = 0;
                const uint32_t pk = d.pkg; const int d0 = dp_undo_depth(g_proj);
                int rc = op_remove_package(g_proj, bi, pk, &nev, &nres, &kept);
                if (!rc) { op_declare_package(g_proj, bi, pk, 0); dp_merge(g_proj, dp_undo_depth(g_proj) - d0, "Remove package"); }
                char msg[220]; snprintf(msg, sizeof msg, "Package deleted: %d event%s, %d resource%s.%s", nev, nev == 1 ? "" : "s", nres, nres == 1 ? "" : "s", kept ? " Some resources stay: other packages play them." : "");
                edit_done(rc, msg, bi, 0); return;
            }
            /* a map's own Ambiance package lives in its SM0 alone, so this project sees every event of it */
            if (!ct && !M()->lm && own && ImGui::MenuItem("Delete Unused Names...")) { unused_names_begin(B, d.pkg); return; }
        } else if (d.kind == DN_NODE || d.kind == DN_LEAF) {
            const char *what = d.kind == DN_NODE ? "Resource" : d.codec_kind == DK_STREAM ? "MultiTrack" : "Sample";
            if (ImGui::MenuItem("Delete")) { char msg[64]; snprintf(msg, sizeof msg, "%s deleted.", what); edit_done(op_delete_resource(g_proj, bi, res_uid_of(n)), msg, bi, 0); return; }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Only when nothing plays it.");
        } else if (ImGui::BeginMenu("Delete")) {
            if (d.kind == DN_BANK) {
                if (ImGui::MenuItem("Sound Map...")) { snprintf(g_rb_name, sizeof g_rb_name, "%s", d.name); popup_request("Delete Sound Map"); ImGui::EndMenu(); return; }
                if (!ct && ImGui::MenuItem("Events Also in Another Sound Map...")) { donor_begin_mode(n, 4); ImGui::EndMenu(); return; }
            } else if (d.kind == DN_EVENT) {
                uint32_t ev = ev_uid_of(n);
                if (ImGui::MenuItem("Event")) {
                    int nev = 0, nres = 0; int rc = op_remove_events(g_proj, bi, &ev, 1, 0, &nev, &nres);
                    char msg[160]; if (nev > 1) snprintf(msg, sizeof msg, "Event deleted, with %d Stop%s.", nev - 1, nev == 2 ? "" : "s"); else snprintf(msg, sizeof msg, "Event deleted.");
                    edit_done(rc, msg, bi, 0); ImGui::EndMenu(); return;
                }
                if (play && ImGui::MenuItem("Event and What Only It Plays")) {
                    int nev = 0, nres = 0; int rc = op_remove_events(g_proj, bi, &ev, 1, 1, &nev, &nres);
                    char msg[160]; snprintf(msg, sizeof msg, "%d event%s and %d resource%s deleted.", nev, nev == 1 ? "" : "s", nres, nres == 1 ? "" : "s");
                    edit_done(rc, msg, bi, 0); ImGui::EndMenu(); return;
                }
            }
            ImGui::EndMenu();
        }

        const bool voice = !ct && d.kind == DN_GROUP && pkg_is_voice(d), special = !ct && d.kind == DN_GROUP && pkg_is_special(d);
        /* one thing to modify: the item itself, no submenu. Assign Lipsync is a batch, under Tools */
        if (d.kind == DN_BANK) {
            if (ImGui::MenuItem("Rename...")) { rename_begin(n); return; }
        } else if (!ct && (play || (d.kind == DN_NODE && d.s3kind == NK_THEME)) && theme_play_of(n)) {
            if (ImGui::MenuItem("Edit Theme...")) { theme_edit_open(n); return; }
        } else if ((voice || special) && ImGui::BeginMenu("Modify")) {
            if (voice) {
                if (ImGui::MenuItem("Name Lines from Lipsync...")) {
                    /* paired by the shipped lipsync durations, not position: one absent line would shift every conversation after it */
                    char dir[1024]; snprintf(dir, sizeof dir, "%s", g_lipsync_dir[0] ? g_lipsync_dir : g_out);
                    if (redare_pick_folder(dir, (int)sizeof dir)) {
                        snprintf(g_lipsync_dir, sizeof g_lipsync_dir, "%s", dir);
                        int tot = 0, ch = 0;
                        int rc = op_retag_voice_from_lipsync(g_proj, bi, dir, 0, &tot, &ch);
                        char msg[200];
                        if (!ch) snprintf(msg, sizeof msg, "All %d lines already have the right names.", tot);
                        else     snprintf(msg, sizeof msg, "%d of %d lines renamed.", ch, tot);
                        edit_done(rc, msg, bi, 0);
                    }
                    ImGui::EndMenu(); return;
                }
                if (ImGui::MenuItem("Reset Voice Line Names", NULL, false, op_retag_count(g_proj, bi, "voice") > 0)) { edit_done(op_retag(g_proj, bi, "voice", NULL, 0), "Voice line names reset.", bi, 0); ImGui::EndMenu(); return; }
            }
            if (special) {
                if (ImGui::MenuItem("Surfaces...")) { surfaces_begin(B); ImGui::EndMenu(); return; }
                if (ImGui::MenuItem("Route Surface Sounds to Level Code")) {
                    /* the engine plays whatever id Special.Play_Switch_FisherMove<code> carries; a donor-built bank keeps the
                     * donor's ids, so footsteps go mute */
                    int nroute = 0;
                    int rc = op_retag_surface(g_proj, bi, &nroute);
                    char msg[200];
                    if (!nroute) snprintf(msg, sizeof msg, "Surface sounds already use this level code.");
                    else         snprintf(msg, sizeof msg, "%d surface switch%s routed to the level code.", nroute, nroute == 1 ? "" : "es");
                    edit_done(rc, msg, bi, 0);
                    ImGui::EndMenu(); return;
                }
                if (ImGui::MenuItem("Reset Surface Routing", NULL, false, op_retag_count(g_proj, bi, "surface") > 0)) { edit_done(op_retag(g_proj, bi, "surface", NULL, 0), "Surface routing reset.", bi, 0); ImGui::EndMenu(); return; }
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
    }

    if (g_tree) {
        if (ImGui::MenuItem("Extract", NULL, false, g_out[0] != 0)) queue_extract(n, NULL);
        if (ImGui::MenuItem("Extract To...")) extract_to(n);
    }
    if (d.kind == DN_LEAF || d.kind == DN_NODE || d.kind == DN_EVENT) {
        char buf[32]; snprintf(buf, sizeof buf, "0x%08x", d.id);
        if (ImGui::MenuItem("Copy Id")) ImGui::SetClipboardText(buf);
    }
    if (ImGui::MenuItem("Copy Name")) {
        char gl[96]; group_label(&d, gl, sizeof gl);
        ImGui::SetClipboardText(d.kind == DN_LEAF && d.file && strcmp(d.file, "-") ? d.file : d.kind == DN_GROUP ? gl : (d.name && *d.name) ? d.name : "-");
    }
    if (d.kind == DN_LEAF && d.source && strcmp(d.source, "-"))
        if (ImGui::MenuItem("Copy Source")) ImGui::SetClipboardText(d.source);
}

/* the engine's resource type names */
static const char *s3_kind_name(DareS3Kind k)
{
    switch (k) {
    case NK_RANDOM:    return "Random";
    case NK_SWITCH:    return "Switch";
    case NK_THEME:     return "Theme";
    case NK_SEQUENCE:  return "Sequence";
    case NK_STREAMREF: return "MultiTrack";
    case NK_ROUTER:    return "MultiLayer";
    case NK_SILENCE:   return "Silence";
    default:           return "Sample";
    }
}

/* a resource whose type the dialect's profile does not name: its raw type number */
static void node_label(const DareNode *d, char *out, int cap)
{
    if (d->s3kind == NK_SILENCE)   snprintf(out, cap, "Silence %.2fs", (double)d->silence / 65536.0);
    else if (d->s3kind != NK_NONE) snprintf(out, cap, "%s", s3_kind_name(d->s3kind));
    else                           snprintf(out, cap, "type %u", d->etype);
}

/* an event name as shown under its own package: "Gun.Play_X" -> "Play_X" */
static const char *event_short(const char *nm)
{
    if (!nm || !*nm || !strcmp(nm, "-")) return NULL;
    const char *dot = strchr(nm, '.');
    return dot && dot[1] ? dot + 1 : nm;
}


/* Chaos Theory, whether opened as a project or as a file */
/* Double Agent v2 (Xbox) shares it: its Core.u declares the same ESurfaceType, and its Sam_Move /
 * Npc_Move switch on the same five cases over three sets */
static bool ct_open(void) { return (g_proj && M() && M()->dialect != DM_SC1) || (g_tree && (strstr(m_game(), "Chaos Theory") || strstr(m_game(), "Double Agent (Xbox)"))); }

/* Chaos Theory's Sam_Move / Npc_Move cases: 0 sneak, 1 and 2 one walk set, 3 and 4 one run set */
static const char *tier_name(uint32_t c)
{
    if (ct_open()) switch (c) { case 0: return "sneak"; case 1: return "walk"; case 2: return "walk (case 2)";
                                case 3: return "run"; case 4: return "run (case 4)"; default: return NULL; }
    /* switch 1: 1-4 by crouch and speed (< 0.65 walks), 6 / 7 landing hi / quiet, 8 a death, fall, trip or
     * carried body; 0 the default */
    switch (c) { case 0: return "Pivot"; case 1: return "Crouch Walk"; case 2: return "Walk"; case 3: return "Crouch Run";
                 case 4: return "Run"; case 6: return "Land"; case 7: return "Quiet Land"; case 8: return "Body Fall"; }
    return NULL;
}
static const char *surface_name(uint32_t c)
{
    /* SC1's Core.Object.ESurfaceType, SURFACE_ dropped, all 26 */
    static const char *n[26] = { "Generic", "Carpet", "RoofCanevas", "SnowPowder", "Grass", "ConcreteHard",
        "ConcreteDirt", "WoodHard", "WoodBoomy", "RoofTile", "Conveyor", "Scaffolding", "WaterPuddle", "Snow",
        "MetalHard", "DeepWater", "MetalReverb", "MetalSheet", "MediumWater", "BreakingGlass", "Gravel", "Sand",
        "FenceMetal", "Bush", "FenceVine", "None" };
    /* Chaos Theory's own ESurfaceType, read from its Core.u (Core.Object.ESurfaceType): the SC1
     * list with Conveyor gone, Bush and FenceVine moved, and eight more at the end */
    static const char *ct[30] = { "Generic", "Carpet", "RoofCanevas", "SnowPowder", "Grass", "ConcreteHard",
        "ConcreteDirt", "WoodHard", "WoodBoomy", "RoofTile", "Scaffolding", "WaterPuddle", "Snow", "MetalHard",
        "MetalReverb", "MetalSheet", "MediumWater", "BreakingGlass", "Gravel", "Sand", "FenceMetal", "FenceVine",
        "Mud", "PlasticSheet", "BubbleWrap", "Human", "None", "Plastic", "SandBag", "Plant" };
    if (ct_open()) return c < 30 ? ct[c] : NULL;
    return c < 26 ? n[c] : NULL;
}

/* a resource's plaintext name: the stem its Samples share; cached per node, as a Move Switch reaches hundreds */
static ImGuiStorage g_stemcache; static ImVector<char*> g_stemstr;
static void stem_cache_clear(void) { for (int i = 0; i < g_stemstr.Size; i++) free(g_stemstr[i]); g_stemstr.clear(); g_stemcache.Clear(); }
static const char *content_name(int n)
{
    int slot = g_stemcache.GetInt((ImGuiID)n + 1, 0);
    if (slot) return g_stemstr[slot - 1];
    char out[96] = "";
    int cnt = m_leaves(n, NULL, 0);
    if (cnt > 0) {
        ImVector<int> lv; lv.resize(cnt); m_leaves(n, lv.Data, cnt);
        char stems[4][48]; int ns = 0; bool many = false;
        for (int i = 0; i < cnt && !many; i++) {
            DareNode x; if (m_get(lv[i], &x) || !x.file || !*x.file || !strcmp(x.file, "-")) continue;
            char st[48]; snprintf(st, sizeof st, "%s", x.file);
            char *dot = strrchr(st, '.'); if (dot) *dot = 0;
            char *us = strrchr(st, '_');
            if (us && us[1]) { bool dig = true; for (const char *c = us + 1; *c; c++) if (*c < '0' || *c > '9') dig = false; if (dig) *us = 0; }
            bool have = false; for (int k = 0; k < ns; k++) if (!strcmp(stems[k], st)) have = true;
            if (have) continue;
            if (ns == 3) { many = true; break; }
            snprintf(stems[ns++], 48, "%s", st);
        }
        if (!many) for (int k = 0; k < ns; k++) { size_t L = strlen(out); snprintf(out + L, sizeof out - L, "%s%s", k ? " / " : "", stems[k]); }
    }
    g_stemstr.push_back(strdup(out));
    g_stemcache.SetInt((ImGuiID)n + 1, g_stemstr.Size);
    return g_stemstr.back();
}

/* where a row sits: what holds it and with what element value */
struct RowCtx {
    int      parent_kind;   /* DareNodeKind of the row above */
    DareS3Kind parent_s3;   /* when that is a resource holding elements */
    uint32_t value;         /* this row's element value in it, 0xFFFFFFFF if none */
    bool     tiers;         /* the parent is a Special Move Switch: its cases are movement tiers */
    bool     surfaces;      /* the parent is a Switch inside one: its cases are ESurfaceType */
    bool     in_move;       /* somewhere under a Special Move Switch */
};

/* the element's role in its parent ("35%", "pivot", "case 2", "3.75 s"); named: it can stand in for the
 * Sample stem */
static void role_text(const RowCtx &c, char *out, int cap, bool *named)
{
    out[0] = 0; *named = false;
    if (c.parent_kind != DN_NODE || c.value == 0xFFFFFFFFu) return;
    switch (c.parent_s3) {
    case NK_RANDOM:   snprintf(out, cap, "%.0f%%", (double)c.value * 100.0 / 65536.0); break;
    case NK_SWITCH: {
        const char *nm = c.tiers ? tier_name(c.value) : c.surfaces ? surface_name(c.value) : NULL;
        if (nm) { snprintf(out, cap, "%s", nm); *named = true; } else snprintf(out, cap, "case %u", c.value);
        break; }
    case NK_SEQUENCE: snprintf(out, cap, "step %u", c.value); break;
    case NK_THEME:    snprintf(out, cap, "%.2f s", (double)c.value / 65536.0); break;
    case NK_ROUTER:   snprintf(out, cap, "layer"); break;
    default: break;
    }
}

/* an event row: its name. A Stop or StopGo says what it acts on only when that lives in another
 * bank -- inside one bank the names already pair up (Stop_X sits beside Play_X) */
static void event_label(const DareNode *d, char *out, int cap, char *note, int ncap)
{
    const char *nm = event_short(d->name);
    snprintf(out, cap, "%s", nm ? nm : "-");
    note[0] = 0;
    if ((d->etype == DARE_EV_STOP || d->etype == DARE_EV_STOPGO) && (d->ev_xstop || d->ev_xgo)) {
        int L = 0;
        if (d->ev_xstop) L += snprintf(note + L, ncap - L, "stops %s in the Map Fix", d->ev_stop ? event_short(d->ev_stop) : "?");
        if (d->etype == DARE_EV_STOPGO && d->ev_xgo) snprintf(note + L, ncap - L, "%sstarts %s in the Map Fix", L ? ", then " : "", d->ev_go ? event_short(d->ev_go) : "?");
    }
}

/* a resource row: "Type name", and its role apart (drawn dimmed after it, row_draw). A role
 * that names the resource (a tier, a surface) takes the place of its Sample stem. */
static void resource_label(int n, const DareNode *d, const RowCtx &c, char *out, int cap, char *role, int rcap)
{
    bool named; role_text(c, role, rcap, &named);
    if (d->kind == DN_LEAF) {
        const char *f = (d->file && *d->file && strcmp(d->file, "-")) ? d->file : NULL;
        snprintf(out, cap, "%s %s", d->codec_kind == DK_STREAM ? "MultiTrack" : "Sample", f ? f : "");
    } else {
        char kind[32]; node_label(d, kind, sizeof kind);
        const char *cn = (named || d->s3kind == NK_SILENCE) ? "" : content_name(n);
        snprintf(out, cap, "%s%s%s", kind, *cn ? " " : "", cn);
    }
}

/* a row as the tree shows it: a package by its .uax name, without the Id the core adds to it */
static void group_label(const DareNode *d, char *out, int cap)
{
    snprintf(out, cap, "%s", d->name ? d->name : "-");
    char *id = d->kind == DN_GROUP ? strstr(out, " (0x") : NULL;
    if (id && strchr(id, ')') && !strchr(id, ')')[1]) *id = 0;
}
/* the project's own row: "Project MAPS.SM0", from <dir>/MAPS.SM0.redare */
static void project_title(const char *path, char *out, int cap)
{
    char t[1600]; snprintf(t, sizeof t, "%s", path ? path : "");
    char *b = t + strlen(t); while (b > t && b[-1] != '/' && b[-1] != '\\') b--;
    size_t L = strlen(b); if (L > 7 && !strcasecmp(b + L - 7, ".redare")) b[L - 7] = 0;
    snprintf(out, cap, "Project %s", *b ? b : "-");
}
/* a resource as the dialogs, menus and properties name it: its tree label without the role */
static void res_title(int n, const DareNode *d, char *out, int cap)
{
    const RowCtx none{ -1, NK_NONE, 0xFFFFFFFFu, false, false, false };
    char role[64]; resource_label(n, d, none, out, cap, role, sizeof role);
}

static ImVector<uint32_t> g_valbuf;
static int m_child_values(int n, uint32_t *out, int cap) { return g_view ? dv_child_values(g_view, n, out, cap) : dare_tree_child_values(g_tree, n, out, cap); }

static void draw_node(int n, const RowCtx &ctx = RowCtx{ -1, NK_NONE, 0xFFFFFFFFu, false, false, false })
{
    DareNode d;
    if (m_get(n, &d)) return;
    ImGuiTreeNodeFlags f = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
    if (n == 0) f |= ImGuiTreeNodeFlags_DefaultOpen;   /* never a nested archive: that parses it */
    if (g_ctx_up[2] ? n == g_ctx : n == g_scope) f |= ImGuiTreeNodeFlags_Selected;
    /* a resource with no elements (a MultiTrack, a Silence) and an event that plays nothing
     * (a Stop) have nothing to open; asking here parses nothing, the bank is already expanded */
    bool leafy = d.kind == DN_LEAF || ((d.kind == DN_NODE || d.kind == DN_EVENT) && m_children(n, NULL, 0) <= 0);
    if (leafy) f |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;

    /* the click state is read off the tree row itself, before any dimmed text is drawn beside it */
    bool open, lclick = false, rclick = false;
    auto took = [&]() { lclick = ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen(); rclick = ImGui::IsItemClicked(ImGuiMouseButton_Right); };
    if (d.kind == DN_BANK && d.resources) {
        open = ImGui::TreeNodeEx((void*)(intptr_t)n, f, "%s  (%u)", d.name, d.resources); took();
    } else if (d.kind == DN_EVENT) {
        char lbl[200], note[260]; event_label(&d, lbl, sizeof lbl, note, sizeof note);
        open = ImGui::TreeNodeEx((void*)(intptr_t)n, f, "%s", lbl); took();
        if (note[0]) { ImGui::SameLine(); ImGui::TextDisabled("%s", note); }
    } else if (d.kind == DN_NODE || d.kind == DN_LEAF) {
        char lbl[320], role[64]; resource_label(n, &d, ctx, lbl, sizeof lbl, role, sizeof role);
        if (d.unreached) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        open = ImGui::TreeNodeEx((void*)(intptr_t)n, f, "%s", lbl); took();
        if (d.unreached) ImGui::PopStyleColor();
        bool hov = ImGui::IsItemHovered();
        if (role[0] || d.unreached) {
            ImGui::SameLine(); ImGui::TextDisabled("%s%s%s%s", role[0] ? "[" : "", role, role[0] ? "]" : "", d.unreached ? (role[0] ? "  unreached" : "unreached") : "");
            hov = hov || ImGui::IsItemHovered();
        }
        if (d.unreached && hov) ImGui::SetTooltip("No event plays this.");
    } else if (d.kind == DN_PROJECT) {
        char t[300]; project_title(d.name, t, sizeof t);
        open = ImGui::TreeNodeEx((void*)(intptr_t)n, f, "%s", t); took();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", d.name);
    } else {
        char gl[200]; group_label(&d, gl, sizeof gl);
        open = ImGui::TreeNodeEx((void*)(intptr_t)n, f, "%s", gl); took();
    }
    if (lclick) set_scope(n);
    if (rclick) { g_ctx = n; g_ctx_open = 2; }

    if (open && !leafy) {
        /* one shared buffer instead of a per-node allocation every frame: a child's own recursion
         * appends above `base` and truncates back to it, so this slice stays valid */
        int cnt = m_children(n, NULL, 0);
        if (cnt > 0) {
            int base = g_kidbuf.Size;
            g_kidbuf.resize(base + cnt); g_valbuf.resize(base + cnt);
            m_children(n, g_kidbuf.Data + base, cnt);
            m_child_values(n, g_valbuf.Data + base, cnt);
            /* a Special Move Switch's resource switches on the movement tier and a Switch below it on ESurfaceType;
             * BulletHit's Switch counts materials its own way */
            bool move_top = d.kind == DN_NODE && d.s3kind == NK_SWITCH && d.pkg == 0 && ctx.parent_kind == DN_EVENT && d.name && strstr(d.name, "Move");
            bool surf = ctx.in_move && d.kind == DN_NODE && d.s3kind == NK_SWITCH;
            /* Chaos Theory: every other SCX_Special Switch an event plays (Land, Pivot, Jump, BodyFall,
             * BulletHit) switches on the ESurfaceType under foot or bullet */
            if (!move_top && ct_open() && d.kind == DN_NODE && d.s3kind == NK_SWITCH && d.pkg == 0 && ctx.parent_kind == DN_EVENT) surf = true;
            for (int i = 0; i < cnt; i++) {
                RowCtx c{ (int)d.kind, d.s3kind, g_valbuf[base + i], move_top, surf, ctx.in_move || move_top };
                draw_node(g_kidbuf[base + i], c);
            }
            g_kidbuf.resize(base); g_valbuf.resize(base);
        }
        ImGui::TreePop();
    }
}

static const char *kind_name(DareCodecKind k)
{
    switch (k) {
    case DK_PCM:      return "PCM";
    case DK_UBI_V:    return "type-5";
    case DK_ADPCM8:   return "codec-8";
    case DK_XBOX_IMA: return "Xbox IMA";
    case DK_VORBIS:   return "Vorbis";
    case DK_XMA1:     return "XMA";
    case DK_XMA2:     return "XMA2";
    case DK_ATRAC3:   return "ATRAC3";
    case DK_PSADPCM:  return "PS ADPCM";
    case DK_DSP:      return "DSP ADPCM";
    case DK_CWAV:     return "CWAV";
    case DK_STREAM:   return "Stream";
    default:          return "-";
    }
}


static int bank_of_node(int n)
{
    DareNode d;
    while (n >= 0 && !m_get(n, &d) && d.kind != DN_BANK)
        n = m_parent(n);
    return n;
}

/* every DN_NODE under a package, nested ones included; bounded because nodes can reference
 * each other */
static void map_nodes(int n, int nrec, int depth)
{
    if (depth > 16) return;
    int cnt = m_children(n, NULL, 0);
    if (cnt <= 0) return;
    ImVector<int> k; k.resize(cnt);
    m_children(n, k.Data, cnt);
    for (int i = 0; i < cnt; i++) {
        DareNode d;
        if (m_get(k[i], &d) || d.kind != DN_NODE) continue;
        if ((int)d.rec < nrec && g_recnode[d.rec] < 0) { g_recnode[d.rec] = k[i]; map_nodes(k[i], nrec, depth + 1); }
    }
}

/* §3 and the record maps, rebuilt only when the scoped bank changes */
static void s3_load(int bank)
{
    if (bank == g_s3_bank) return;
    dare_s3_free(&g_s3);
    g_s3_bank = bank; g_recs3.clear(); g_recleaf.clear(); g_recnode.clear();
    g_groot = -1; g_gn.clear(); g_gl.clear();
    DareNode b;
    if (bank < 0 || m_get(bank, &b) || b.kind != DN_BANK) return;
    if (m_s3(bank, &g_s3)) return;
    int nrec = (int)b.resources;
    g_recs3.resize(nrec); g_recleaf.resize(nrec); g_recnode.resize(nrec);
    for (int i = 0; i < nrec; i++) { g_recs3[i] = -1; g_recleaf[i] = -1; g_recnode[i] = -1; }
    /* a silence has no §3 node, so the tree is the only place its length lives */
    ImVector<int> kids;
    int nk = m_children(bank, NULL, 0);
    kids.resize(nk > 0 ? nk : 0);
    if (nk > 0) m_children(bank, kids.Data, nk);
    for (int g = 0; g < kids.Size; g++) map_nodes(kids[g], nrec, 0);
    for (int i = 0; i < g_s3.nnode; i++)
        if ((int)g_s3.node[i].rec < nrec) g_recs3[g_s3.node[i].rec] = i;
    ImVector<int> leaves;
    collect(bank, leaves);
    for (int i = 0; i < leaves.Size; i++) {
        DareNode d;
        if (!m_get(leaves[i], &d) && (int)d.rec < nrec) g_recleaf[d.rec] = leaves[i];
    }
}

static int gn_find(int rec)
{
    for (int i = 0; i < g_gn.Size; i++) if (g_gn[i].rec == rec) return i;
    return -1;
}
static int gn_push(int rec, int depth)
{
    int i = gn_find(rec);
    if (i >= 0) return i;
    if (g_gn.Size >= GCAP) return -1;
    GNode g;
    g.rec = rec; g.depth = depth;
    g.s3i  = (rec >= 0 && rec < g_recs3.Size)   ? g_recs3[rec]   : -1;
    g.leaf = (rec >= 0 && rec < g_recleaf.Size) ? g_recleaf[rec] : -1;
    g.node = (rec >= 0 && rec < g_recnode.Size) ? g_recnode[rec] : -1;
    g_gn.push_back(g);
    return g_gn.Size - 1;
}

/* everything the root reaches, plus the nodes that reach it -- "what does this event play" and
 * "who fires it" are the two questions the list pane cannot answer */
static void build_closure(int root)
{
    g_gn.clear(); g_gl.clear(); g_gclip = 0; g_glayout = true; g_groot = root;
    if (root < 0 || !g_s3.nnode) return;
    for (int i = 0; i < g_s3.nnode; i++) {
        const DareS3Node *e = &g_s3.node[i];
        for (int k = 0; k < e->members; k++)
            if ((int)g_s3.mem[e->member0 + k].target == root) { gn_push((int)e->rec, -1); break; }
    }
    if (gn_push(root, 0) < 0) return;
    for (int cur = 0; cur < g_gn.Size; cur++) {
        int s3i = g_gn[cur].s3i, depth = g_gn[cur].depth;
        /* a referrer is drawn, never expanded: expanding redraws a 16-segment theme's whole tree once per segment */
        if (s3i < 0 || depth < 0) continue;
        const DareS3Node *e = &g_s3.node[s3i];
        for (int k = 0; k < e->members; k++) {
            if (k >= GPINS) { g_gclip += e->members - k; break; }
            int to = gn_push((int)g_s3.mem[e->member0 + k].target, depth + 1);
            if (to < 0) { g_gclip += e->members - k; break; }
            GLink L; L.from = cur; L.k = k; L.to = to;
            g_gl.push_back(L);
        }
    }
    /* a referrer drawn above the root gets its own column, and the root keeps column 0 */
    for (int i = 0; i < g_gn.Size; i++) if (g_gn[i].depth < 0) {
        int s3i = g_gn[i].s3i;
        if (s3i < 0) continue;
        const DareS3Node *e = &g_s3.node[s3i];
        for (int k = 0; k < e->members && k < GPINS; k++)
            if ((int)g_s3.mem[e->member0 + k].target == root) {
                GLink L; L.from = i; L.k = k; L.to = gn_find(root);
                if (L.to >= 0) g_gl.push_back(L);
                break;
            }
    }
}

/* Random probabilities are 16.16 and sum to 0x10000 over the node, so a percentage is the honest
 * reading of the pin; every other kind's value column means something else entirely */
static void pin_label(const DareS3Node *e, const DareS3Member *m, char *out, int cap)
{
    switch (e->kind) {
    case NK_RANDOM:   snprintf(out, cap, "%5.1f%%", (double)m->value * 100.0 / 65536.0); break;
    case NK_SWITCH:   snprintf(out, cap, "case %u", m->value); break;
    /* a THEME member's duration is frames * 65536 / 36000, a 36 kHz tick count */
    case NK_THEME:    snprintf(out, cap, "%u fr", (unsigned)(((uint64_t)m->value * 36000u) >> 16)); break;
    case NK_SEQUENCE: snprintf(out, cap, "step %u", m->value); break;
    case NK_ROUTER:   snprintf(out, cap, "layer"); break;
    default:          snprintf(out, cap, "%u", m->value); break;
    }
}

static void layout_closure(void)
{
    int col[GCAP], mind = 0;
    for (int i = 0; i < g_gn.Size; i++) if (g_gn[i].depth < mind) mind = g_gn[i].depth;
    for (int i = 0; i < GCAP; i++) col[i] = 0;
    for (int i = 0; i < g_gn.Size; i++) {
        int c = g_gn[i].depth - mind;
        if (c < 0 || c >= GCAP) c = 0;
        ImNodes::SetNodeGridSpacePos(i, ImVec2(40.0f + (float)c * 300.0f, 40.0f + (float)col[c] * 90.0f));
        col[c]++;
    }
}

static void draw_nodes(void)
{
    int bank = bank_of_node(g_target >= 0 ? g_target : g_scope);
    s3_load(bank);
    if (g_s3_bank < 0 || !g_s3.nnode) {
        ImGui::TextDisabled(g_s3_bank < 0 ? "Select a sound map." : "No Randoms, Switches, Sequences or Themes in this sound map.");
        return;
    }
    /* follow the selection when it names a record in this bank, else start somewhere */
    int want = g_groot;
    DareNode d;
    if (g_target >= 0 && !m_get(g_target, &d) && (d.kind == DN_LEAF || d.kind == DN_NODE) &&
        bank_of_node(g_target) == bank)
        want = (int)d.rec;
    else if (g_target >= 0 && !m_get(g_target, &d) && d.kind == DN_EVENT) {
        int k[1]; DareNode r;
        if (m_children(g_target, k, 1) == 1 && !m_get(k[0], &r)) want = (int)r.rec;
    }
    if (want < 0) want = (int)g_s3.node[0].rec;
    if (want != g_groot) build_closure(want);
    if (!g_gn.Size) { ImGui::TextDisabled("Nothing plays this."); return; }

    ImGui::Text("%d resource%s, %d link%s", g_gn.Size, g_gn.Size == 1 ? "" : "s", g_gl.Size, g_gl.Size == 1 ? "" : "s");
    if (g_gclip) {
        ImGui::SameLine();
        /* imnodes has no clipping, so a closure that would blow ImGui's 16-bit vertex index is
         * cut and says so rather than silently drawing a subset */
        ImGui::TextDisabled("(%d more not drawn)", g_gclip);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Double-click a resource to center the graph on it.");
    }
    ImNodes::BeginNodeEditor();
    for (int i = 0; i < g_gn.Size; i++) {
        const GNode &g = g_gn[i];
        const DareS3Node *e = g.s3i >= 0 ? &g_s3.node[g.s3i] : NULL;
        ImNodes::BeginNode(i);
        ImNodes::BeginNodeTitleBar();
        DareNode tn;
        if (e && e->kind != NK_STREAMREF) ImGui::TextUnformatted(s3_kind_name(e->kind));
        else if (g.leaf >= 0)              ImGui::TextUnformatted(e ? "MultiTrack" : "Sample");
        else if (g.node >= 0 && !m_get(g.node, &tn)) {
            char kind[24]; node_label(&tn, kind, sizeof kind);
            ImGui::TextUnformatted(kind);
        } else                             ImGui::TextUnformatted("Resource");
        ImNodes::EndNodeTitleBar();

        ImNodes::BeginInputAttribute(i * GATTR);
        DareNode ln;
        if (g.leaf >= 0 && !m_get(g.leaf, &ln))
            ImGui::Text("%s  %u Hz  %.2f s", (ln.file && *ln.file && strcmp(ln.file, "-")) ? ln.file : (ln.name ? ln.name : "-"), ln.rate, ln.rate ? (double)ln.frames / ln.rate : 0.0);
        else if (e)
            ImGui::TextUnformatted((e->name && *e->name) ? e->name : "-");
        else if (g.node >= 0 && !m_get(g.node, &tn))
            ImGui::TextUnformatted((tn.name && *tn.name) ? tn.name : "-");
        else
            ImGui::TextDisabled("In another sound map");
        ImNodes::EndInputAttribute();

        if (e) for (int k = 0; k < e->members && k < GPINS; k++) {
            const DareS3Member *m = &g_s3.mem[e->member0 + k];
            char lb[32]; pin_label(e, m, lb, sizeof lb);
            ImNodes::BeginOutputAttribute(i * GATTR + 1 + k);
            ImGui::TextUnformatted(lb);
            ImNodes::EndOutputAttribute();
        }
        ImNodes::EndNode();
    }
    for (int i = 0; i < g_gl.Size; i++)
        ImNodes::Link(i, g_gl[i].from * GATTR + 1 + g_gl[i].k, g_gl[i].to * GATTR);
    if (g_glayout) { layout_closure(); g_glayout = false; }
    ImNodes::EndNodeEditor();

    /* double-click re-roots the closure; on a sound it auditions, which the transport already
     * does for a table row */
    int hov = -1;
    if (ImNodes::IsNodeHovered(&hov) && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
        hov >= 0 && hov < g_gn.Size) {
        if (g_gn[hov].leaf >= 0) g_play_req = g_gn[hov].leaf;
        else build_closure(g_gn[hov].rec);
    }
}

static void draw_table(void)
{
    /* ScrollX: dragging an edge moves every column to its right instead of trading width with the neighbor */
    /* the columns a browser shows by default; the rest are one right-click on the header away.
     * Tristate: with no column sorted the rows keep the container's own order. */
    const ImGuiTableFlags tf = ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX | ImGuiTableFlags_RowBg |
                               ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable |
                               ImGuiTableFlags_Reorderable | ImGuiTableFlags_SizingFixedFit |
                               ImGuiTableFlags_Sortable | ImGuiTableFlags_SortTristate | ImGuiTableFlags_Hideable;
    const ImGuiTableColumnFlags hid = ImGuiTableColumnFlags_DefaultHide;
    /* the event first: it is what a map's actors and scripts name; a new id, so no saved layout of the old order applies */
    if (!ImGui::BeginTable("samples", 13, tf)) return;
    ImGui::TableSetupScrollFreeze(1, 1);
    ImGui::TableSetupColumn("Event",     ImGuiTableColumnFlags_NoHide | ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 16.0f, COL_EVENT);
    ImGui::TableSetupColumn("Name",      ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 12.0f, COL_NAME);
    ImGui::TableSetupColumn("Type",      0,   0.0f, COL_CODEC);
    ImGui::TableSetupColumn("Length",    0,   0.0f, COL_DUR);
    ImGui::TableSetupColumn("Rate",      0,   0.0f, COL_RATE);
    ImGui::TableSetupColumn("Channels",  hid, 0.0f, COL_CH);
    ImGui::TableSetupColumn("Frames",    hid, 0.0f, COL_FRAMES);
    ImGui::TableSetupColumn("Size",      hid, 0.0f, COL_SIZE);
    ImGui::TableSetupColumn("Storage",   hid, 0.0f, COL_STORAGE);
    ImGui::TableSetupColumn("Source",    hid, 0.0f, COL_SOURCE);
    ImGui::TableSetupColumn("Sound Map", hid, 0.0f, COL_BANK);
    ImGui::TableSetupColumn("Resource",  hid, 0.0f, COL_REC);
    ImGui::TableSetupColumn("Id",        hid, 0.0f, COL_ID);
    ImGui::TableHeadersRow();

    if (ImGuiTableSortSpecs *ss = ImGui::TableGetSortSpecs()) {
        if (ss->SpecsDirty) {
            if (ss->SpecsCount > 0) {
                g_sort_col = (int)ss->Specs[0].ColumnUserID;
                g_sort_dir = ss->Specs[0].SortDirection == ImGuiSortDirection_Descending ? -1 : 1;
            } else { g_sort_col = COL_REC; g_sort_dir = 1; }
            int keep = g_target;
            set_scope(g_scope);             /* rebuild from the container order, then sort */
            g_target = keep;                /* a header click is not a change of selection */
            ss->SpecsDirty = false;
        }
    }

    ImGuiListClipper clip;                  /* 15,043 rows: immediate mode does not clip for you */
    clip.Begin(g_rows.Size);
    if (g_scroll_to >= 0)
        for (int i = 0; i < g_rows.Size; i++)
            if (g_rows[i] == g_scroll_to) { clip.IncludeItemByIndex(i); break; }
    while (clip.Step())
        for (int r = clip.DisplayStart; r < clip.DisplayEnd; r++) {
            DareNode d;
            if (m_get(g_rows[r], &d)) continue;
            ImGui::TableNextRow();
            ImGui::PushID(g_rows[r]);
            if (g_rows[r] == g_scroll_to) { g_scroll_to = -1; ImGui::SetScrollHereY(0.5f); }
            ImGui::TableNextColumn();
            if (ImGui::Selectable("##row", g_ctx_up[1] ? g_rows[r] == g_ctx : g_rows[r] == g_target, ImGuiSelectableFlags_SpanAllColumns))
                { g_target = g_rows[r]; g_play_req = g_rows[r]; }   /* nothing here may touch g_rows */
            /* a right-click leaves the selection alone, so "Add to Selected" still sees the tree's pick */
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) { g_ctx = g_rows[r]; g_ctx_open = 1; }
            ImGui::SameLine();
            if (d.unreached) ImGui::TextDisabled("None"); else ImGui::TextUnformatted(d.name ? d.name : "-");
            if (d.unreached && ImGui::IsItemHovered()) ImGui::SetTooltip("No event plays this.");
            ImGui::TableNextColumn();
            const bool pl = is_pool(d);
            char pn[96] = "";
            if (pl) { const DmRes *rr = res_of(g_rows[r]); if (rr) pool_name(dv_bank_of(g_view, g_rows[r]), rr->uid, pn, sizeof pn); }
            if (pl && m_get(g_rows[r], &d)) { ImGui::PopID(); continue; }   /* content_name reads other rows */
            const char *nm = pl ? (pn[0] ? pn : "-") : d.file ? d.file : "-";
            if (d.unreached) ImGui::TextDisabled("%s", nm); else ImGui::TextUnformatted(nm);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(pl ? s3_kind_name(d.s3kind) : kind_name(d.codec_kind));
            ImGui::TableNextColumn();
            if (d.frames && d.rate) {
                double sec = (double)d.frames / (double)d.rate;
                if (sec < 60.0) ImGui::Text("%.2f", sec);
                else            ImGui::Text("%d:%05.2f", (int)(sec / 60.0), sec - 60.0 * (int)(sec / 60.0));
            } else ImGui::TextUnformatted("-");
            ImGui::TableNextColumn(); ImGui::Text("%u", d.rate);
            ImGui::TableNextColumn(); ImGui::Text("%u", d.ch);
            ImGui::TableNextColumn(); ImGui::Text("%u", d.frames);
            ImGui::TableNextColumn(); ImGui::Text("%u", d.size);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(d.inlined ? "Inline" : "External");
            ImGui::TableNextColumn(); ImGui::TextUnformatted(d.source ? d.source : "-");
            ImGui::TableNextColumn(); ImGui::TextUnformatted(bank_name_of_node(g_rows[r]));
            ImGui::TableNextColumn(); ImGui::Text("%u", d.rec);
            ImGui::TableNextColumn(); ImGui::Text("0x%08x", d.id);
            ImGui::PopID();
        }
    ImGui::EndTable();

    if (g_ctx_open == 1) { g_ctx_open = 0; ImGui::OpenPopup("rowmenu"); }
    if ((g_ctx_up[1] = ImGui::BeginPopup("rowmenu"))) { context_menu_items(g_ctx); ImGui::EndPopup(); }
}

/* a horizontal edge between two panes: true while it is being dragged. The heights it sets are
 * saved when the drag ends. */
static bool pane_edge(const char *id, float h)
{
    ImGui::InvisibleButton(id, ImVec2(-1.0f, h));
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
    if (hot) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    if (hot) {
        ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax(); float y = (a.y + b.y) * 0.5f;
        ImGui::GetWindowDrawList()->AddLine(ImVec2(a.x, y), ImVec2(b.x, y), ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_SeparatorActive : ImGuiCol_SeparatorHovered), 2.0f);
    }
    if (ImGui::IsItemDeactivated()) save_prefs();
    return ImGui::IsItemActive();
}
/* the same, standing: the edge between the list and the properties column */
static bool pane_edge_v(const char *id, float w, float h)
{
    ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
    if (hot) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax(); float x = (a.x + b.x) * 0.5f;
        ImGui::GetWindowDrawList()->AddLine(ImVec2(x, a.y), ImVec2(x, b.y), ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_SeparatorActive : ImGuiCol_SeparatorHovered), 2.0f);
    }
    if (ImGui::IsItemDeactivated()) save_prefs();
    return ImGui::IsItemActive();
}

static void draw_log(float h)
{
    if (ImGui::BeginChild("log", ImVec2(0, h), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        ImGuiListClipper clip;
        clip.Begin(g_logline.Size);
        while (clip.Step())
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++) {
                const char *b = g_log.begin() + g_logline[i];
                const char *e = (i + 1 < g_logline.Size) ? g_log.begin() + g_logline[i + 1] - 1
                                                         : g_log.end();
                if (g_logerr[i]) ImGui::PushStyleColor(ImGuiCol_Text, COL_ERR);
                ImGui::TextUnformatted(b, e);
                if (g_logerr[i]) ImGui::PopStyleColor();
            }
        ImGui::PopStyleVar();
        if (g_logfollow && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f)
            ImGui::SetScrollHereY(1.0f);
        g_logfollow = false;
    }
    ImGui::EndChild();
}

/* toolbar icons are vector shapes, so they scale with the font */
enum { IC_OPEN, IC_SAVE, IC_UNDO, IC_REDO, IC_EXPORT, IC_EXTRACT, IC_PROJECT, IC_PLAY, IC_STOP, IC_LOOP, IC_GRAPH };
static void draw_icon(ImDrawList *dl, int icon, ImVec2 a, ImVec2 b, ImU32 col)
{
    const float s = b.x - a.x, p = s * 0.24f, th = ImMax(1.0f, s * 0.075f);
    const float x0 = a.x + p, y0 = a.y + p, x1 = b.x - p, y1 = b.y - p, w = x1 - x0;
    const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
    const float PI = 3.14159265f;
    switch (icon) {
    case IC_OPEN: {
        ImVec2 pts[6] = { {x0, y0 + 0.12f * w}, {x0 + 0.38f * w, y0 + 0.12f * w}, {x0 + 0.5f * w, y0 + 0.26f * w},
                          {x1, y0 + 0.26f * w}, {x1, y1}, {x0, y1} };
        dl->AddPolyline(pts, 6, col, ImDrawFlags_Closed, th);
        dl->AddLine(ImVec2(x0, y0 + 0.42f * w), ImVec2(x1, y0 + 0.42f * w), col, th);
        break; }
    case IC_SAVE:
        dl->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), col, s * 0.05f, 0, th);
        dl->AddRectFilled(ImVec2(x0 + 0.24f * w, y0), ImVec2(x1 - 0.24f * w, y0 + 0.32f * w), col);
        dl->AddRect(ImVec2(x0 + 0.18f * w, y0 + 0.56f * w), ImVec2(x1 - 0.18f * w, y1), col, 0.0f, 0, th);
        break;
    case IC_UNDO: case IC_REDO: {
        const float dir = icon == IC_UNDO ? 1.0f : -1.0f, r = 0.36f * w;
        const ImVec2 c(cx, cy + 0.12f * w);
        dl->PathArcTo(c, r, icon == IC_UNDO ? 0.0f : PI, icon == IC_UNDO ? -PI : 2.0f * PI, 16);
        dl->PathStroke(col, 0, th);
        const ImVec2 e(c.x - dir * r, c.y);
        dl->AddTriangleFilled(ImVec2(e.x, e.y + 0.30f * w), ImVec2(e.x - 0.2f * w, e.y - 0.02f * w), ImVec2(e.x + 0.2f * w, e.y - 0.02f * w), col);
        break; }
    case IC_EXPORT: case IC_EXTRACT: {
        ImVec2 tray[4] = { {x0, cy + 0.05f * w}, {x0, y1}, {x1, y1}, {x1, cy + 0.05f * w} };
        dl->AddPolyline(tray, 4, col, 0, th);
        const float top = y0, bot = y1 - 0.22f * w;
        dl->AddLine(ImVec2(cx, icon == IC_EXPORT ? bot : top), ImVec2(cx, icon == IC_EXPORT ? top + 0.18f * w : bot - 0.18f * w), col, th);
        if (icon == IC_EXPORT) dl->AddTriangleFilled(ImVec2(cx, top), ImVec2(cx - 0.22f * w, top + 0.26f * w), ImVec2(cx + 0.22f * w, top + 0.26f * w), col);
        else                   dl->AddTriangleFilled(ImVec2(cx, bot), ImVec2(cx - 0.22f * w, bot - 0.26f * w), ImVec2(cx + 0.22f * w, bot - 0.26f * w), col);
        break; }
    case IC_PROJECT: {
        ImVec2 page[5] = { {x0 + 0.1f * w, y0}, {x1 - 0.3f * w, y0}, {x1 - 0.1f * w, y0 + 0.2f * w}, {x1 - 0.1f * w, y1}, {x0 + 0.1f * w, y1} };
        dl->AddPolyline(page, 5, col, ImDrawFlags_Closed, th);
        dl->AddLine(ImVec2(cx - 0.22f * w, cy + 0.1f * w), ImVec2(cx + 0.22f * w, cy + 0.1f * w), col, th);
        dl->AddLine(ImVec2(cx, cy - 0.12f * w), ImVec2(cx, cy + 0.32f * w), col, th);
        break; }
    case IC_PLAY:
        dl->AddTriangleFilled(ImVec2(x0 + 0.12f * w, y0), ImVec2(x0 + 0.12f * w, y1), ImVec2(x1, cy), col);
        break;
    case IC_STOP:
        dl->AddRectFilled(ImVec2(x0 + 0.08f * w, y0 + 0.08f * w), ImVec2(x1 - 0.08f * w, y1 - 0.08f * w), col, s * 0.04f);
        break;
    case IC_LOOP: {
        const float r = 0.4f * w;
        dl->PathArcTo(ImVec2(cx, cy), r, -0.3f * PI, 1.35f * PI, 20);
        dl->PathStroke(col, 0, th);
        const ImVec2 e(cx + r * cosf(-0.3f * PI), cy + r * sinf(-0.3f * PI));
        dl->AddTriangleFilled(ImVec2(e.x + 0.24f * w, e.y + 0.02f * w), ImVec2(e.x - 0.06f * w, e.y - 0.2f * w), ImVec2(e.x - 0.04f * w, e.y + 0.24f * w), col);
        break; }
    case IC_GRAPH: {
        const float q = 0.28f * w;
        dl->AddRect(ImVec2(x0, cy - q * 0.5f), ImVec2(x0 + q, cy + q * 0.5f), col, 0.0f, 0, th);
        dl->AddRect(ImVec2(x1 - q, y0), ImVec2(x1, y0 + q), col, 0.0f, 0, th);
        dl->AddRect(ImVec2(x1 - q, y1 - q), ImVec2(x1, y1), col, 0.0f, 0, th);
        dl->AddLine(ImVec2(x0 + q, cy), ImVec2(x1 - q, y0 + q * 0.5f), col, th);
        dl->AddLine(ImVec2(x0 + q, cy), ImVec2(x1 - q, y1 - q * 0.5f), col, th);
        break; }
    }
}
/* one toolbar button: true when clicked. on draws it pressed (a toggle that is set); tip is its
 * tooltip, why the tooltip while it is disabled */
static bool tool_button(const char *id, int icon, const char *tip, bool enabled = true, bool on = false, const char *why = NULL)
{
    const float s = ImGui::GetFrameHeight() * 1.2f;
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(s, s));
    const bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    if (on || (enabled && hov))
        dl->AddRectFilled(a, b, ImGui::GetColorU32(act ? ImGuiCol_ButtonActive : hov ? ImGuiCol_ButtonHovered : ImGuiCol_Button), ImGui::GetStyle().FrameRounding);
    draw_icon(dl, icon, a, b, ImGui::GetColorU32(ImGuiCol_Text));
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", !enabled && why ? why : tip);
    ImGui::SameLine();
    return pressed && enabled;
}
static void tool_separator(void)
{
    const float h = ImGui::GetFrameHeight() * 1.2f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(ImGui::GetStyle().ItemSpacing.x, h));
    ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x + ImGui::GetStyle().ItemSpacing.x * 0.5f, p.y + h * 0.15f),
                                        ImVec2(p.x + ImGui::GetStyle().ItemSpacing.x * 0.5f, p.y + h * 0.85f), ImGui::GetColorU32(ImGuiCol_Separator));
    ImGui::SameLine();
}
/* the transport's progress: elapsed / total over the bar, a tick at the loop point, scrubbed by
 * dragging */
static void draw_progress(float barw)
{
    const int frames = g_pcm_n / (g_pcm_ch < 1 ? 1 : g_pcm_ch);
    long pos = redare_audio_position();
    if (pos > frames) pos = frames;
    float f = frames > 0 ? (float)pos / (float)frames : 0.0f;
    char el[32], tot[32], overlay[160];
    fmt_time(g_pcm_rate > 0 ? (double)pos / g_pcm_rate : 0.0, el, sizeof el);
    fmt_time(g_pcm_rate > 0 ? (double)frames / g_pcm_rate : 0.0, tot, sizeof tot);
    DareNode d; char gl[96]; const char *nm = (g_pcm_node >= 0 && !m_get(g_pcm_node, &d)) ? (d.file && strcmp(d.file, "-") ? d.file : d.kind == DN_GROUP ? (group_label(&d, gl, sizeof gl), gl) : d.name) : NULL;
    snprintf(overlay, sizeof overlay, "%s%s%s / %s", nm ? nm : "", nm ? "   " : "", el, tot);
    const float h = ImGui::GetFrameHeight();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (ImGui::GetFrameHeight() * 1.2f - h) * 0.5f);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::ProgressBar(f < 0.0f ? 0.0f : (f > 1.0f ? 1.0f : f), ImVec2(barw, 0.0f), overlay);
    /* everything right of the tick is what repeats */
    if (g_pcm_loop > 0 && frames > 0) {
        float lx = origin.x + barw * (float)g_pcm_loop / (float)frames;
        ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(lx, mn.y), ImVec2(lx, mx.y), ImGui::GetColorU32(ImGuiCol_Text), 1.0f);
    }
    if (ImGui::IsItemHovered()) {
        char t[200]; snprintf(t, sizeof t, "%d Hz %s%s%s", g_pcm_rate, g_pcm_ch == 2 ? "stereo" : "mono", g_pcm_note[0] ? ", " : "", g_pcm_note);
        ImGui::SetTooltip("%s", t);
    }
    if (ImGui::IsItemClicked()) g_scrub = true;
    if (g_scrub) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) { g_scrub = false; g_scrub_last = -1; }
        else if (frames > 0) {
            float t = (ImGui::GetMousePos().x - origin.x) / barw;
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
            long want = (long)(t * (float)frames);
            /* only re-issue when the target really moved: a reset per frame stutters, and a
             * 20th of a second still tracks the mouse */
            if (g_scrub_last < 0 || labs(want - g_scrub_last) > g_pcm_rate / 20) {
                if (!redare_audio_playing())
                    play_loaded();
                redare_audio_seek(want);
                g_scrub_last = want;
            }
        }
    }
    ImGui::SameLine();
}
static void toolbar(void)
{
    const bool busy = g_job_kind != JOB_NONE;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x * 0.5f, ImGui::GetStyle().ItemSpacing.y));
    if (tool_button("##open", IC_OPEN, "Open (Ctrl+O)", !busy)) open_dialog();
    if (tool_button("##save", IC_SAVE, "Save (Ctrl+S)", g_proj && !busy && dp_dirty(g_proj), false, g_proj ? "Nothing to save." : "Needs a project.")) doc_save();
    {   char u[160], r[160];
        snprintf(u, sizeof u, g_proj && dp_can_undo(g_proj) ? "Undo %s (Ctrl+Z)" : "Undo (Ctrl+Z)", g_proj ? dp_undo_label(g_proj) : "");
        snprintf(r, sizeof r, g_proj && dp_can_redo(g_proj) ? "Redo %s (Ctrl+Y)" : "Redo (Ctrl+Y)", g_proj ? dp_redo_label(g_proj) : "");
        if (tool_button("##undo", IC_UNDO, u, g_proj && !busy && dp_can_undo(g_proj))) doc_undo();
        if (tool_button("##redo", IC_REDO, r, g_proj && !busy && dp_can_redo(g_proj))) doc_redo(); }
    tool_separator();
    if (g_proj) { if (tool_button("##export", IC_EXPORT, "Export (Ctrl+E)", can_author(), false, "An export is being checked.")) export_dialog(); }
    else {
        const char *why = make_project_why();
        if (tool_button("##mkproj", IC_PROJECT, "Make Project", !why, false, why)) project_dialog(NULL);
    }
    {   DareNode d; const bool can = g_tree && g_target >= 0 && !m_get(g_target, &d);
        if (tool_button("##extract", IC_EXTRACT, "Extract Selection To...", can && !busy, false, g_proj ? "Open the container to extract." : "Select something to extract.")) extract_to(g_target); }
    tool_separator();
    {   const bool playing = redare_audio_playing();
        DareNode d; const bool leaf = g_target >= 0 && !m_get(g_target, &d) && d.kind == DN_LEAF;
        if (tool_button("##play", playing ? IC_STOP : IC_PLAY, playing ? "Stop (Space)" : "Play (Space)", playing || g_pcm || leaf)) {
            if (playing)     redare_audio_stop();
            else if (g_pcm)  play_leaf(g_pcm_node);
            else             g_play_req = g_target;
        }
        if (tool_button("##loop", IC_LOOP, "Loop", true, g_loop)) g_loop = !g_loop; }
    if (g_pcm) draw_progress(ImGui::GetFontSize() * 18.0f);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImGui::GetFrameHeight() * 0.1f);
    /* squared taper: linear amplitude puts most of the usable range in the top fifth of the slider */
    if (ImGui::SliderInt("##vol", &g_volume, 0, 100, "%d%%"))
        redare_audio_volume((float)g_volume * (float)g_volume / 10000.0f);
    if (ImGui::IsItemDeactivatedAfterEdit()) save_prefs();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Volume (Ctrl+Up / Down)");
    ImGui::SameLine();
    tool_separator();
    if (tool_button("##graph", IC_GRAPH, "Graph", true, g_nodeview)) { g_nodeview = !g_nodeview; g_glayout = true; }
    ImGui::PopStyleVar();

    /* the search box at the right edge */
    const float sw = ImGui::GetFontSize() * 14.0f;
    const float right = ImGui::GetWindowContentRegionMax().x - sw;
    ImGui::SameLine(right > ImGui::GetCursorPosX() ? right : 0.0f);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImGui::GetFrameHeight() * 0.1f);
    ImGui::SetNextItemWidth(sw);
    if (ImGui::InputTextWithHint("##search", g_search[0] ? "" : "Search Samples", g_search, sizeof g_search))
        { int keep = g_scope; set_scope(g_search[0] ? 0 : (keep >= 0 ? keep : 0)); g_nodeview = false; }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip(g_search[0] ? "%d found" : "Find Samples by file or event name.", g_rows.Size);
}
/* the game is the one its exe names: SC1 and Pandora Tomorrow share a container format */
static void status_bar(void)
{
    ImGui::Separator();
    char right[1400];
    {   const char *game = g_game == GAME_SC1 ? "Splinter Cell" : g_game == GAME_SCPT ? "Pandora Tomorrow" : g_game == GAME_SCCT ? "Chaos Theory"
                         : g_proj ? dm_game_name(M()) : m_open() && *m_game() ? m_game() : g_tree ? "Folder" : "No container";
        snprintf(right, sizeof right, "%s   |   %s", game, g_game ? g_sounds : "Not in a game install"); }
    const float rw = ImGui::CalcTextSize(right).x;
    const float x0 = ImGui::GetCursorScreenPos().x, xr = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
    const float lw = xr - rw - x0 - ImGui::GetStyle().ItemSpacing.x * 2.0f;
    char left[600] = "";
    if (g_job_kind != JOB_NONE && g_job_running) {
        char stage[256];
        { std::lock_guard<std::mutex> lk(g_jobmx); snprintf(stage, sizeof stage, "%s", g_job_stage); }
        snprintf(left, sizeof left, "Checking %s: %s (%.0f s)", g_job_name, stage[0] ? stage : "starting", ImGui::GetTime() - g_job_t0);
    } else snprintf(left, sizeof left, "%s", g_status);
    /* a line longer than its room ends in "..." rather than running under the game and folder; the log has it whole */
    if (lw > 0.0f && ImGui::CalcTextSize(left).x > lw) {
        const float dots = ImGui::CalcTextSize("...").x;
        size_t L = strlen(left);
        while (L > 0 && ImGui::CalcTextSize(left, left + L).x + dots > lw) L--;
        snprintf(left + L, sizeof left - L, "...");
    }
    if (g_status_bad && !(g_job_kind != JOB_NONE && g_job_running)) ImGui::TextColored(COL_ERR, "%s", left);
    else ImGui::TextUnformatted(left);
    ImGui::SameLine(xr - ImGui::GetWindowPos().x - rw);
    ImGui::TextDisabled("%s", right);
}

/* Tools > Assign Lipsync: every Play_<line> of each map package gets \<Package>\<line>.bin where Lipsynch\int
 * has it; a stock package keeps what it shipped with */
static void assign_lipsync_all(void)
{
    if (!g_proj || !g_view) return;
    const char sep = strchr(proj_uaxdir(), '\\') ? '\\' : '/';
    int pkgs = 0, lines = 0, have = 0, now = 0;
    for (int b = 0; b < M()->nb; b++) {
        const int bn = dv_bank_node(g_view, b); if (bn < 0) continue;
        const int k = m_children(bn, NULL, 0); if (k <= 0) continue;
        ImVector<int> kids; kids.resize(k); m_children(bn, kids.Data, k);
        for (int i = 0; i < k; i++) {
            DareNode g; if (m_get(kids[i], &g) || g.kind != DN_GROUP || g.pkg == 0) continue;
            char nm[96]; group_label(&g, nm, sizeof nm);
            if (!has_text(nm, M()->b[b].name)) continue;
            char uax[1200]; snprintf(uax, sizeof uax, "%.1000s%c%s.uax", proj_uaxdir(), sep, nm);
            DareLipScan ls;
            if (op_lipsync_scan(uax, NULL, &ls)) { set_status_err("Lipsync not assigned for %s: %s", nm, op_error()); return; }
            pkgs++; lines += ls.lines; have += ls.bound + ls.kept; now += ls.bound;
        }
    }
    if (!lines) set_status("No map package has Play_ lines to assign.");
    else set_status("Lipsync: %d of %d line%s in %d package%s (%d assigned now).", have, lines, lines == 1 ? "" : "s", pkgs, pkgs == 1 ? "" : "s", now);
}

void redare_browser_frame(void)
{
    init_once();
    scope_key_note();
    if (!g_imnodes) {
        ImNodes::CreateContext(); g_imnodes = true;
        /* the graph in the window's own colors rather than imnodes' blue */
        unsigned int *c = ImNodes::GetStyle().Colors;
        c[ImNodesCol_TitleBar] = ImGui::GetColorU32(ImGuiCol_Button);
        c[ImNodesCol_TitleBarHovered] = c[ImNodesCol_PinHovered] = c[ImNodesCol_LinkHovered] = ImGui::GetColorU32(ImGuiCol_ButtonHovered);
        c[ImNodesCol_TitleBarSelected] = c[ImNodesCol_LinkSelected] = ImGui::GetColorU32(ImGuiCol_ButtonActive);
        c[ImNodesCol_Link] = c[ImNodesCol_Pin] = ImGui::GetColorU32(ImGuiCol_PlotHistogram);
    }
    log_drain();
    job_poll();
    keyboard();

    /* the remembered container opens itself; argv already opened one if it was given */
    { static bool tried = false;
      if (!tried) { tried = true; if (!m_open() && g_path[0]) open_tree(); } }
    if (g_play_req >= 0) { int n = g_play_req; g_play_req = -1; play_leaf(n); }
    loop_sync();

    /* deferred by a frame so the click paints "extracting" before the walk blocks the loop */
    if (g_pending >= 0) {
        int n = g_pending; g_pending = -1;
        if (g_tree && g_pending_dir[0]) {
            int rc = dare_tree_write(g_tree, n, g_pending_dir);
            if (rc) set_status_err("Extract failed."); else set_status("Extracted to %s.", g_pending_dir);
        }
    }

    const ImGuiViewport *vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("reDARE", NULL,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_MenuBar);

    const bool busy = g_job_kind != JOB_NONE;
    if (ImGui::BeginMenuBar()) {
        if (ImGui::BeginMenu("File")) {
            ImGui::BeginDisabled(busy);
            if (ImGui::MenuItem("Open...", "Ctrl+O")) open_dialog();
            if (ImGui::MenuItem("Open Folder...")) { if (redare_pick_folder(g_path, (int)sizeof g_path)) open_tree(); }
            if (ImGui::BeginMenu("Open Recent", g_nrecent > 0)) {
                for (int i = 0; i < g_nrecent; i++)
                    if (ImGui::MenuItem(g_recent[i])) { char p2[1024]; snprintf(p2, sizeof p2, "%s", g_recent[i]); snprintf(g_path, sizeof g_path, "%s", p2); open_tree(); break; }
                ImGui::EndMenu();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("New Map Container...")) newbank_begin();
            ImGui::Separator();
            if (ImGui::MenuItem("Save", "Ctrl+S", false, g_proj && dp_dirty(g_proj))) doc_save();
            if (ImGui::MenuItem("Save As...", NULL, false, g_proj != NULL)) project_dialog(NULL);
            {   const char *why = g_proj ? "This is a project already." : make_project_why();
                DareNode t; const bool bank_sel = !why && g_target >= 0 && !m_get(g_target, &t) && t.kind == DN_BANK;
                if (ImGui::BeginMenu("Make Project", !why)) {
                    if (ImGui::MenuItem("From Whole Container...")) project_dialog(NULL);
                    if (ImGui::MenuItem("From Selected Sound Map...", NULL, false, bank_sel)) { char k[64]; snprintf(k, sizeof k, "%s", t.name); project_dialog(k); }
                    if (ImGui::MenuItem("From Several Sound Maps...", NULL, false, bank_sel)) multibank_begin(g_target);
                    ImGui::EndMenu();
                }
                if (why && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", why); }
            ImGui::Separator();
            if (ImGui::MenuItem("Export...", "Ctrl+E", false, can_author())) export_dialog();
            if (ImGui::MenuItem("Sync from Map", NULL, false, can_build())) sync_level();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Sync any sounds the map is missing.");
            if (ImGui::MenuItem("Build All", "Ctrl+B", false, can_build())) build_all();
            if (g_proj && !can_build() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Open a level's project to build it.");
            if (!g_proj && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Needs a project.");
            {   DareNode d; const bool can = g_tree && g_target >= 0 && !m_get(g_target, &d);
                if (ImGui::MenuItem("Extract Selection", NULL, false, can && g_out[0])) queue_extract(g_target, NULL);
                if (g_proj && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Open the container to extract.");
                if (ImGui::MenuItem("Extract Selection To...", NULL, false, can)) extract_to(g_target); }
            ImGui::Separator();
            if (ImGui::MenuItem("Reload", NULL, false, m_open())) open_tree();
            if (ImGui::MenuItem("Close", NULL, false, m_open()) && unsaved_ok(UNSAVED_CLOSE)) { close_tree(); g_status[0] = 0; }
            ImGui::EndDisabled();
            ImGui::Separator();
            if (ImGui::MenuItem("Exit") && unsaved_ok(UNSAVED_QUIT)) g_quit = true;
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Edit")) {
            {   char u[96], r[96];
                snprintf(u, sizeof u, g_proj && dp_can_undo(g_proj) ? "Undo %s" : "Undo", g_proj ? dp_undo_label(g_proj) : "");
                snprintf(r, sizeof r, g_proj && dp_can_redo(g_proj) ? "Redo %s" : "Redo", g_proj ? dp_redo_label(g_proj) : "");
                if (ImGui::MenuItem(u, "Ctrl+Z", false, g_proj && !busy && dp_can_undo(g_proj))) doc_undo();
                if (ImGui::MenuItem(r, "Ctrl+Y", false, g_proj && !busy && dp_can_redo(g_proj))) doc_redo(); }
            ImGui::Separator();
            if (ImGui::MenuItem("Clear Undo History...", NULL, false, g_proj && !busy && (dp_can_undo(g_proj) || dp_can_redo(g_proj)))) popup_request("Clear Undo History");
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("View")) {
            if (ImGui::MenuItem("Graph", NULL, g_nodeview)) { g_nodeview = !g_nodeview; g_glayout = true; }
            if (ImGui::MenuItem("Log", NULL, g_show_log)) { g_show_log = !g_show_log; save_prefs(); }
            if (ImGui::MenuItem("Properties on Right", NULL, g_props_right)) { g_props_right = !g_props_right; save_prefs(); }
            ImGui::Separator();
            if (ImGui::MenuItem("Zoom In", "Ctrl+=")) step_zoom(1);
            if (ImGui::MenuItem("Zoom Out", "Ctrl+-")) step_zoom(-1);
            {   char z[32]; snprintf(z, sizeof z, "Reset Zoom (%d%%)", g_zoom);
                if (ImGui::MenuItem(z, "Ctrl+0", false, g_zoom != 100)) set_zoom(100); }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Tools")) {
            if (ImGui::BeginMenu("Add Sound Map", g_proj && !busy)) {
                if (ImGui::MenuItem("Empty...")) { g_nbp_name[0] = 0; popup_request("Add Sound Map"); }
                if (ImGui::MenuItem("From Another Container...")) addbank_begin();
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Assign Lipsync", NULL, false, g_proj && !busy && !proj_ct())) assign_lipsync_all();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Assign lipsync to every map package's lines.");
            ImGui::Separator();
            if (m_open() && g_target >= 0) context_menu_items(g_target);
            else ImGui::MenuItem("No Selection", NULL, false, false);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Help")) {
            if (ImGui::MenuItem("Keyboard Shortcuts...")) popup_request("Keyboard Shortcuts");
            if (ImGui::MenuItem("About reDARE...")) popup_request("About reDARE");
            if (ImGui::MenuItem("Licenses...")) popup_request("Licenses");
            ImGui::EndMenu();
        }
        ImGui::EndMenuBar();
    }

    toolbar();
    ImGui::Separator();

    /* the tree and the right column over the log, over the status bar; each edge between two panes
     * drags, and the heights it leaves are kept */
    const float edge = 6.0f, minh = 40.0f;
    const float sbh = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    const float avail = ImGui::GetContentRegionAvail().y - sbh;
    float logh = 0.0f;
    if (g_show_log) {
        logh = g_logh > 0.0f ? g_logh : avail * 0.22f;
        if (logh > avail - edge - 3.0f * minh) logh = avail - edge - 3.0f * minh;
        if (logh < minh) logh = minh;
    }
    const float mainh = avail - (g_show_log ? logh + edge : 0.0f);

    if (ImGui::BeginChild("tree", ImVec2(g_split, mainh),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX)) {
        level_tabs();
        if (m_open()) draw_node(0);
        else ImGui::TextDisabled("No container open.");
        if (g_ctx_open == 2) { g_ctx_open = 0; ImGui::OpenPopup("treemenu"); }
        if ((g_ctx_up[2] = ImGui::BeginPopup("treemenu"))) { context_menu_items(g_ctx); ImGui::EndPopup(); }
    }
    ImGui::EndChild();
    ImGui::SameLine();

    if (ImGui::BeginChild("right", ImVec2(0, mainh))) {
        DareNode tgt;
        const bool has_tgt = g_target >= 0 && !m_get(g_target, &tgt);
        const bool props = has_tgt && !g_nodeview && tgt.kind != DN_FOLDER && tgt.kind != DN_ARCHIVE && tgt.kind != DN_PROJECT;
        const float H = ImGui::GetContentRegionAvail().y, W = ImGui::GetContentRegionAvail().x;
        /* on the right while the list keeps room for its columns; a narrow window puts them under it */
        const float minw = 260.0f, listw = 420.0f;
        /* the column stays while nothing is selected, so the list does not change width with each click */
        const bool side = m_open() && !g_nodeview && g_props_right && W >= minw + listw + edge;
        float propw = !side ? 0.0f : g_propw > 0.0f ? g_propw : ImMax(W * 0.32f, 360.0f);
        if (side && propw > W - listw - edge) propw = W - listw - edge;
        if (side && propw < minw) propw = minw;
        float proph = !props || side ? 0.0f : g_proph > 0.0f ? g_proph : H * 0.42f;
        if (props && !side && proph > H - edge - minh) proph = H - edge - minh;
        if (props && !side && proph < minh) proph = minh;
        const float rech = props && !side ? H - proph - edge : H;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
        if (ImGui::BeginChild("records", ImVec2(side ? W - propw - edge : 0.0f, rech), ImGuiChildFlags_Borders)) {
            ImGui::PopStyleVar();
            g_list_focus = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && g_rows.Size && !g_nodeview;
            if (!m_open())          ImGui::TextDisabled("Open a container or a project.");
            else if (g_nodeview)    draw_nodes();
            else if (g_rows.Size)   draw_table();
            else if (has_tgt && tgt.kind == DN_EVENT)
                                    ImGui::TextDisabled(tgt.etype == DARE_EV_VOLUME ? "A volume cue: see its properties." : "This event plays no Samples.");
            else                    ImGui::TextDisabled(g_search[0] ? "No Samples found." : "Select a sound map, package, event or resource.");
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
        }
        ImGui::EndChild();
        if (props || side) {
            if (side) {
                ImGui::SameLine(0.0f, 0.0f);
                if (pane_edge_v("##edgev", edge, H)) { g_propw = propw - ImGui::GetIO().MouseDelta.x; if (g_propw < minw) g_propw = minw; }
                ImGui::SameLine(0.0f, 0.0f);
            } else if (pane_edge("##edge1", edge)) { g_proph = proph - ImGui::GetIO().MouseDelta.y; if (g_proph < minh) g_proph = minh; }
            if (ImGui::BeginChild("props", ImVec2(0, side ? H : proph), ImGuiChildFlags_Borders)) {
                ImGui::PopStyleVar();
                if (props) draw_props(); else ImGui::TextDisabled("Select a row to see its properties.");
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f)); }
            ImGui::EndChild();
        }
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();

    if (g_show_log) {
        if (pane_edge("##logedge", edge)) { g_logh = logh - ImGui::GetIO().MouseDelta.y; if (g_logh < minh) g_logh = minh; }
        draw_log(logh);
    }
    status_bar();

    popup_open_pending(); pick_draw(); stop_draw(); move_draw(); area_draw(); music_draw(); voice_ct_draw(); rename_draw(); multibank_draw(); addbank_draw(); reverse_audit_draw(); removebank_draw(); donor_op_draw(); newbank_in_project_draw(); pkgfromuax_draw(); newbank_draw(); build_draw(); import_sounds_draw(); dialogue_draw(); pool_new_draw(); pool_draw(); cue_add_draw(); surfaces_draw(); entities_draw(); donor_draw(); pkgrep_draw(); theme_draw(); audit_draw(); inline_draw(); forget_history_draw(); unused_names_draw(); help_draw(); unsaved_draw();

    ImGui::End();
}

int redare_browser_can_close(void) { return unsaved_ok(UNSAVED_QUIT); }
int redare_browser_quit(void) { return g_quit; }

void redare_browser_shutdown(void)
{
    /* a half-written container is worse than a slow exit */
    if (g_job.joinable()) g_job.join();
    op_theme_cancel = 1; if (g_th_job.joinable()) g_th_job.join();
    log_drain();
    save_prefs();
    dare_log_set(NULL, NULL);
    drop_clip();
    close_tree();
    if (g_imnodes) { ImNodes::DestroyContext(); g_imnodes = false; }
}

