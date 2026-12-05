#include "notepad.h"
#include "vfs.h"
#include "core.h"

#define NOTEPAD_MAX_TEXT   16384
#define NOTEPAD_TOOLBAR_H  34
#define NOTEPAD_STATUS_H   22
#define NOTEPAD_LINE_H     18

typedef struct {
    int window_id;
    char file_path[1024];
    int has_file_path;
    int is_modified;

    char* text_buf;
    size_t text_len;
    int scroll_line;

    button_t btn_new;
    button_t btn_save;
    button_t btn_scroll_up;
    button_t btn_scroll_down;

    int prev_left_pressed;
    char status_text[1024];
} notepad_state_t;

static char title[1024];

static notepad_state_t* g_np = NULL;

static void notepad_update_title(notepad_state_t* np) {
    if (np->window_id < 0) return;
    const char* name = np->has_file_path ? np->file_path : "Untitled.txt";
    ksprintf(title, "%s%s - Notepad", name, np->is_modified ? "*" : "");
    set_window_title(np->window_id, title);
}

static void notepad_load_file(notepad_state_t* np, const char* path) {
    vfs_file_t* f = vfs_open(path, VFS_O_RDONLY);
    if (!f) {
        ksprintf(np->status_text, "Error: Cannot open %s", path);
        return;
    }

    int64_t bytes = vfs_read(f, np->text_buf, NOTEPAD_MAX_TEXT - 1);
    vfs_close(f);

    if (bytes < 0) {
        np->text_len = 0;
        np->text_buf = '\0';
        ksprintf(np->status_text, "Error reading file");
        return;
    }

    np->text_len = (size_t)bytes;
    np->text_buf[np->text_len] = '\0';
    np->is_modified = 0;
    np->scroll_line = 0;

    int i = 0;
    for (; path[i] && i + 1 < (int)sizeof(np->file_path); i++) {
        np->file_path[i] = path[i];
    }
    np->file_path[i] = '\0';
    np->has_file_path = 1;

    ksprintf(np->status_text, "Loaded %llu bytes | %s", (uint64_t)np->text_len, np->file_path);
    notepad_update_title(np);
}

static void notepad_save_file(notepad_state_t* np) {
    if (!np->has_file_path) {
        const char* def_path = "/NOTE.TXT";
        int i = 0;
        for (; def_path[i]; i++) np->file_path[i] = def_path[i];
        np->file_path[i] = '\0';
        np->has_file_path = 1;
    }

    vfs_file_t* f = vfs_open(np->file_path, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    if (!f) {
        ksprintf(np->status_text, "Save failed (Read-only FS or invalid path)");
        return;
    }

    int64_t written = vfs_write(f, np->text_buf, np->text_len);
    vfs_close(f);

    if (written == (int64_t)np->text_len) {
        np->is_modified = 0;
        ksprintf(np->status_text, "Saved %llu bytes to %s", (uint64_t)written, np->file_path);
        notepad_update_title(np);
    } else {
        ksprintf(np->status_text, "Error: Partial or failed write");
    }
}

static void notepad_on_key(const struct window* win, char key) {
    (void)win;
    if (!g_np || !g_np->text_buf) return;

    if (key == '\b' || key == 0x7F) {
        if (g_np->text_len > 0) {
            g_np->text_len--;
            g_np->text_buf[g_np->text_len] = '\0';
            if (!g_np->is_modified) {
                g_np->is_modified = 1;
                notepad_update_title(g_np);
            }
        }
        return;
    }

    if (key == '\r' || key == '\n') {
        if (g_np->text_len + 1 < NOTEPAD_MAX_TEXT) {
            g_np->text_buf[g_np->text_len++] = '\n';
            g_np->text_buf[g_np->text_len] = '\0';
            if (!g_np->is_modified) {
                g_np->is_modified = 1;
                notepad_update_title(g_np);
            }
        }
        return;
    }

    if (key == '\t') {
        for (int s = 0; s < 4 && g_np->text_len + 1 < NOTEPAD_MAX_TEXT; s++) {
            g_np->text_buf[g_np->text_len++] = ' ';
        }
        g_np->text_buf[g_np->text_len] = '\0';
        g_np->is_modified = 1;
        notepad_update_title(g_np);
        return;
    }

    if ((unsigned char)key >= 32 && (unsigned char)key <= 126) {
        if (g_np->text_len + 1 < NOTEPAD_MAX_TEXT) {
            g_np->text_buf[g_np->text_len++] = key;
            g_np->text_buf[g_np->text_len] = '\0';
            if (!g_np->is_modified) {
                g_np->is_modified = 1;
                notepad_update_title(g_np);
            }
        }
    }
}

static void notepad_on_draw(const struct window* win, int body_x, int body_y, int body_w, int body_h) {
    (void)body_x; (void)body_y; (void)body_w; (void)body_h;
    if (!g_np || !g_np->text_buf) return;



    int w = win->width;
    int h = win->height - 25;

    draw_window_rect(win, 0, 0, w, h, 255, 255, 255, 255);

    draw_window_gradient_rect_vertical(win, 0, 0, w, NOTEPAD_TOOLBAR_H, 0xFFF2F4F8, 0xFFDCE2EC);
    draw_window_line(win, 0, NOTEPAD_TOOLBAR_H - 1, w, NOTEPAD_TOOLBAR_H - 1, 160, 170, 185, 255);

    draw_window_button(win, 0, 0, &g_np->btn_new);
    draw_window_button(win, 0, 0, &g_np->btn_save);

    g_np->btn_scroll_up.rel_x   = w - 58;
    g_np->btn_scroll_down.rel_x = w - 30;
    draw_window_button(win, 0, 0, &g_np->btn_scroll_up);
    draw_window_button(win, 0, 0, &g_np->btn_scroll_down);

    int text_top = NOTEPAD_TOOLBAR_H + 6;
    int text_bottom = h - NOTEPAD_STATUS_H - 4;
    int max_visible_lines = (text_bottom - text_top) / NOTEPAD_LINE_H;

    char line_buf[1024];
    int current_line = 0;
    int drawn_lines = 0;
    size_t pos = 0;

    while (pos <= g_np->text_len) {
        size_t l_len = 0;
        int is_last_line = 0;

        while (pos < g_np->text_len && g_np->text_buf[pos] != '\n') {
            if (g_np->text_buf[pos] != '\r' && l_len + 2 < sizeof(line_buf)) {
                line_buf[l_len++] = g_np->text_buf[pos];
            }
            pos++;
        }

        if (pos == g_np->text_len) {
            is_last_line = 1;
            line_buf[l_len++] = '|';
        }
        line_buf[l_len] = '\0';

        if (current_line >= g_np->scroll_line && drawn_lines < max_visible_lines) {
            int y = text_top + drawn_lines * NOTEPAD_LINE_H;
            win_printf(win, 8, y, 15, 15, 15, 255, "%s", line_buf);
            drawn_lines++;
        }

        current_line++;
        if (is_last_line) break;
        pos++;
    }

    int sb_y = h - NOTEPAD_STATUS_H;
    draw_window_rect(win, 0, sb_y, w, NOTEPAD_STATUS_H, 236, 233, 216, 255);
    draw_window_line(win, 0, sb_y, w, sb_y, 172, 168, 153, 255);
    win_printf(win, 8, sb_y + 4, 40, 40, 40, 255, "%s | Len: %llu", g_np->status_text, (uint64_t)g_np->text_len);
}

static void notepad_on_mouse(const struct window* win, int click_x, int click_y, int is_left_pressed) {
    (void)win;
    if (!g_np) return;

    if (is_button_clicked(&g_np->btn_new, click_x, click_y, is_left_pressed)) {
        g_np->text_len = 0;
        g_np->text_buf[0] = '\0';
        g_np->has_file_path = 0;
        g_np->is_modified = 0;
        g_np->scroll_line = 0;
        ksprintf(g_np->status_text, "New document");
        notepad_update_title(g_np);
        return;
    }

    if (is_button_clicked(&g_np->btn_save, click_x, click_y, is_left_pressed)) {
        notepad_save_file(g_np);
        return;
    }

    if (is_button_clicked(&g_np->btn_scroll_up, click_x, click_y, is_left_pressed)) {
        if (g_np->scroll_line > 0) g_np->scroll_line--;
        return;
    }

    if (is_button_clicked(&g_np->btn_scroll_down, click_x, click_y, is_left_pressed)) {
        g_np->scroll_line++;
        return;
    }

    int just_clicked = (is_left_pressed && !g_np->prev_left_pressed);
    g_np->prev_left_pressed = is_left_pressed;
    if (!just_clicked) return;
}

void open_notepad(const char* file_path) {
    if (!g_np) {
        g_np = (notepad_state_t*)kmalloc(sizeof(notepad_state_t));
        memset(g_np, 0, sizeof(notepad_state_t));
        g_np->text_buf = (char*)kmalloc(NOTEPAD_MAX_TEXT);
    }

    g_np->text_len = 0;
    g_np->text_buf[0] = '\0';
    g_np->has_file_path = 0;
    g_np->is_modified = 0;
    g_np->scroll_line = 0;
    g_np->prev_left_pressed = 0;

    g_np->btn_new         = (button_t){ .rel_x = 6,   .rel_y = 5, .width = 50, .height = 24, .text = "New" };
    g_np->btn_save        = (button_t){ .rel_x = 62,  .rel_y = 5, .width = 55, .height = 24, .text = "Save" };
    g_np->btn_scroll_up   = (button_t){ .rel_x = 400, .rel_y = 5, .width = 24, .height = 24, .text = "^" };
    g_np->btn_scroll_down = (button_t){ .rel_x = 428, .rel_y = 5, .width = 24, .height = 24, .text = "v" };

    g_np->window_id = createWindow(200, 120, 480, 340, "Untitled.txt - Notepad", notepad_on_draw, notepad_on_mouse);
    set_window_key_callback(g_np->window_id, notepad_on_key);

    if (file_path && file_path[0] != '\0') {
        notepad_load_file(g_np, file_path);
    } else {
        ksprintf(g_np->status_text, "Ready");
        notepad_update_title(g_np);
    }
}