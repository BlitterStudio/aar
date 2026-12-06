/* SPDX-License-Identifier: MIT */
#include <aar/app.h>
#include <aar/note.h>

#include "../common/canvas.h"

#include <string.h>

AAR_NOTE(0, 0, AAR_GROUP_DISPLAY | AAR_GROUP_INPUT, 0)

#define TEXT_LIMIT (64 * 1024)
#define PATH_BYTES (AAR_PATH_MAX + 1u)

enum command { OPEN = 1, SAVE, SAVE_AS, COPY_ALL, PASTE, QUIT };
enum modal { NONE, OPEN_PATH, SAVE_PATH, DISCARD_FOR_OPEN, DISCARD_FOR_QUIT };
enum raw_key {
    BACKSPACE = 0x41, TAB, KEYPAD_ENTER, RETURN, ESCAPE, DELETE,
    UP = 0x4c, DOWN, RIGHT, LEFT, F1, F2, F3, F4, F5, F10 = 0x59
};
enum { QUAL_SHIFT = 0x0003, QUAL_REPEAT = 0x0200 };
enum { PAD = 8, BODY_Y = 29, FOOTER = 18, CELL_W = 12, CELL_H = 18 };

static const aar_menu_entry menu[] = {
    {0, AAR_MENU_TITLE, 0, 0, {0}, "Project"},
    {OPEN, AAR_MENU_ITEM, 0, 'O', {0}, "Open..."},
    {SAVE, AAR_MENU_ITEM, 0, 'S', {0}, "Save"},
    {SAVE_AS, AAR_MENU_ITEM, 0, 'A', {0}, "Save As..."},
    {QUIT, AAR_MENU_ITEM, 0, 'Q', {0}, "Quit"},
    {0, AAR_MENU_TITLE, 0, 0, {0}, "Edit"},
    {COPY_ALL, AAR_MENU_ITEM, 0, 'C', {0}, "Copy All"},
    {PASTE, AAR_MENU_ITEM, 0, 'V', {0}, "Paste"}
};

/* The second buffer validates a whole open or paste before changing any text.
 * The extra byte lets a bounded read distinguish a full document from overflow. */
static char buffers[2][TEXT_LIMIT + 1];

struct notes {
    aar_surface surface;
    char *text, *scratch;
    int len, caret, top, left, goal;
    int modified, redraw, quit;
    int exists, stamp_valid;
    aar_stat stamp, incoming_stamp;
    int incoming_len, path_len;
    enum modal modal;
    char path[PATH_BYTES], path_input[PATH_BYTES];
    char status[PATH_BYTES + 64u];
};

static void status(struct notes *e, const char *message, const char *detail)
{
    size_t n = 0;
    while (*message && n < sizeof e->status - 1u)
        e->status[n++] = *message++;
    while (detail && *detail && n < sizeof e->status - 1u)
        e->status[n++] = *detail++;
    e->status[n] = '\0';
    e->redraw = 1;
}

static void log_status(const struct notes *e)
{
    aar_log(e->status, (uint32_t)strlen(e->status));
}

static void error(struct notes *e, const char *message, int rc)
{
    const char *reason;
    switch (rc) {
    case AAR_E_ACCES: reason = "access denied or file protected"; break;
    case AAR_E_EXIST: reason = "destination already exists"; break;
    case AAR_E_NOENT: reason = "not found"; break;
    case AAR_E_NOSPC: reason = "not enough space"; break;
    case AAR_E_NOSYS: reason = "not supported by this client"; break;
    case AAR_E_BUSY: reason = "in use or changed on disk"; break;
    case AAR_E_INVAL: reason = "invalid path or operation"; break;
    case AAR_E_NOMEM: reason = "out of memory"; break;
    case AAR_E_TIMEDOUT: reason = "timed out"; break;
    default: reason = "I/O error"; break;
    }
    status(e, message, reason);
    log_status(e);
}

static int printable(unsigned ch)
{
    return ch >= ' ' && ch <= '~';
}

/* Plain ASCII, with tabs and LF. CRLF is accepted and normalized to LF;
 * neither a lone CR nor binary/extended characters are silently discarded. */
static int normalize(char *text, int len)
{
    int out = 0;
    for (int i = 0; i < len; ++i) {
        unsigned ch = (unsigned char)text[i];
        if (ch == '\r' && i + 1 < len && text[i + 1] == '\n')
            continue;
        if (!printable(ch) && ch != '\n' && ch != '\t')
            return -1;
        if (out != i)
            text[out] = (char)ch;
        ++out;
    }
    return out;
}

static int same_stamp(const aar_stat *a, const aar_stat *b)
{
    return a->mode == b->mode && a->size == b->size && a->mtime == b->mtime &&
           a->protect == b->protect;
}

static void accept_open(struct notes *e)
{
    char *old = e->text;
    e->text = e->scratch;
    e->scratch = old;
    e->len = e->incoming_len;
    e->caret = e->top = e->left = 0;
    e->goal = -1;
    memcpy(e->path, e->path_input, strlen(e->path_input) + 1u);
    e->exists = e->incoming_stamp.mode == AAR_MODE_FILE;
    e->stamp_valid = e->exists;
    e->stamp = e->incoming_stamp;
    e->modified = 0;
    status(e, e->exists ? "Opened." : "New file; not yet saved.", NULL);
}

static void confirm_discard(struct notes *e, enum modal modal)
{
    const char *question = modal == DISCARD_FOR_OPEN ?
        "Discard unsaved changes and open the other file?" :
        "Discard unsaved changes and quit?";
    uint32_t choice = 0;
    int rc = aar_requester("Notes", question, "Keep editing|Discard", &choice);
    if (rc == AAR_E_NOSYS) {
        e->modal = modal;
        e->redraw = 1;
    } else if (rc < 0) {
        error(e, "Could not confirm discard: ", rc);
    } else if (choice == 2) {
        if (modal == DISCARD_FOR_OPEN)
            accept_open(e);
        else
            e->quit = 1;
    }
}

static void load_path(struct notes *e, int startup)
{
    aar_stat before, after;
    uint32_t n;
    int fd, rc, close_rc;

    rc = aar_file_stat(e->path_input, &before);
    if (startup && rc == AAR_E_NOENT) {
        e->incoming_stamp = (aar_stat){0};
        e->incoming_len = 0;
        accept_open(e);
        return;
    }
    if (rc != AAR_OK || before.mode != AAR_MODE_FILE) {
        error(e, "Open failed: ", rc != AAR_OK ? rc : AAR_E_INVAL);
        return;
    }
    if (before.size > TEXT_LIMIT) {
        status(e, "Open failed: file exceeds 64 KiB.", NULL);
        return;
    }
    fd = aar_file_open(e->path_input, AAR_FILE_READ);
    if (fd < 0) {
        error(e, "Open failed: ", fd);
        return;
    }
    rc = aar_file_read(fd, e->scratch, TEXT_LIMIT + 1u, &n);
    close_rc = aar_file_close(fd);
    if (rc == AAR_OK)
        rc = close_rc;
    if (rc == AAR_OK)
        rc = aar_file_stat(e->path_input, &after);
    if (rc != AAR_OK) {
        error(e, "Open failed: ", rc);
        return;
    }
    if (n > TEXT_LIMIT) {
        status(e, "Open failed: file exceeds 64 KiB.", NULL);
        return;
    }
    if (n != before.size || !same_stamp(&before, &after)) {
        status(e, "Open failed: file changed while reading.", NULL);
        return;
    }
    e->incoming_len = normalize(e->scratch, (int)n);
    if (e->incoming_len < 0) {
        status(e, "Open failed: expected ASCII text with LF or CRLF.", NULL);
        return;
    }
    e->incoming_stamp = after;
    if (e->modified)
        confirm_discard(e, DISCARD_FOR_OPEN);
    else
        accept_open(e);
}

static size_t folder_bytes(const char *path)
{
    size_t folder = 0;
    for (size_t i = 0; path[i]; ++i)
        if (path[i] == ':' || path[i] == '/')
            folder = i + 1u;
    return folder;
}

static void report_leftover(struct notes *e, const char *message, const char *path)
{
    status(e, message, path);
    log_status(e);
    /* The UI can show the basename even if its parent path is long. */
    status(e, message, path + folder_bytes(path));
}

static void clean_up(struct notes *e, const char *path, const char *message)
{
    int rc = aar_file_delete(path);
    if (rc != AAR_OK && rc != AAR_E_NOENT)
        report_leftover(e, message, path);
}

static int write_and_close(int fd, const struct notes *e)
{
    uint32_t n = 0;
    int rc = e->len ? aar_file_write(fd, e->text, (uint32_t)e->len, &n) : AAR_OK;
    int close_rc = aar_file_close(fd);
    if (rc != AAR_OK)
        return rc;
    return n == (uint32_t)e->len ? close_rc : AAR_E_NOSPC;
}

static int create_exclusive(const char *path)
{
    return aar_file_open(path, AAR_FILE_WRITE | AAR_FILE_CREATE | AAR_FILE_EXCL);
}

static void saved(struct notes *e, const char *path)
{
    if (path != e->path)
        memcpy(e->path, path, strlen(path) + 1u);
    e->exists = 1;
    e->modified = 0;
    e->stamp_valid = aar_file_stat(e->path, &e->stamp) == AAR_OK &&
                     e->stamp.mode == AAR_MODE_FILE;
    status(e, e->stamp_valid ? "Saved." : "Saved, but reopen before saving again.", NULL);
}

/* Save As and Save of a new named document never replace a file. */
static void save_new(struct notes *e, const char *path)
{
    int fd = create_exclusive(path);
    if (fd < 0) {
        error(e, "Save failed: ", fd);
        return;
    }
    int rc = write_and_close(fd, e);
    if (rc == AAR_OK) {
        saved(e, path);
    } else {
        error(e, "Save failed: ", rc);
        clean_up(e, path, "Save failed; incomplete file at: ");
    }
}

/* Use short sibling names, not suffixes on the document's own name. An
 * earlier failed save's backup is never reused. Open the stage exclusively. */
static int open_stage(const char *path, char *stage, char *backup)
{
    static const char hex[] = "0123456789abcdef";
    size_t dir = folder_bytes(path);
    uint32_t run = (uint32_t)aar_time_us();
    if (dir + sizeof "n00000000.tmp" > PATH_BYTES)
        return AAR_E_NOSPC;
    memcpy(stage, path, dir);
    memcpy(backup, path, dir);
    for (unsigned attempt = 0; attempt < 16; ++attempt, ++run) {
        aar_stat taken;
        int rc;
        stage[dir] = 'n';
        for (unsigned j = 0; j < 8; ++j)
            stage[dir + 1u + j] = hex[(run >> (28u - 4u * j)) & 15u];
        memcpy(backup + dir, stage + dir, 9u);
        memcpy(stage + dir + 9u, ".tmp", sizeof ".tmp");
        memcpy(backup + dir + 9u, ".bak", sizeof ".bak");
        rc = aar_file_stat(backup, &taken);
        if (rc == AAR_OK)
            continue;
        if (rc != AAR_E_NOENT)
            return rc;
        rc = create_exclusive(stage);
        if (rc != AAR_E_EXIST)
            return rc;
    }
    return AAR_E_BUSY;
}

static int check_original(const struct notes *e)
{
    aar_stat current;
    int rc = aar_file_stat(e->path, &current);
    if (rc != AAR_OK)
        return rc;
    if (current.mode != AAR_MODE_FILE)
        return AAR_E_INVAL;
    if (current.protect & (AAR_PROT_WRITE | AAR_PROT_DELETE))
        return AAR_E_ACCES;
    return same_stamp(&e->stamp, &current) ? AAR_OK : AAR_E_BUSY;
}

static void save_existing(struct notes *e)
{
    char stage[PATH_BYTES], backup[PATH_BYTES];
    aar_stat staged;
    int fd, rc;

    if (!e->stamp_valid) {
        status(e, "Cannot verify original; use Save As to keep your edits.", NULL);
        return;
    }
    rc = check_original(e);
    if (rc != AAR_OK) {
        error(e, "Save failed: ", rc);
        return;
    }
    fd = open_stage(e->path, stage, backup);
    if (fd < 0) {
        error(e, "Could not stage save: ", fd);
        return;
    }
    rc = write_and_close(fd, e);
    if (rc == AAR_OK)
        rc = aar_file_stat(stage, &staged);
    if (rc == AAR_OK && staged.protect != e->stamp.protect)
        rc = aar_file_set_protect(stage, e->stamp.protect);
    if (rc == AAR_OK)
        rc = check_original(e);
    if (rc == AAR_OK) {
        /* Renaming the original alone may not check its write permissions. */
        fd = aar_file_open(e->path, AAR_FILE_WRITE);
        rc = fd < 0 ? fd : aar_file_close(fd);
    }
    int moving_original = rc == AAR_OK;
    if (moving_original)
        rc = aar_file_rename(e->path, backup, 0);
    if (rc != AAR_OK) {
        error(e, "Save failed: ", rc);
        clean_up(e, stage, "Save failed; stage left at: ");
        if (moving_original && (rc == AAR_E_IO || rc == AAR_E_TIMEDOUT))
            report_leftover(e, "Backup move unconfirmed; check: ", backup);
        return;
    }

    /* The original is now at backup. Never delete it unless installing the
     * completed stage succeeded; restoring also must not replace anything. */
    rc = aar_file_rename(stage, e->path, 0);
    if (rc == AAR_OK) {
        saved(e, e->path);
        clean_up(e, backup, "Saved; backup retained at: ");
    } else if (aar_file_rename(backup, e->path, 0) == AAR_OK) {
        error(e, "Original restored; save failed: ", rc);
        clean_up(e, stage, "Original restored; stage left at: ");
    } else {
        /* Leave the completed stage too: it may be the only copy of the edits. */
        error(e, "Could not install saved file: ", rc);
        report_leftover(e, "Restore failed; check sibling backup: ", backup);
    }
}

static int rows(const struct notes *e)
{
    int n = ((int)e->surface.height - BODY_Y - FOOTER) / CELL_H;
    return n > 0 ? n : 1;
}

static int cols(const struct notes *e)
{
    int n = ((int)e->surface.width - 2 * PAD) / CELL_W;
    return n > 0 ? n : 1;
}

static int line_start(const struct notes *e, int at)
{
    while (at > 0 && e->text[at - 1] != '\n')
        --at;
    return at;
}

static int line_end(const struct notes *e, int at)
{
    while (at < e->len && e->text[at] != '\n')
        ++at;
    return at;
}

static int advance_col(char ch, int col)
{
    return ch == '\t' ? (col + 4) & ~3 : col + 1;
}

static int column(const struct notes *e, int start, int end)
{
    int col = 0;
    while (start < end)
        col = advance_col(e->text[start++], col);
    return col;
}

static void reveal_caret(struct notes *e)
{
    int start = line_start(e, e->caret);
    int row = e->top, height = rows(e), width = cols(e);
    int old_top = e->top, old_left = e->left;
    int col = column(e, start, e->caret);

    if (start < row) {
        e->top = start;
    } else {
        for (int i = 1; i < height && row < start; ++i)
            row = line_end(e, row) + 1;
        if (row < start) {
            row = start;
            for (int i = 1; i < height && row > 0; ++i)
                row = line_start(e, row - 1);
            e->top = row;
        }
    }
    if (col < e->left)
        e->left = col;
    else if (col >= e->left + width)
        e->left = col - width + 1;
    if (e->top != old_top || e->left != old_left)
        e->redraw = 1;
}

static void replace_text(struct notes *e, int remove, const char *s, int insert)
{
    if (insert > TEXT_LIMIT - e->len + remove) {
        status(e, "Edit would exceed 64 KiB.", NULL);
        return;
    }
    int tail = e->len - e->caret - remove;
    if (tail)
        memmove(e->text + e->caret + insert, e->text + e->caret + remove, (size_t)tail);
    if (insert)
        memcpy(e->text + e->caret, s, (size_t)insert);
    e->len += insert - remove;
    e->caret += insert;
    e->goal = -1;
    e->modified = 1;
    status(e, "", NULL);
    reveal_caret(e);
}

static int move_vertically(struct notes *e, int down)
{
    int start = line_start(e, e->caret);
    int target, col = 0;
    if (e->goal < 0)
        e->goal = column(e, start, e->caret);
    if (down) {
        target = line_end(e, e->caret);
        if (target == e->len)
            return e->caret;
        ++target;
    } else {
        if (!start)
            return e->caret;
        target = line_start(e, start - 1);
    }
    while (target < e->len && e->text[target] != '\n') {
        int next = advance_col(e->text[target], col);
        if (next > e->goal)
            break;
        col = next;
        ++target;
    }
    return target;
}

static void scroll(struct notes *e, int dy)
{
    int top = e->top;
    while (dy > 0) {
        int end = line_end(e, top);
        if (end == e->len)
            break;
        top = end + 1;
        --dy;
    }
    while (dy < 0 && top > 0) {
        top = line_start(e, top - 1);
        ++dy;
    }
    if (top != e->top) {
        e->top = top;
        e->redraw = 1;
    }
}

static void paste(struct notes *e)
{
    uint32_t n;
    int len;
    int rc = aar_clip_read(0, AAR_CLIP_TEXT, e->scratch, TEXT_LIMIT, &n);
    if (rc == AAR_E_NOENT)
        status(e, "Clipboard has no text.", NULL);
    else if (rc == AAR_E_NOSPC)
        status(e, "Clipboard text exceeds 64 KiB.", NULL);
    else if (rc != AAR_OK)
        error(e, "Paste failed: ", rc);
    else if ((len = normalize(e->scratch, (int)n)) < 0)
        status(e, "Paste needs ASCII text with LF or CRLF.", NULL);
    else if (len)
        replace_text(e, 0, e->scratch, len);
}

static void choose_path(struct notes *e, int save)
{
    int rc = aar_file_request(save ? AAR_FILE_REQUEST_SAVE : 0,
                             save ? "Save As" : "Open", e->path,
                             e->path_input, sizeof e->path_input);
    if (rc == 1) {
        if (save)
            save_new(e, e->path_input);
        else
            load_path(e, 0);
    } else if (rc == AAR_E_NOSYS) {
        if (!(e->surface.caps & AAR_DISPCAP_TEXT_INPUT)) {
            status(e, "No file requester or text input on this display.", NULL);
            return;
        }
        e->path_len = 0;
        e->path_input[0] = '\0';
        e->modal = save ? SAVE_PATH : OPEN_PATH;
        status(e, "", NULL);
    } else if (rc < 0) {
        error(e, "File requester failed: ", rc);
    }
}

static void command(struct notes *e, unsigned cmd)
{
    switch (cmd) {
    case OPEN: choose_path(e, 0); break;
    case SAVE_AS: choose_path(e, 1); break;
    case SAVE:
        if (!e->path[0])
            choose_path(e, 1);
        else if (!e->exists)
            save_new(e, e->path);
        else if (e->modified)
            save_existing(e);
        else
            status(e, "No changes to save.", NULL);
        break;
    case COPY_ALL: {
        int rc = aar_clip_write(0, AAR_CLIP_TEXT, e->text, (uint32_t)e->len);
        if (rc == AAR_OK)
            status(e, "Copied all text.", NULL);
        else
            error(e, "Copy failed: ", rc);
        break;
    }
    case PASTE: paste(e); break;
    case QUIT:
        if (e->modified)
            confirm_discard(e, DISCARD_FOR_QUIT);
        else
            e->quit = 1;
        break;
    }
}

static void modal_event(struct notes *e, const aar_event *ev)
{
    enum modal modal = e->modal;
    int key = ev->type == AAR_EV_KEY_DOWN ? ev->code : -1;
    int enter = (key == RETURN || key == KEYPAD_ENTER) && !(ev->buttons & QUAL_REPEAT);

    if (key == ESCAPE) {
        e->modal = NONE;
        status(e, "Cancelled.", NULL);
    } else if (modal == OPEN_PATH || modal == SAVE_PATH) {
        if (ev->type == AAR_EV_TEXT && printable(ev->code)) {
            if ((unsigned)e->path_len == AAR_PATH_MAX) {
                status(e, "Path is already 255 bytes.", NULL);
                return;
            }
            e->path_input[e->path_len++] = (char)ev->code;
            e->path_input[e->path_len] = '\0';
            status(e, "", NULL);
        } else if (key == BACKSPACE && e->path_len > 0) {
            e->path_input[--e->path_len] = '\0';
            status(e, "", NULL);
        } else if (enter && e->path_len > 0) {
            e->modal = NONE;
            e->redraw = 1;
            if (modal == OPEN_PATH)
                load_path(e, 0);
            else
                save_new(e, e->path_input);
        }
    } else if ((ev->type == AAR_EV_TEXT && (ev->code == 'y' || ev->code == 'Y')) ||
               (enter && !(e->surface.caps & AAR_DISPCAP_TEXT_INPUT))) {
        e->modal = NONE;
        if (modal == DISCARD_FOR_OPEN)
            accept_open(e);
        else
            e->quit = 1;
    }
}

static void edit_key(struct notes *e, const aar_event *ev)
{
    unsigned key = ev->code;
    int pos = e->caret;
    int shift = ev->buttons & QUAL_SHIFT;
    switch (key) {
    case LEFT: pos = shift ? line_start(e, pos) : pos - (pos > 0); break;
    case RIGHT: pos = shift ? line_end(e, pos) : pos + (pos < e->len); break;
    case UP: case DOWN: pos = move_vertically(e, key == DOWN); break;
    case BACKSPACE:
        if (pos > 0) {
            --e->caret;
            replace_text(e, 1, NULL, 0);
        }
        return;
    case DELETE:
        if (pos < e->len)
            replace_text(e, 1, NULL, 0);
        return;
    case TAB: replace_text(e, 0, "\t", 1); return;
    case KEYPAD_ENTER: case RETURN: replace_text(e, 0, "\n", 1); return;
    default:
        if (!(ev->buttons & QUAL_REPEAT)) {
            if (key >= F1 && key <= F5)
                command(e, OPEN + key - F1);
            else if (key == F10)
                command(e, QUIT);
        }
        return;
    }
    if (key == LEFT || key == RIGHT)
        e->goal = -1;
    if (pos != e->caret) {
        e->caret = pos;
        e->redraw = 1;
    }
    reveal_caret(e);
}

static void event(struct notes *e, const aar_event *ev)
{
    if (ev->type == AAR_EV_STOP) {
        e->quit = 1;
    } else if (ev->type == AAR_EV_RESIZE && ev->dx > 0 && ev->dy > 0 &&
               (e->surface.caps & AAR_DISPCAP_RESIZE)) {
        aar_surface resized;
        int rc = aar_display_resize(e->surface.id, (uint32_t)ev->dx,
                                    (uint32_t)ev->dy, &resized);
        if (rc != AAR_OK) {
            error(e, "Resize failed: ", rc);
            return;
        }
        e->surface = resized;
        e->redraw = 1;
        reveal_caret(e);
    } else if (e->modal != NONE) {
        modal_event(e, ev);
    } else if (ev->type == AAR_EV_TEXT && printable(ev->code)) {
        char ch = (char)ev->code;
        replace_text(e, 0, &ch, 1);
    } else if (ev->type == AAR_EV_KEY_DOWN) {
        edit_key(e, ev);
    } else if (ev->type == AAR_EV_WHEEL) {
        scroll(e, ev->dy);
    } else if (ev->type == AAR_EV_MENU) {
        command(e, ev->code);
    } else if (ev->type == AAR_EV_CLOSE_REQUEST) {
        command(e, QUIT);
    }
}

static void draw_document(struct notes *e, ex_canvas *c)
{
    int start = e->top, width = cols(e), height = rows(e);
    for (int row = 0; row < height; ++row) {
        int end = line_end(e, start), col = 0;
        int y = BODY_Y + row * CELL_H;
        for (int j = start; j < end && col < e->left + width; ++j) {
            char ch = e->text[j];
            if (ch != '\t' && col >= e->left)
                ex_glyph(c, PAD + (col - e->left) * CELL_W, y, ch, 2, 0xd9e6f4);
            col = advance_col(ch, col);
        }
        if (e->caret >= start && e->caret <= end) {
            int x = column(e, start, e->caret) - e->left;
            if (x >= 0 && x < width)
                ex_rect(c, PAD + x * CELL_W, y + 15, CELL_W - 2, 2, 0x7ce0bb);
        }
        if (end == e->len)
            break;
        start = end + 1;
    }
}

static void draw_modal(const struct notes *e, ex_canvas *c)
{
    if (e->modal == OPEN_PATH || e->modal == SAVE_PATH) {
        int visible = (c->width - 2 * PAD) / 6;
        int start = e->path_len - (visible > 1 ? visible - 1 : 0);
        if (start < 0)
            start = 0;
        ex_text(c, PAD, BODY_Y, e->modal == OPEN_PATH ? "Open file:" : "Save as (new file):",
                1, 0xd9e6f4);
        ex_text(c, PAD, BODY_Y + 14, e->path_input + start, 1, 0xffffff);
        ex_rect(c, PAD + (e->path_len - start) * 6, BODY_Y + 22, 5, 1, 0x7ce0bb);
        ex_text(c, PAD, BODY_Y + 31, "Enter: OK   Esc: cancel", 1, 0xd9e6f4);
    } else {
        ex_text(c, PAD, BODY_Y, e->modal == DISCARD_FOR_OPEN ?
                "Discard changes and open the other file?" : "Discard changes and quit?",
                1, 0xd9e6f4);
        ex_text(c, PAD, BODY_Y + 14, (e->surface.caps & AAR_DISPCAP_TEXT_INPUT) ?
                "Y: discard   Esc: keep editing" : "Enter: discard   Esc: keep editing",
                1, 0xd9e6f4);
    }
}

static int draw(struct notes *e)
{
    ex_canvas c;
    if (!ex_canvas_init(&c, &e->surface))
        return AAR_E_NOSYS;
    ex_rect(&c, 0, 0, c.width, c.height, 0x131c2b);
    ex_rect(&c, 0, 0, c.width, BODY_Y - 4, 0x253650);
    ex_text(&c, PAD, 4, e->modified ? "MODIFIED" : "CLEAN", 1,
            e->modified ? 0xffc079 : 0x7ce0bb);
    ex_text(&c, PAD + 60, 4, e->path[0] ? e->path : "Untitled", 1, 0xffffff);
    ex_text(&c, PAD, 15, e->status[0] ? e->status :
            (e->surface.caps & AAR_DISPCAP_TEXT_INPUT) ? "" : "Typed text unavailable.",
            1, 0xd9e6f4);
    if (e->modal != NONE)
        draw_modal(e, &c);
    else
        draw_document(e, &c);
    ex_rect(&c, 0, c.height - FOOTER, c.width, FOOTER, 0x253650);
    ex_text(&c, PAD, c.height - FOOTER + 6,
            "F1 Open  F2 Save  F3 Save As  F4 Copy All  F5 Paste  F10 Quit", 1, 0xd9e6f4);
    int rc = aar_display_flip(e->surface.id);
    return rc == AAR_OK ? aar_display_refresh(&e->surface) : rc;
}

int aar_main(int argc, char **argv)
{
    struct notes e = {.text = buffers[0], .scratch = buffers[1], .goal = -1, .redraw = 1};
    int rc = aar_display_open(640, 360, AAR_FMT_BGRA8888,
                              AAR_DISPLAY_WINDOW | AAR_DISPLAY_RESIZABLE |
                              AAR_DISPLAY_TEXT_INPUT | AAR_DISPLAY_CLOSE_REQUEST, &e.surface);
    if (rc != AAR_OK)
        return rc;
    (void)aar_display_set_title(e.surface.id, "Notes");
    (void)aar_display_set_menu(e.surface.id, menu, sizeof menu / sizeof menu[0]);
    if (argc > 2) {
        status(&e, "Usage: notes [path]", NULL);
    } else if (argc == 2) {
        size_t n = strlen(argv[1]);
        if (n == 0 || n >= sizeof e.path_input) {
            status(&e, "Open failed: path must be 1 to 255 bytes.", NULL);
        } else {
            memcpy(e.path_input, argv[1], n + 1u);
            load_path(&e, 1);
        }
    }

    while (!e.quit && !aar_should_stop()) {
        aar_event events[32];
        uint32_t n;
        rc = aar_event_poll(events, sizeof events / sizeof events[0], &n);
        if (rc != AAR_OK)
            break;
        for (uint32_t i = 0; i < n && !e.quit && !aar_should_stop(); ++i)
            event(&e, &events[i]);
        if (e.quit || aar_should_stop())
            break;
        if (e.redraw) {
            rc = draw(&e);
            if (rc != AAR_OK)
                break;
            e.redraw = 0;
        } else if (n == 0) {
            aar_sleep_us(10000);
        }
    }
    if (aar_should_stop())
        rc = AAR_OK;
    if (rc != AAR_OK)
        error(&e, "Notes stopped: ", rc);
    (void)aar_display_close(e.surface.id);
    return rc;
}
