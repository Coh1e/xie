#ifndef XIE_UI_WINDOW_H
#define XIE_UI_WINDOW_H

#include "compat.h"

int xie_window_run(HINSTANCE inst, int show);

/* Headless check: creates D2D/DWrite devices and lays out a block, no window.
 * Returns 0 on success. Used by build smoke tests and CI-less verification. */
int xie_smoke(void);

/* Headless keystroke benchmark over growing document sizes; writes bench.txt. */
int xie_bench(void);

/* Headless render of one frame to a PNG, so an agent can inspect what the UI
 * actually draws without a desktop. */
int xie_shot(const char *path);

#endif /* XIE_UI_WINDOW_H */
