#include "core.h"
#include "registry.h"

#include <stdint.h>
#include <stddef.h>

#define MAX_TREE_ITEMS   64
#define MAX_VALUE_ITEMS  64
#define MAX_PATH_LEN     256
#define MAX_NAME_LEN     64
#define MAX_INPUT_LEN    128

typedef enum {
    INPUT_NONE = 0,
    INPUT_NEW_KEY,
    INPUT_NEW_VAL_NAME,
    INPUT_NEW_VAL_DATA,
    INPUT_EDIT_VAL_DATA
} regedit_input_mode_t;

typedef struct {
    char name[MAX_NAME_LEN];
    reg_key_t* root_ptr;
} tree_entry_t;

typedef struct {
    char name[MAX_NAME_LEN];
    reg_type_t type;
    uint32_t data_size;
    char preview[64];
} value_entry_t;

typedef struct {
    int win_id;

    reg_key_t* current_root;
    char current_path[MAX_PATH_LEN];

    tree_entry_t tree_items[MAX_TREE_ITEMS];
    int tree_count;
    int selected_tree_idx;
    int tree_scroll;

    value_entry_t value_items[MAX_VALUE_ITEMS];
    int value_count;
    int selected_value_idx;
    int value_scroll;

    regedit_input_mode_t input_mode;
    char input_buf[MAX_INPUT_LEN];
    int input_len;
    char temp_val_name[MAX_NAME_LEN];
    reg_type_t new_val_type;

    button_t btn_up;
    button_t btn_new_key;
    button_t btn_new_val;
    button_t btn_edit_val;
    button_t btn_del;
    button_t btn_save;

    char status_msg[80];
} regedit_state_t;

static regedit_state_t* g_regedit = NULL;

static void re_strcat(char* dst, const char* src, size_t max_len) {
    size_t dlen = strlen(dst);
    size_t i = 0;
    if (dlen >= max_len - 1) return;
    while (src[i] && (dlen + i) < max_len - 1) {
        dst[dlen + i] = src[i];
        i++;
    }
    dst[dlen + i] = '\0';
}

static void re_strcpy(char* dst, const char* src, size_t max_len) {
    size_t i = 0;
    if (max_len == 0) return;
    while (src[i] && i < max_len - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}


static const char* reg_type_to_str(reg_type_t t) {
    switch (t) {
        case REG_SZ:     return "REG_SZ";
        case REG_DWORD:  return "REG_DWORD";
        case REG_QWORD:  return "REG_QWORD";
        case REG_BINARY: return "REG_BINARY";
        default:         return "REG_NONE";
    }
}

static void format_u64_hex(uint64_t val, char* out, int digits) {
    const char* hex = "0123456789ABCDEF";
    out[0] = '0';
    out[1] = 'x';
    for (int i = 0; i < digits; i++) {
        int shift = (digits - 1 - i) * 4;
        out[2 + i] = hex[(val >> shift) & 0xF];
    }
    out[2 + digits] = '\0';
}

static void format_value_preview(reg_type_t type, const uint8_t* data, uint32_t size, char* out, size_t out_max) {
    if (size == 0 || !data) {
        re_strcpy(out, "(value not set)", out_max);
        return;
    }

    if (type == REG_SZ) {
        re_strcpy(out, (const char*)data, out_max);
    } else if (type == REG_DWORD && size >= 4) {
        uint32_t v = *(const uint32_t*)data;
        format_u64_hex(v, out, 8);
    } else if (type == REG_QWORD && size >= 8) {
        uint64_t v = *(const uint64_t*)data;
        format_u64_hex(v, out, 16);
    } else {
        const char* hex = "0123456789ABCDEF";
        size_t pos = 0;
        uint32_t limit = (size > 12) ? 12 : size;
        for (uint32_t i = 0; i < limit && pos + 3 < out_max; i++) {
            out[pos++] = hex[(data[i] >> 4) & 0xF];
            out[pos++] = hex[data[i] & 0xF];
            out[pos++] = ' ';
        }
        if (size > limit && pos + 3 < out_max) {
            out[pos++] = '.';
            out[pos++] = '.';
            out[pos++] = '.';
        }
        out[pos] = '\0';
    }
}

static uint64_t parse_u64(const char* s) {
    uint64_t res = 0;
    int base = 10;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    }
    while (*s) {
        char c = *s++;
        uint64_t digit = 0;
        if (c >= '0' && c <= '9') digit = (uint64_t)(c - '0');
        else if (base == 16 && c >= 'a' && c <= 'f') digit = (uint64_t)(c - 'a' + 10);
        else if (base == 16 && c >= 'A' && c <= 'F') digit = (uint64_t)(c - 'A' + 10);
        else break;
        res = res * (uint64_t)base + digit;
    }
    return res;
}

static const char* get_root_label(reg_key_t* root) {
    if (root == HKEY_LOCAL_MACHINE) return "HKEY_LOCAL_MACHINE";
    if (root == HKEY_CURRENT_USER)  return "HKEY_CURRENT_USER";
    if (root == HKEY_CLASSES_ROOT)  return "HKEY_CLASSES_ROOT";
    return "Computer";
}

static void regedit_refresh(regedit_state_t* st) {
    st->tree_count = 0;
    st->value_count = 0;
    st->selected_tree_idx = -1;
    st->selected_value_idx = -1;
    st->tree_scroll = 0;
    st->value_scroll = 0;

    if (st->current_root == NULL) {
        re_strcpy(st->tree_items[0].name, "HKEY_LOCAL_MACHINE", MAX_NAME_LEN);
        st->tree_items[0].root_ptr = HKEY_LOCAL_MACHINE;

        re_strcpy(st->tree_items[1].name, "HKEY_CURRENT_USER", MAX_NAME_LEN);
        st->tree_items[1].root_ptr = HKEY_CURRENT_USER;

        re_strcpy(st->tree_items[2].name, "HKEY_CLASSES_ROOT", MAX_NAME_LEN);
        st->tree_items[2].root_ptr = HKEY_CLASSES_ROOT;

        st->tree_count = 3;
        return;
    }

    reg_key_t* hkey = NULL;
    if (reg_open_key(st->current_root, st->current_path, &hkey) != REG_SUCCESS) {
        re_strcpy(st->status_msg, "Error: Key not found", sizeof(st->status_msg));
        return;
    }

    uint32_t idx = 0;
    while (st->tree_count < MAX_TREE_ITEMS) {
        uint32_t name_len = MAX_NAME_LEN;
        int res = reg_enum_key(hkey, idx, st->tree_items[st->tree_count].name, &name_len);
        if (res == REG_ERR_NO_MORE_ITEMS) break;
        if (res == REG_SUCCESS) {
            st->tree_items[st->tree_count].root_ptr = NULL;
            st->tree_count++;
        }
        idx++;
    }

    uint8_t raw_buf[128];
    idx = 0;
    while (st->value_count < MAX_VALUE_ITEMS) {
        value_entry_t* ve = &st->value_items[st->value_count];
        uint32_t name_len = MAX_NAME_LEN;
        uint32_t data_size = sizeof(raw_buf);

        int res = reg_enum_value(hkey, idx, ve->name, &name_len, &ve->type, raw_buf, &data_size);
        if (res == REG_ERR_NO_MORE_ITEMS) break;

        if (res == REG_SUCCESS || res == REG_ERR_BUFFER_SMALL) {
            if (name_len == 0) re_strcpy(ve->name, "(Default)", MAX_NAME_LEN);
            ve->data_size = data_size;
            if (res == REG_SUCCESS) {
                format_value_preview(ve->type, raw_buf, data_size, ve->preview, sizeof(ve->preview));
            } else {
                re_strcpy(ve->preview, "<large binary data>", sizeof(ve->preview));
            }
            st->value_count++;
        }
        idx++;
    }
}

static void regedit_navigate_up(regedit_state_t* st) {
    if (st->current_root == NULL) return;

    if (st->current_path[0] == '\0') {
        st->current_root = NULL;
    } else {
        int last_slash = -1;
        for (int i = 0; st->current_path[i]; i++) {
            if (st->current_path[i] == '\\') last_slash = i;
        }
        if (last_slash >= 0) st->current_path[last_slash] = '\0';
        else st->current_path[0] = '\0';
    }
    regedit_refresh(st);
}

static void regedit_enter_subkey(regedit_state_t* st, int idx) {
    if (idx < 0 || idx >= st->tree_count) return;

    if (st->current_root == NULL) {
        st->current_root = st->tree_items[idx].root_ptr;
        st->current_path[0] = '\0';
    } else {
        if (st->current_path[0] != '\0') {
            re_strcat(st->current_path, "\\", MAX_PATH_LEN);
        }
        re_strcat(st->current_path, st->tree_items[idx].name, MAX_PATH_LEN);
    }
    regedit_refresh(st);
}

static void regedit_on_draw(const window_t* win, int body_x, int body_y, int body_w, int body_h) {
    regedit_state_t* st = g_regedit;
    if (!st) return;

    draw_window_rect(win, 0, 0, win->width, win->height, 240, 240, 240, 255);

    draw_window_gradient_rect_vertical(win, (uint32_t)0, (uint32_t)0, (uint32_t)win->width, 30, 0xFFEAF2FB, 0xFFC5D9F1);
    draw_window_line(win, 0, 0 + 30, 0 + win->width, 0 + 30, 150, 170, 195, 255);

    draw_window_button(win, 0, 0, &st->btn_up);
    draw_window_button(win, 0, 0, &st->btn_new_key);
    draw_window_button(win, 0, 0, &st->btn_new_val);
    draw_window_button(win, 0, 0, &st->btn_edit_val);
    draw_window_button(win, 0, 0, &st->btn_del);
    draw_window_button(win, 0, 0, &st->btn_save);

    int addr_y = 0 + 34;
    draw_window_rect(win, 0 + 4, addr_y, win->width - 8, 20, 255, 255, 255, 255);
    draw_window_line(win, 0 + 4, addr_y, 0 + win->width - 4, addr_y, 160, 160, 160, 255);
    draw_window_line(win, 0 + 4, addr_y + 20, 0 + win->width - 4, addr_y + 20, 160, 160, 160, 255);

    if (st->current_root == NULL) {
        win_printf(win, 0 + 10, addr_y + 5, 20, 20, 20, 255, "Computer");
    } else if (st->current_path[0] == '\0') {
        win_printf(win, 0 + 10, addr_y + 5, 20, 20, 20, 255, "Computer\\%s", get_root_label(st->current_root));
    } else {
        win_printf(win, 0 + 10, addr_y + 5, 20, 20, 20, 255, "Computer\\%s\\%s", get_root_label(st->current_root), st->current_path);
    }
    int pane_y = 0 + 58;
    int status_h = (st->input_mode != INPUT_NONE) ? 42 : 20;
    int pane_h = win->height - 30 - 58 - status_h - 4;
    int left_w = (win->width * 36) / 100;
    int right_x = 0 + left_w + 6;
    int right_w = win->width - left_w - 10;

    draw_window_rect(win, 0 + 4, pane_y, left_w, pane_h, 255, 255, 255, 255);
    draw_window_rect(win, 0 + 4, pane_y, left_w, 18, 225, 232, 240, 255);
    win_printf(win, 0 + 10, pane_y + 4, 30, 40, 60, 255, "Keys (%d)", st->tree_count);
    int row_h = 18;
    int max_rows = (pane_h - 20) / row_h;
    for (int i = 0; i < max_rows; i++) {
        int item_idx = st->tree_scroll + i;
        if (item_idx >= st->tree_count) break;
        int ry = pane_y + 20 + i * row_h;
        if (item_idx == st->selected_tree_idx) {
            draw_window_rect(win, 0 + 5, ry, left_w - 2, row_h, 51, 153, 255, 255);
            win_printf(win, 0 + 10, ry + 4, 255, 255, 255, 255, "[+] %s", st->tree_items[item_idx].name);
        } else {
            win_printf(win, 0 + 10, ry + 4, 20, 20, 20, 255, "[+] %s", st->tree_items[item_idx].name);
        }
    }
    draw_window_rect(win, right_x, pane_y, right_w, pane_h, 255, 255, 255, 255);
    draw_window_rect(win, right_x, pane_y, right_w, 18, 225, 232, 240, 255);
    int col_type_x = right_x + (right_w * 35) / 100;
    int col_data_x = right_x + (right_w * 58) / 100;
    win_printf(win, right_x + 6, pane_y + 4, 30, 40, 60, 255, "Name");
    win_printf(win, col_type_x, pane_y + 4, 30, 40, 60, 255, "Type");
    win_printf(win, col_data_x, pane_y + 4, 30, 40, 60, 255, "Data");

    for (int i = 0; i < max_rows; i++) {
    int item_idx = st->value_scroll + i;
        if (item_idx >= st->value_count) break;
        int ry = pane_y + 20 + i * row_h;
        value_entry_t* ve = &st->value_items[item_idx];
        uint8_t tr = 20, tg = 20, tb = 20;
        if (item_idx == st->selected_value_idx) {
            draw_window_rect(win, right_x + 1, ry, right_w - 2, row_h, 51, 153, 255, 255);
            tr = 255; tg = 255; tb = 255;
        }

        win_printf(win, right_x + 6, ry + 4, tr, tg, tb, 255, "%s", ve->name);
        win_printf(win, col_type_x, ry + 4, tr, tg, tb, 255, "%s", reg_type_to_str(ve->type));
        win_printf(win, col_data_x, ry + 4, tr, tg, tb, 255, "%s", ve->preview);
    }

    int bottom_y = 0 + win->height - 30 - status_h;
    draw_window_line(win, 0, bottom_y, 0 + win->width, bottom_y, 170, 170, 170, 255);
    if (st->input_mode != INPUT_NONE) {
        draw_window_rect(win, 0 + 4, bottom_y + 3, win->width - 8, 36, 255, 250, 220, 255);
        const char* prompt = "Input:";
        if (st->input_mode == INPUT_NEW_KEY) prompt = "New Key Name (Enter to create, Esc to cancel):";
        else if (st->input_mode == INPUT_NEW_VAL_NAME) prompt = "New Value Name (prefix # for DWORD, e.g. #Count):";
        else if (st->input_mode == INPUT_NEW_VAL_DATA) prompt = "Enter Value Data:";
        else if (st->input_mode == INPUT_EDIT_VAL_DATA) prompt = "Edit Value Data:";
        win_printf(win, 0 + 8, bottom_y + 6, 40, 40, 40, 255, "%s", prompt);
        win_printf(win, 0 + 8, bottom_y + 21, 0, 50, 140, 255, "> %s_", st->input_buf);
    } else {
        win_printf(win, 0 + 8, bottom_y + 5, 60, 60, 60, 255, "%s", st->status_msg);
    }
}

static void start_input(regedit_state_t* st, regedit_input_mode_t mode, const char* initial) {
    st->input_mode = mode;
    if (initial) {
        re_strcpy(st->input_buf, initial, MAX_INPUT_LEN);
        st->input_len = (int)strlen(st->input_buf);
    } else {
        st->input_buf[0] = '\0';
        st->input_len = 0;
    }
}

static void regedit_on_mouse(const window_t* win, int click_x, int click_y, int is_left_pressed) {
    (void)win;
    regedit_state_t* st = g_regedit;
    if (!st) return;
    if (is_button_clicked(&st->btn_up, click_x, click_y, is_left_pressed)) {
        st->input_mode = INPUT_NONE;
        regedit_navigate_up(st);
    }
    if (is_button_clicked(&st->btn_new_key, click_x, click_y, is_left_pressed)) {
        if (st->current_root == NULL) {
            re_strcpy(st->status_msg, "Select a root hive first!", sizeof(st->status_msg));
        } else {
            start_input(st, INPUT_NEW_KEY, "");
        }
    }
    if (is_button_clicked(&st->btn_new_val, click_x, click_y, is_left_pressed)) {
        if (st->current_root == NULL) {
            re_strcpy(st->status_msg, "Select a root hive first!", sizeof(st->status_msg));
        } else {
            start_input(st, INPUT_NEW_VAL_NAME, "");
        }
    }
    if (is_button_clicked(&st->btn_edit_val, click_x, click_y, is_left_pressed)) {
        if (st->selected_value_idx >= 0 && st->selected_value_idx < st->value_count) {
            value_entry_t* ve = &st->value_items[st->selected_value_idx];
            re_strcpy(st->temp_val_name, ve->name, MAX_NAME_LEN);
            st->new_val_type = ve->type;
            start_input(st, INPUT_EDIT_VAL_DATA, (ve->type == REG_SZ) ? ve->preview : "");
        } else {
            re_strcpy(st->status_msg, "Select a value on the right first", sizeof(st->status_msg));
        }
    }

    if (is_button_clicked(&st->btn_del, click_x, click_y, is_left_pressed)) {
        if (st->current_root != NULL) {
            if (st->selected_value_idx >= 0 && st->selected_value_idx < st->value_count) {
                reg_key_t* hkey = NULL;
                if (reg_open_key(st->current_root, st->current_path, &hkey) == REG_SUCCESS) {
                    const char* vname = st->value_items[st->selected_value_idx].name;
                    reg_delete_value(hkey, (vname[0] == '(') ? "" : vname);
                    re_strcpy(st->status_msg, "Value deleted", sizeof(st->status_msg));
                    regedit_refresh(st);
                }
            }
            else if (st->selected_tree_idx >= 0 && st->selected_tree_idx < st->tree_count) {
                char del_path[MAX_PATH_LEN];
                re_strcpy(del_path, st->current_path, MAX_PATH_LEN);
                if (del_path[0] != '\0') re_strcat(del_path, "\\", MAX_PATH_LEN);
                re_strcat(del_path, st->tree_items[st->selected_tree_idx].name, MAX_PATH_LEN);
                if (reg_delete_key(st->current_root, del_path) == REG_SUCCESS) {
                    re_strcpy(st->status_msg, "Key deleted", sizeof(st->status_msg));
                    regedit_refresh(st);
                }
            }
        }
    }

    if (is_button_clicked(&st->btn_save, click_x, click_y, is_left_pressed)) {
        int ok = reg_system_save_all();
        if (ok == 0) re_strcpy(st->status_msg, "Hives saved to disk!", sizeof(st->status_msg));
        else re_strcpy(st->status_msg, "Save failed", sizeof(st->status_msg));
    }

    if(!is_left_pressed) return;

    int pane_y = 58;
    int list_start_y = pane_y + 20;
    int row_h = 18;
    if (click_y >= list_start_y) {
        int clicked_row = (click_y - list_start_y) / row_h;
        if (click_x < 235) {
            int idx = st->tree_scroll + clicked_row;
            if (idx >= 0 && idx < st->tree_count) {
            if (st->selected_tree_idx == idx) {
                regedit_enter_subkey(st, idx);
                } else {
                    st->selected_tree_idx = idx;
                    st->selected_value_idx = -1;
                }
            }
        } else {
            int idx = st->value_scroll + clicked_row;
            if (idx >= 0 && idx < st->value_count) {
                st->selected_value_idx = idx;
                st->selected_tree_idx = -1;
            }
        }
    }
}

static void commit_value_write(regedit_state_t* st) {
    reg_key_t* hkey = NULL;
    if (reg_open_key(st->current_root, st->current_path, &hkey) != REG_SUCCESS) return;
    const char* name = (st->temp_val_name[0] == '(') ? "" : st->temp_val_name;
    if (st->new_val_type == REG_DWORD) {
        uint32_t val32 = (uint32_t)parse_u64(st->input_buf);
        reg_set_value(hkey, name, REG_DWORD, &val32, sizeof(val32));
    } else if (st->new_val_type == REG_QWORD) {
        uint64_t val64 = parse_u64(st->input_buf);
        reg_set_value(hkey, name, REG_QWORD, &val64, sizeof(val64));
    } else {
        uint32_t len = (uint32_t)strlen(st->input_buf) + 1;
        reg_set_value(hkey, name, REG_SZ, st->input_buf, len);
    }
}

static void regedit_on_key(const window_t* win, char key) {
    (void)win;
    regedit_state_t* st = g_regedit;
    if (!st) return;
    if (st->input_mode != INPUT_NONE) {
        if (key == 27) {
            st->input_mode = INPUT_NONE;
            re_strcpy(st->status_msg, "Cancelled", sizeof(st->status_msg));
            return;
        }
        if (key == '\b' || key == 127) {
            if (st->input_len > 0) {
                st->input_len--;
                st->input_buf[st->input_len] = '\0';
            }
            return;
        }

        if (key == '\n' || key == '\r') {
            if (st->input_mode == INPUT_NEW_KEY && st->input_len > 0) {
                char new_path[MAX_PATH_LEN];
                re_strcpy(new_path, st->current_path, MAX_PATH_LEN);
                if (new_path[0] != '\0') re_strcat(new_path, "\\", MAX_PATH_LEN);
                re_strcat(new_path, st->input_buf, MAX_PATH_LEN);
                reg_key_t* created = NULL;
                if (reg_create_key(st->current_root, new_path, &created) == REG_SUCCESS) {
                    re_strcpy(st->status_msg, "Subkey created", sizeof(st->status_msg));
                }
                st->input_mode = INPUT_NONE;
                regedit_refresh(st);
            }
            else if (st->input_mode == INPUT_NEW_VAL_NAME && st->input_len > 0) {
                if (st->input_buf[0] == '#') {
                    st->new_val_type = REG_DWORD;
                    re_strcpy(st->temp_val_name, st->input_buf + 1, MAX_NAME_LEN);
                } else {
                    st->new_val_type = REG_SZ;
                    re_strcpy(st->temp_val_name, st->input_buf, MAX_NAME_LEN);
                }
                start_input(st, INPUT_NEW_VAL_DATA, "");
            }
            else if (st->input_mode == INPUT_NEW_VAL_DATA || st->input_mode == INPUT_EDIT_VAL_DATA) {
                commit_value_write(st);
                st->input_mode = INPUT_NONE;
                re_strcpy(st->status_msg, "Value updated", sizeof(st->status_msg));
                regedit_refresh(st);
            }
            return;
        }

        if (key >= 32 && key <= 126 && st->input_len < MAX_INPUT_LEN - 1) {
            st->input_buf[st->input_len++] = key;
            st->input_buf[st->input_len] = '\0';
        }
        return;
    }
    if (key == '\b') {
        regedit_navigate_up(st);
    } else if ((key == '\n' || key == '\r') && st->selected_tree_idx >= 0) {
        regedit_enter_subkey(st, st->selected_tree_idx);
    }
}

void open_regedit() {
    if (!g_regedit) {
        g_regedit = (regedit_state_t*)kmalloc(sizeof(regedit_state_t));
        if (!g_regedit) return;
    }

    g_regedit->current_root = NULL;
    g_regedit->current_path[0] = '\0';
    g_regedit->input_mode = INPUT_NONE;
    re_strcpy(g_regedit->status_msg, "Click key twice to open, Backspace to go Up", sizeof(g_regedit->status_msg));

    g_regedit->btn_up       = (button_t){ .rel_x = 6,   .rel_y = 4, .width = 42, .height = 22, .text = "Up" };
    g_regedit->btn_new_key  = (button_t){ .rel_x = 54,  .rel_y = 4, .width = 68, .height = 22, .text = "New Key" };
    g_regedit->btn_new_val  = (button_t){ .rel_x = 128, .rel_y = 4, .width = 76, .height = 22, .text = "New Val" };
    g_regedit->btn_edit_val = (button_t){ .rel_x = 210, .rel_y = 4, .width = 52, .height = 22, .text = "Edit" };
    g_regedit->btn_del      = (button_t){ .rel_x = 268, .rel_y = 4, .width = 60, .height = 22, .text = "Delete" };
    g_regedit->btn_save     = (button_t){ .rel_x = 334, .rel_y = 4, .width = 56, .height = 22, .text = "Save" };
    
    regedit_refresh(g_regedit);
    
    int id = createWindow(80, 60, 640, 420, "Registry Editor - OrangeOS", regedit_on_draw, regedit_on_mouse);
    if (id >= 0) {
        g_regedit->win_id = id;
        set_window_key_callback(id, regedit_on_key);
    }
}