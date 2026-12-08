#include "document.h"

#include <stdlib.h>
#include <string.h>

static wchar_t *dup_wide(const wchar_t *s)
{
    if (!s) return NULL;
    size_t n = wcslen(s);
    wchar_t *p = (wchar_t *)malloc((n + 1) * sizeof(wchar_t));
    if (!p) return NULL;
    memcpy(p, s, (n + 1) * sizeof(wchar_t));
    return p;
}

void xie_doc_init(xie_document *d)
{
    xie_buf_init(&d->buf);
    d->path = NULL;
    d->name = NULL;
    d->eol = XIE_EOL_LF;
    d->disk_fp = 0;
    d->disk_len = 0;
    d->disk_exists = 0;
    d->saved_fp_valid = 0;
    d->bom = 0;
    d->dirty = 0;
}

void xie_doc_free(xie_document *d)
{
    xie_buf_free(&d->buf);
    free(d->path);
    free(d->name);
    d->path = NULL;
    d->name = NULL;
}

unsigned int xie_doc_fingerprint(const void *bytes, size_t n)
{
    const unsigned char *p = (const unsigned char *)bytes;
    unsigned int h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static void doc_record_disk(xie_document *d, xie_disk_state state)
{
    d->disk_exists = state.exists;
    d->disk_len = state.len;
    d->disk_fp = state.fingerprint;
    d->saved_fp_valid = state.exists;
}

void xie_doc_opened(xie_document *d, const wchar_t *name, const wchar_t *path,
                    const char *text, size_t len, xie_eol eol,
                    xie_disk_state state)
{
    /* Keep the same buffer allocation across open() calls in one session. */
    xie_buf_set(&d->buf, text ? text : "", text ? len : 0);
    xie_buf_normalize_eol(&d->buf);

    free(d->path);
    free(d->name);
    d->path = dup_wide(path);
    d->name = dup_wide(name);

    d->eol = eol;
    d->dirty = 0;
    d->bom = 0;
    doc_record_disk(d, state);
}

void xie_doc_set_dirty(xie_document *d, int dirty)
{
    d->dirty = dirty ? 1 : 0;
}

int xie_doc_dirty(const xie_document *d)
{
    return d->dirty;
}

const char *xie_doc_text(const xie_document *d, size_t *len)
{
    if (len) *len = d->buf.len;
    return d->buf.data ? d->buf.data : "";
}

xie_save_result xie_doc_save_decision(const xie_document *d, xie_disk_state disk,
                                      xie_conflict_choice choice)
{
    /* The disk is what we recorded: no external change. A file that vanished
     * is a change, never a silent clean write. */
    int same = d->saved_fp_valid && disk.exists &&
               disk.fingerprint == d->disk_fp && disk.len == d->disk_len;
    if (same) return XIE_SAVE_WRITTEN;

    /* Conflict handling is the caller's business (it owns the message box), so
     * an answered overwrite is the only choice that changes the answer here.
     * CANCEL and RELOAD both mean "do not write". */
    return choice == XIE_CONFLICT_OVERWRITE ? XIE_SAVE_OVERWROTE : XIE_SAVE_CONFLICT;
}

void xie_doc_saved(xie_document *d, xie_disk_state state, int bom)
{
    doc_record_disk(d, state);
    d->bom = bom;
    d->dirty = 0;
}

const char *xie_doc_reloaded(xie_document *d, const char *text, size_t len,
                             xie_eol eol, xie_disk_state state, size_t *out_len)
{
    xie_buf_set(&d->buf, text ? text : "", text ? len : 0);
    xie_buf_normalize_eol(&d->buf);
    d->eol = eol;
    d->dirty = 0;
    doc_record_disk(d, state);
    return xie_doc_text(d, out_len);
}

void xie_doc_title(const xie_document *d, wchar_t *out, size_t cap)
{
    if (!out || cap == 0) return;

    wchar_t buf[512];
    if (d->name && d->name[0]) {
        _snwprintf(buf, 512, L"%ls%ls \x2014 xie",
                   d->name, d->dirty ? L" *" : L"");
    } else {
        _snwprintf(buf, 512, L"%ls", d->dirty ? L"* \x2014 xie" : L"xie");
    }
    buf[511] = 0;

    size_t n = wcslen(buf);
    if (n >= cap) n = cap - 1;
    memcpy(out, buf, n * sizeof(wchar_t));
    out[n] = 0;
}
