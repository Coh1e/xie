#ifndef QM_UI_WINDOW_H
#define QM_UI_WINDOW_H

#include "compat.h"

int qm_window_run(HINSTANCE inst, int show);

/* Headless check: creates D2D/DWrite devices and lays out a block, no window.
 * Returns 0 on success. Used by build smoke tests and CI-less verification. */
int qm_smoke(void);

#endif /* QM_UI_WINDOW_H */
