/* xie_undo — undo / redo history for one text buffer.
 *
 * Pure C, no Windows dependency (ADR-0003). An action is a reverse patch: the
 * bytes an edit removed and the bytes it inserted. Undo swaps the inserted
 * bytes back for the removed ones; redo swaps them the other way. Memory is
 * proportional to what was typed, not to the size of the document.
 *
 * Merging: consecutive edits of the same kind (pure insert, pure delete) that
 * are adjacent in the buffer and at most XIE_UNDO_MERGE_MS apart fold into one
 * action, so a word typed in one go is one Ctrl+Z. Anything else starts a new
 * action: a newline, an explicit break (focus loss, paste), a save, a gap in
 * time, or an undo/redo that moves the cursor. The clock is a parameter rather
 * than a call to GetTickCount because the core cannot include windows.h
 * (ADR-0003), and because a test can then decide time instead of sleeping.
 *
 * The save point (GLOSSARY) is the *identity* of the action the history stood at
 * when the last write succeeded, not its index. A new edit after undoing
 * truncates the redo branch, and a new action can reuse an index but never an
 * id, so "at the save point" cannot become true again by accident. Dirty is
 * therefore "the cursor is not at the save point", which is exactly "the text
 * differs from the disk" while the history is intact. */
#ifndef XIE_CORE_UNDO_H
#define XIE_CORE_UNDO_H

#include <stddef.h>

#include "buffer.h"

/* How close in time two same-kind edits must be to fold into one action. */
#define XIE_UNDO_MERGE_MS 500u

/* A growable byte string owned by an action (the bytes an edit removed or
 * inserted). */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} xie_byte_run;

/* One undoable action: the reverse patch of a single edit, or of a run of
 * edits merged as described above. */
typedef struct {
    unsigned long long id;       /* identity, not index: the save point is one of these */
    size_t pos;                  /* where the edit happened, in buffer bytes */
    xie_byte_run removed;        /* bytes the edit removed; empty when it only inserted */
    xie_byte_run inserted;       /* bytes the edit inserted; empty when it only deleted */
    unsigned long long stamp_ms; /* time of the last edit folded into this action */
} xie_undo_action;

typedef struct {
    xie_undo_action *actions;
    size_t count; /* actions on the branch, redo ones included */
    size_t cap;
    size_t cursor; /* actions applied; actions[cursor..count) are redoable */
    unsigned long long next_id;
    unsigned long long save_id; /* id of the action the last save stood at, 0 = none */
    int break_pending;          /* the next edit must start a new action */
} xie_undo;

void xie_undo_init(xie_undo *u);
void xie_undo_free(xie_undo *u);

/* Forget the whole history because a different text was loaded. The empty
 * history is at position 0, so a freshly loaded document is clean. */
void xie_undo_reset(xie_undo *u);

/* Record an edit that is about to change the buffer: `removed` bytes at `pos`
 * are replaced by `inserted` bytes. The bytes are copied, so they only have to
 * be valid for this call; the editor passes a pointer into the buffer and calls
 * this before mutating it. A no-op edit records nothing. Returns 0, or -1 on
 * allocation failure (the edit then stays outside the history). */
int xie_undo_record(xie_undo *u, size_t pos, const char *removed, size_t removed_len,
                    const char *inserted, size_t inserted_len, unsigned long long now_ms);

/* The current action is complete: the next edit starts a new one even if it
 * would have merged. Used on focus loss and around a paste; a file switch
 * resets the history wholesale instead (another text has no usable patches). */
void xie_undo_break(xie_undo *u);

/* The current position became the save point (a successful write). Also starts
 * a new action, or the next keystroke could extend the saved action and leave
 * the document clean while its text changed. */
void xie_undo_mark_saved(xie_undo *u);

/* 1 when the history is at its save point: the text equals what was last
 * written (or opened). Undoing back to the save point makes a document clean
 * again even though nothing was written. */
int xie_undo_clean(const xie_undo *u);

/* How many actions are behind and ahead of the cursor. */
void xie_undo_depth(const xie_undo *u, size_t *undoable, size_t *redoable);

/* Undo (`redo` 0) or redo (`redo` 1) one action into `b`, and report where the
 * caret belongs: after the bytes this step inserted, which is the change
 * boundary the next keystroke would use (undoing a backspace puts the caret back
 * after the restored text; undoing an insert leaves it at the start of the
 * removed run). Never the document start. Returns 0 when the history moved, -1
 * when there is nothing to do or the patch does not fit the buffer: a corrupted
 * history fails loudly instead of clamping itself onto the text. */
int xie_undo_apply(xie_undo *u, xie_buffer *b, int redo, size_t *caret);

#endif /* XIE_CORE_UNDO_H */
