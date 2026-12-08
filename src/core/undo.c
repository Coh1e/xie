#include "undo.h"

#include <stdlib.h>
#include <string.h>

#include "grow.h"

static void action_free(xie_undo_action *a)
{
    free(a->removed);
    free(a->inserted);
    memset(a, 0, sizeof(*a));
}

/* Copy n bytes into a growable buffer owned by an action. n == 0 releases it,
 * so an insert-only action carries no empty allocation. */
static int bytes_set(char **dst, size_t *cap, const char *src, size_t n)
{
    if (n == 0) {
        free(*dst);
        *dst = NULL;
        *cap = 0;
        return 0;
    }
    if (xie_grow((void **)dst, cap, n, 1) != 0) return -1;
    memcpy(*dst, src, n);
    return 0;
}

/* Append to a growable byte run. Returns 0 when it could not grow, in which
 * case the caller starts a new action instead of merging. */
static int bytes_append(char **dst, size_t *cap, size_t *len, const char *src, size_t n)
{
    if (n == 0) return 1;
    if (xie_grow((void **)dst, cap, *len + n, 1) != 0) return 0;
    memcpy(*dst + *len, src, n);
    *len += n;
    return 1;
}

static int bytes_prepend(char **dst, size_t *cap, size_t *len, const char *src, size_t n)
{
    if (n == 0) return 1;
    if (xie_grow((void **)dst, cap, *len + n, 1) != 0) return 0;
    memmove(*dst + n, *dst, *len);
    memcpy(*dst, src, n);
    *len += n;
    return 1;
}

/* What an edit did: only the insert and delete kinds merge (see undo.h). */
enum {
    KIND_REPLACE = 1, /* removed something and inserted something */
    KIND_INSERT = 2,  /* inserted only */
    KIND_DELETE = 3   /* removed only */
};

static int kind_of(size_t removed_len, size_t inserted_len)
{
    if (removed_len == 0) return inserted_len ? KIND_INSERT : 0;
    return inserted_len ? KIND_REPLACE : KIND_DELETE;
}

static int has_newline(const char *s, size_t n)
{
    return s && n && memchr(s, '\n', n) != NULL;
}

/* Fold an edit into the action before it. Returns 1 when the two form one
 * contiguous edit, 0 when they do not (or allocation failed). */
static int merge_into(xie_undo_action *a, size_t pos, const char *removed,
                      size_t removed_len, const char *inserted, size_t inserted_len)
{
    if (a->removed_len == 0) {
        /* Insert, typed forward: the two runs are one run. */
        if (pos != a->pos + a->inserted_len) return 0;
        return bytes_append(&a->inserted, &a->inserted_cap, &a->inserted_len,
                            inserted, inserted_len);
    }

    if (pos + removed_len == a->pos) {
        /* Backspace: the new bytes sit in front of the recorded ones, so the
         * merged range starts at pos. */
        if (!bytes_prepend(&a->removed, &a->removed_cap, &a->removed_len,
                           removed, removed_len)) {
            return 0;
        }
        a->pos = pos;
        return 1;
    }

    if (pos == a->pos) {
        /* Delete: the key keeps deleting at the same offset, so the range
         * grows to the right. prepend/append is what keeps undo's byte order
         * right for both directions. */
        return bytes_append(&a->removed, &a->removed_cap, &a->removed_len,
                            removed, removed_len);
    }
    return 0;
}

void xie_undo_init(xie_undo *u)
{
    memset(u, 0, sizeof(*u));
    u->next_id = 1; /* 0 means "before any action" */
}

void xie_undo_free(xie_undo *u)
{
    for (size_t i = 0; i < u->count; i++) action_free(&u->actions[i]);
    free(u->actions);
    memset(u, 0, sizeof(*u));
    u->next_id = 1;
}

void xie_undo_reset(xie_undo *u)
{
    xie_undo_free(u);
}

/* The identity of the current position: the action it stands after, or 0 at the
 * start of the history. The save point is one of these, never an index. */
static unsigned long long position_id(const xie_undo *u)
{
    return u->cursor ? u->actions[u->cursor - 1].id : 0;
}

int xie_undo_record(xie_undo *u, size_t pos, const char *removed,
                    size_t removed_len, const char *inserted, size_t inserted_len,
                    unsigned long long now_ms)
{
    if (removed_len == 0 && inserted_len == 0) return 0;

    /* A new edit kills the redo branch: there is only one future. */
    for (size_t i = u->cursor; i < u->count; i++) action_free(&u->actions[i]);
    u->count = u->cursor;

    int kind = kind_of(removed_len, inserted_len);
    int newline = has_newline(removed, removed_len) || has_newline(inserted, inserted_len);

    /* Fold the edit into the action before it when it continues that edit: same
     * kind, adjacent, inside the window, and no boundary crossed. */
    if (!u->break_pending && !newline && u->count > 0) {
        xie_undo_action *last = &u->actions[u->count - 1];
        if (kind_of(last->removed_len, last->inserted_len) == kind &&
            kind != KIND_REPLACE && now_ms >= last->stamp_ms &&
            now_ms - last->stamp_ms <= XIE_UNDO_MERGE_MS &&
            merge_into(last, pos, removed, removed_len, inserted, inserted_len)) {
            last->stamp_ms = now_ms;
            u->break_pending = 0;
            return 0;
        }
    }

    if (xie_grow((void **)&u->actions, &u->cap, u->count + 1, sizeof(*u->actions)) != 0) {
        return -1;
    }

    xie_undo_action *a = &u->actions[u->count];
    memset(a, 0, sizeof(*a));
    a->pos = pos;
    a->stamp_ms = now_ms;
    a->id = u->next_id++;
    a->removed_len = removed_len;
    a->inserted_len = inserted_len;

    if (bytes_set(&a->removed, &a->removed_cap, removed, removed_len) != 0 ||
        bytes_set(&a->inserted, &a->inserted_cap, inserted, inserted_len) != 0) {
        action_free(a);
        return -1;
    }

    u->count++;
    u->cursor = u->count;
    u->break_pending = newline;
    return 0;
}

void xie_undo_break(xie_undo *u)
{
    u->break_pending = 1;
}

void xie_undo_mark_saved(xie_undo *u)
{
    u->save_id = position_id(u);
    u->break_pending = 1;
}

int xie_undo_clean(const xie_undo *u)
{
    return position_id(u) == u->save_id;
}

void xie_undo_depth(const xie_undo *u, size_t *undoable, size_t *redoable)
{
    if (undoable) *undoable = u->cursor;
    if (redoable) *redoable = u->count - u->cursor;
}

/* Replace [pos, pos+del) with ins[0..n). A patch that does not fit the buffer
 * is refused instead of clamped: a wrong history must fail loudly, not eat the
 * document's tail. */
static int splice(xie_buffer *b, size_t pos, size_t del, const char *ins, size_t n)
{
    if (pos > b->len || del > b->len - pos) return -1;
    if (del && xie_buf_delete(b, pos, del) != 0) return -1;
    if (n && xie_buf_insert(b, pos, ins, n) != 0) return -1;
    return 0;
}

int xie_undo_apply(xie_undo *u, xie_buffer *b, int redo, size_t *caret)
{
    if (redo) {
        if (u->cursor >= u->count) return -1;
        xie_undo_action *a = &u->actions[u->cursor];
        /* The buffer holds what the edit inserted; put back what it removed. */
        if (splice(b, a->pos, a->removed_len, a->inserted, a->inserted_len) != 0) {
            return -1;
        }
        u->cursor++;
        if (caret) *caret = a->pos + a->inserted_len;
    } else {
        if (u->cursor == 0) return -1;
        xie_undo_action *a = &u->actions[u->cursor - 1];
        if (splice(b, a->pos, a->inserted_len, a->removed, a->removed_len) != 0) {
            return -1;
        }
        u->cursor--;
        /* Where this step put text back, the caret goes after it: undoing a
         * backspace leaves the cursor where it was before the deletion. When
         * the step only removes text, it stays at the start of the range. */
        if (caret) *caret = a->pos + a->removed_len;
    }

    /* Whatever comes next is a new edit session, not a continuation of the
     * action the cursor moved off: merging across an undo would rewrite
     * history that the save point may refer to. */
    u->break_pending = 1;
    return 0;
}
