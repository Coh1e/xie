#ifndef XIE_UI_WINDOW_H
#define XIE_UI_WINDOW_H

#include "compat.h"

int xie_window_run(HINSTANCE inst, int show);

/* Headless check: creates D2D/DWrite devices and lays out a block, no visible
 * window (the key-binding check creates one hidden window and destroys it).
 * Returns 0 on success. Used by build smoke tests and CI-less verification. */
int xie_smoke(void);

/* Headless keystroke benchmark over growing document sizes; writes bench.txt. */
int xie_bench(void);

/* Headless IME/composition soak: drives the editor's composition pipeline for
 * `seconds` and checks that the buffer is untouched until commit, that the
 * composition geometry stays finite, and that private memory and handles stay
 * flat (SPEC §3's Chinese-IME row; the real Microsoft Pinyin candidate window
 * remains a manual check). Returns 0 on success. */
int xie_ime_soak(double seconds);

/* Production-startup probe (SPEC §3 cold start): creates a real window with a
 * scratch profile, so settings load, tree/panel creation, menu build and the
 * first paint are all included, then closes it. Prints the milliseconds since
 * process creation; returns 0 when ready for input in <= 300 ms. */
int xie_startup_probe(void);

/* Headless render of one frame to a PNG, so an agent can inspect what the UI
 * actually draws without a desktop. `ops` may be NULL for the default state. */
typedef struct {
    const char *file;    /* UTF-8 path of a document to render, NULL = use text/sample */
    const char *text;    /* UTF-8 document text to use instead of the sample, NULL = sample */
    const char *type;    /* UTF-8 text to type at the caret */
    const char *compose; /* UTF-8 composition to leave active at the caret, NULL = none */
    const char *vault;   /* UTF-8 vault root to show in the sidebar, NULL = empty tree */
    const char *quick;   /* UTF-8 query for the Ctrl+P quick jump; NULL = leave it closed */
    long sel_a;          /* selection anchor in bytes, -1 = leave default */
    long sel_b;          /* selection caret in bytes, -1 = leave default */
    float scroll;        /* scroll offset in DIPs, < 0 = leave default */
    int preview;         /* 1 = render the preview instead of the source view */
} xie_shot_ops;

int xie_shot(const char *path, const xie_shot_ops *ops);

#endif /* XIE_UI_WINDOW_H */
