/* browser.h -- the reDARE explorer UI. Platform-free: ImGui plus the reDARE core, nothing else. */
#ifndef REDAREGUI_BROWSER_H
#define REDAREGUI_BROWSER_H
#include <stdint.h>

void redare_browser_frame(void);      /* one call per frame, between NewFrame and Render */
void redare_browser_shutdown(void);
/* the window's close button: 0 while unsaved project edits are being asked about; after Save or
 * Don't Save, redare_browser_quit() turns 1 */
int  redare_browser_can_close(void);
int  redare_browser_quit(void);
/* optional container to open at startup, e.g. from the command line. uax_dir may be NULL. */
void redare_browser_open(const char *path, const char *uax_dir);
/* the folder reDARE.exe runs from, before the first frame: reDARE.ini lives there, and a
 * SplinterCell.exe / SplinterCell2.exe / SplinterCell3.exe beside it fixes the game, its Sounds folder
 * and what is edited */
void redare_browser_home(const char *exe_dir);
void redare_browser_apply_theme(void);   /* the GUI's colors: the dark style, olive for blue */

/* supplied by the platform shell (main.cpp): a native open-file dialog. 0 if canceled. */
int  redare_pick_file(char *out, int cap);
int  redare_pick_folder(char *io, int cap);   /* seeded with *io; 0 if canceled */
int  redare_pick_save(char *io, int cap);     /* a save-file dialog, seeded with *io; 0 if canceled */
int  redare_pick_save_project(char *io, int cap);  /* a save dialog filtered to *.redare */
int  redare_pick_open(char *io, int cap);     /* an open dialog for containers and *.redare together */
/* an open dialog with one filter: desc and a ;-separated pattern list ("*.wav"; "*.SS0;*.LS0") */
int  redare_pick_file_filtered(char *io, int cap, const char *desc, const char *patterns);
/* the same, taking several files: path i lands at out + i*stride, at most max; the count, 0 if canceled */
int  redare_pick_files_filtered(char *seed, char *out, int stride, int max, const char *desc, const char *patterns);
void redare_set_title(const char *title);

/* supplied by the platform shell: 16-bit PCM out. play copies the samples and returns 0 on
 * success; position is frames played, for the progress bar. */
int  redare_audio_play(const int16_t *pcm, int nsamp, int ch, int rate);
void redare_audio_stop(void);
void redare_audio_volume(float v);    /* 0..1 amplitude; applies live, no restart */
int  redare_audio_playing(void);
long redare_audio_position(void);
int  redare_audio_seek(long frame);   /* re-issues the write from `frame`; no re-decode */
void redare_audio_loop(long from);   /* -1: play once; else repeat from that frame (0 = the whole clip), gaplessly */

#endif
