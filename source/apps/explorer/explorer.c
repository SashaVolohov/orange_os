#include "explorer.h"
#include "notepad.h"
#include "vfs.h"
#include "core.h"

#define MAX_DIR_ENTRIES 128
#define ITEM_ROW_HEIGHT 22
#define TOOLBAR_HEIGHT  36
#define STATUSBAR_HEIGHT 22

typedef struct {
    int window_id;
    char current_path[256];

    vfs_dirent_t entries[MAX_DIR_ENTRIES];
    int entry_count;
    int selected_idx;
    int scroll_offset;

    button_t btn_up;
    button_t btn_refresh;
    button_t btn_scroll_up;
    button_t btn_scroll_down;

    int prev_left_pressed;
    char status_text[128];
} explorer_state_t;

static explorer_state_t* g_exp = NULL;

static void sort_entries(vfs_dirent_t* list, int count) {
    for (int i = 0; i < count - 1; i++) {
        for (int j = 0; j < count - i - 1; j++) {
            int swap = 0;
            if (list[j].type != VFS_TYPE_DIR && list[j + 1].type == VFS_TYPE_DIR) {
                swap = 1;
            } else if (list[j].type == list[j + 1].type) {
                const char* a = list[j].name;
                const char* b = list[j + 1].name;
                while (*a && *b && *a == *b) { a++; b++; }
                if ((unsigned char)*a > (unsigned char)*b) swap = 1;
            }
            if (swap) {
                vfs_dirent_t tmp = list[j];
                list[j] = list[j + 1];
                list[j + 1] = tmp;
            }
        }
    }
}

static char title[300];

static void explorer_load_dir(explorer_state_t* exp, const char* path) {
    char norm_path[256];
    if (vfs_normalize_path(exp->current_path, path, norm_path, sizeof(norm_path)) != 0) {
        return;
    }

    vfs_file_t* dir = vfs_open(norm_path, VFS_O_RDONLY | VFS_O_DIRECTORY);
    if (!dir) {
        ksprintf(exp->status_text, "Error: Cannot open %s", norm_path);
        return;
    }

    int i = 0;
    for (; norm_path[i] && i + 1 < (int)sizeof(exp->current_path); i++) {
        exp->current_path[i] = norm_path[i];
    }
    exp->current_path[i] = '\0';

    exp->entry_count = 0;
    exp->selected_idx = -1;
    exp->scroll_offset = 0;

    vfs_dirent_t ent;
    while (exp->entry_count < MAX_DIR_ENTRIES && vfs_readdir(dir, &ent) > 0) {
        exp->entries[exp->entry_count++] = ent;
    }
    vfs_close(dir);

    sort_entries(exp->entries, exp->entry_count);

    ksprintf(exp->status_text, "Objects: %d | Path: %s", exp->entry_count, exp->current_path);
    if (exp->window_id >= 0) {
        ksprintf(title, "File Explorer - %s", exp->current_path);
        set_window_title(exp->window_id, title);
    }
}

static void draw_item_icon(const window_t* win, int x, int y, vfs_entry_type_t type) {
    if (type == VFS_TYPE_DIR) {
        draw_window_rect(win, x, y + 2, 7, 3, 230, 180, 40, 255);
        draw_window_rect(win, x, y + 4, 15, 10, 250, 205, 65, 255);
        draw_window_line(win, x, y + 4, x + 15, y + 4, 255, 235, 130, 255);
    } else {
        draw_window_rect(win, x + 2, y + 2, 11, 13, 245, 245, 250, 255);
        draw_window_line(win, x + 2, y + 2, x + 12, y + 2, 120, 130, 150, 255);
        draw_window_line(win, x + 2, y + 14, x + 12, y + 14, 120, 130, 150, 255);
        draw_window_line(win, x + 2, y + 2, x + 2, y + 14, 120, 130, 150, 255);
        draw_window_line(win, x + 12, y + 2, x + 12, y + 14, 120, 130, 150, 255);
        draw_window_line(win, x + 4, y + 6, x + 10, y + 6, 100, 140, 200, 255);
        draw_window_line(win, x + 4, y + 9, x + 10, y + 9, 100, 140, 200, 255);
    }
}

static void explorer_on_draw(const struct window* win, int body_x, int body_y, int body_w, int body_h) {
    (void)body_x; (void)body_y; (void)body_w; (void)body_h;
    if (!g_exp) return;

    int w = win->width;
    int h = win->height - 25;

    draw_window_rect(win, 0, 0, w, h, 255, 255, 255, 255);

    draw_window_gradient_rect_vertical(win, 0, 0, w, TOOLBAR_HEIGHT, 0xFFE8EEF5, 0xFFD0DCEB);
    draw_window_line(win, 0, TOOLBAR_HEIGHT - 1, w, TOOLBAR_HEIGHT - 1, 150, 165, 185, 255);

    draw_window_button(win, 0, 0, &g_exp->btn_up);
    draw_window_button(win, 0, 0, &g_exp->btn_refresh);

    int addr_x = 135;
    int addr_w = w - addr_x - 65;
    if (addr_w > 40) {
        draw_window_rect(win, addr_x, 6, addr_w, 24, 255, 255, 255, 255);
        draw_window_line(win, addr_x, 6, addr_x + addr_w, 6, 130, 145, 165, 255);
        draw_window_line(win, addr_x, 29, addr_x + addr_w, 29, 130, 145, 165, 255);
        win_printf(win, addr_x + 6, 10, 20, 20, 20, 255, "%s", g_exp->current_path);
    }

    g_exp->btn_scroll_up.rel_x   = w - 58;
    g_exp->btn_scroll_down.rel_x = w - 30;
    draw_window_button(win, 0, 0, &g_exp->btn_scroll_up);
    draw_window_button(win, 0, 0, &g_exp->btn_scroll_down);

    int list_top = TOOLBAR_HEIGHT + 2;
    int list_bottom = h - STATUSBAR_HEIGHT - 2;
    int visible_rows = (list_bottom - list_top) / ITEM_ROW_HEIGHT;

    for (int row = 0; row < visible_rows; row++) {
        int idx = g_exp->scroll_offset + row;
        if (idx >= g_exp->entry_count) break;

        int row_y = list_top + row * ITEM_ROW_HEIGHT;
        vfs_dirent_t* item = &g_exp->entries[idx];

        int is_selected = (idx == g_exp->selected_idx);
        if (is_selected) {
            draw_window_rect(win, 4, row_y, w - 8, ITEM_ROW_HEIGHT - 1, 49, 106, 197, 255);
        }

        draw_item_icon(win, 10, row_y + 3, item->type);

        uint8_t tr = is_selected ? 255 : 20;
        uint8_t tg = is_selected ? 255 : 20;
        uint8_t tb = is_selected ? 255 : 20;

        win_printf(win, 32, row_y + 4, tr, tg, tb, 255, "%s", item->name);

        if (item->type == VFS_TYPE_DIR) {
            win_printf(win, w - 110, row_y + 4, tr, tg, tb, 255, "<DIR>");
        } else {
            win_printf(win, w - 110, row_y + 4, tr, tg, tb, 255, "%llu B", item->size);
        }
    }

    int sb_y = h - STATUSBAR_HEIGHT;
    draw_window_rect(win, 0, sb_y, w, STATUSBAR_HEIGHT, 236, 233, 216, 255);
    draw_window_line(win, 0, sb_y, w, sb_y, 172, 168, 153, 255);
    win_printf(win, 8, sb_y + 4, 40, 40, 40, 255, "%s", g_exp->status_text);
}

static uint8_t has_elf_extension(const char* filename) {
    if (!filename) return 0;
    
    size_t len = 0;
    while (filename[len] != '\0') len++;
    
    if (len < 4) return 0;
    
    const char* ext = filename + len - 4;
    return (ext[0] == '.') &&
           (ext[1] == 'e' || ext[1] == 'E') &&
           (ext[2] == 'l' || ext[2] == 'L') &&
           (ext[3] == 'f' || ext[3] == 'F');
}

static void explorer_on_mouse(const struct window* win, int click_x, int click_y, int is_left_pressed) {
    if (!g_exp) return;

    if (is_button_clicked(&g_exp->btn_up, click_x, click_y, is_left_pressed)) {
        explorer_load_dir(g_exp, "..");
        return;
    }
    if (is_button_clicked(&g_exp->btn_refresh, click_x, click_y, is_left_pressed)) {
        explorer_load_dir(g_exp, ".");
        return;
    }
    if (is_button_clicked(&g_exp->btn_scroll_up, click_x, click_y, is_left_pressed)) {
        if (g_exp->scroll_offset > 0) g_exp->scroll_offset--;
        return;
    }
    if (is_button_clicked(&g_exp->btn_scroll_down, click_x, click_y, is_left_pressed)) {
        if (g_exp->scroll_offset + 1 < g_exp->entry_count) g_exp->scroll_offset++;
        return;
    }

    int just_clicked = (is_left_pressed && !g_exp->prev_left_pressed);
    g_exp->prev_left_pressed = is_left_pressed;
    if (!just_clicked) return;

    int list_top = TOOLBAR_HEIGHT + 2;
    int list_bottom = win->height - STATUSBAR_HEIGHT - 2;

    if (click_y >= list_top && click_y < list_bottom) {
        int row = (click_y - list_top) / ITEM_ROW_HEIGHT;
        int idx = g_exp->scroll_offset + row;

        if (idx >= 0 && idx < g_exp->entry_count) {
            vfs_dirent_t* item = &g_exp->entries[idx];

            if (g_exp->selected_idx == idx) {
                if (item->type == VFS_TYPE_DIR) {
                    explorer_load_dir(g_exp, item->name);
                } else {
                    char full_file_path[1024];
                    vfs_normalize_path(g_exp->current_path, item->name, full_file_path, sizeof(full_file_path));

                    if (has_elf_extension(item->name)) {
                        void* elf_buf = NULL;
                        size_t elf_size = 0;

                        int read_bytes = vfs_read_entire_file(full_file_path, &elf_buf, &elf_size);
                        if (read_bytes > 0 && elf_buf != NULL) {
                            int64_t pid = CreateUserProcess((uint8_t*)elf_buf, item->name);
                            
                            kfree(elf_buf);

                            if (pid >= 0) {
                                ksprintf(g_exp->status_text, "Started: %s (PID %lld)", item->name, pid);
                            } else {
                                ksprintf(g_exp->status_text, "Failed to start: %s (err %lld)", item->name, pid);
                            }
                        } else {
                            ksprintf(g_exp->status_text, "Read error: %s", item->name);
                        }
                    } else {
                        ksprintf(g_exp->status_text, "File: %s (%llu bytes)", item->name, item->size);
                        open_notepad(full_file_path);
                    }
                }
            } else {
                g_exp->selected_idx = idx;
                ksprintf(g_exp->status_text, "Selected: %s (%llu bytes)", item->name, item->size);
            }
        }
    }
}

void open_file_explorer(const char* initial_path) {
    if (!g_exp) {
        g_exp = (explorer_state_t*)kmalloc(sizeof(explorer_state_t));
        memset(g_exp, 0, sizeof(explorer_state_t));
    }

    g_exp->current_path[0] = '/';
    g_exp->current_path[1] = '\0';
    g_exp->prev_left_pressed = 0;

    g_exp->btn_up          = (button_t){ .rel_x = 6,   .rel_y = 6, .width = 50, .height = 24, .text = "Up" };
    g_exp->btn_refresh     = (button_t){ .rel_x = 62,  .rel_y = 6, .width = 65, .height = 24, .text = "Refresh" };
    g_exp->btn_scroll_up   = (button_t){ .rel_x = 420, .rel_y = 6, .width = 24, .height = 24, .text = "^" };
    g_exp->btn_scroll_down = (button_t){ .rel_x = 448, .rel_y = 6, .width = 24, .height = 24, .text = "v" };

    g_exp->window_id = createWindow(140, 90, 500, 360, "File Explorer", explorer_on_draw, explorer_on_mouse);
    explorer_load_dir(g_exp, initial_path ? initial_path : "/");
}