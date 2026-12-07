/* Editor: buffer + caret + selection + IME composition + drawing.
 *
 * Text is stored as UTF-8 in qm_buffer; DirectWrite needs UTF-16, so the
 * layout text is mirrored on rebuild (see ADR-0003 for the layering). */
#ifndef QM_UI_EDITOR_H
#define QM_UI_EDITOR_H

#include "compat.h"
#include "../core/buffer.h"

#define QM_COMP_MAX 256

typedef struct {
    qm_buffer buf;

    size_t caret;   /* byte offset, always on a code point boundary */
    size_t anchor;  /* selection origin; == caret when nothing is selected */
    float pref_x;   /* preferred x for up/down movement */

    int dirty;      /* layout text needs rebuilding */
    float layout_width;

    WCHAR *u16;
    size_t u16_len;
    size_t u16_cap;
    IDWriteTextLayout *layout;
    IDWriteTextFormat *fmt;
    IDWriteFactory *dw;

    float scroll;
    float view_w;
    float view_h;

    int composing;
    WCHAR comp[QM_COMP_MAX];
    UINT32 comp_len;

    int caret_on;
    WCHAR pending_high;
} qm_editor;

void qm_ed_init(qm_editor *e, IDWriteFactory *dw, IDWriteTextFormat *fmt);
void qm_ed_free(qm_editor *e);
void qm_ed_set_text(qm_editor *e, const char *utf8, size_t n);
const char *qm_ed_text(const qm_editor *e, size_t *len);

void qm_ed_viewport(qm_editor *e, float w, float h);
void qm_ed_paint(qm_editor *e, ID2D1RenderTarget *rt,
                 ID2D1SolidColorBrush *text,
                 ID2D1SolidColorBrush *sel,
                 ID2D1SolidColorBrush *accent,
                 float ox, float oy);

void qm_ed_key(qm_editor *e, UINT vk, int ctrl, int shift);
void qm_ed_char(qm_editor *e, WCHAR ch);
void qm_ed_click(qm_editor *e, float x, float y, float ox, float oy, int extend);
void qm_ed_wheel(qm_editor *e, float dy);
void qm_ed_blink(qm_editor *e);

void qm_ed_ime_start(qm_editor *e);
void qm_ed_ime_compose(qm_editor *e, const WCHAR *s, UINT32 n);
void qm_ed_ime_result(qm_editor *e, const WCHAR *s, UINT32 n);
int qm_ed_composing(const qm_editor *e);

/* Caret in layout coordinates (before origin/scroll is applied). */
void qm_ed_caret_metrics(qm_editor *e, float *x, float *y, float *height);

/* Headless invariants check; returns 0 on success. Used by --smoke. */
int qm_ed_selftest(void);

#endif /* QM_UI_EDITOR_H */
