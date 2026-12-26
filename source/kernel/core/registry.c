#include "registry.h"
#include "core.h"

spinlock_t reg_lock;

static reg_key_t* root_hklm = NULL;
static reg_key_t* root_hkcu = NULL;
static reg_key_t* root_hkcr = NULL;

static char to_lower_ascii(char c) {
    if (c >= 'A' && c <= 'Z') return c + ('a' - 'A');
    return c;
}

static int seg_equals_icase(const char* key_name, const char* seg, size_t seg_len) {
    for (size_t i = 0; i < seg_len; i++) {
        if (key_name[i] == '\0') return 0;
        if (to_lower_ascii(key_name[i]) != to_lower_ascii(seg[i])) return 0;
    }
    return key_name[seg_len] == '\0';
}

static int str_equals_icase(const char* a, const char* b) {
    while (*a && *b) {
        if (to_lower_ascii(*a) != to_lower_ascii(*b)) return 0;
        a++;
        b++;
    }
    return *a == *b;
}

static char* k_strndup(const char* s, size_t len) {
    char* copy = (char*)kmalloc(len + 1);
    if (!copy) return NULL;
    memcpy(copy, s, len);
    copy[len] = '\0';
    return copy;
}

reg_key_t* resolve_root(reg_key_t* root) {
    if (root == HKEY_LOCAL_MACHINE) return root_hklm;
    if (root == HKEY_CURRENT_USER)  return root_hkcu;
    if (root == HKEY_CLASSES_ROOT)  return root_hkcr;
    return root;
}

reg_key_t* alloc_key_node(const char* name, size_t name_len, reg_key_t* parent) {
    reg_key_t* k = (reg_key_t*)kmalloc(sizeof(reg_key_t));
    if (!k) return NULL;

    k->name = k_strndup(name, name_len);
    if (!k->name) {
        kfree(k);
        return NULL;
    }

    k->parent = parent;
    k->children = NULL;
    k->next = NULL;
    k->values = NULL;
    k->dirty = 1;
    return k;
}

static void mark_hive_dirty(reg_key_t* key) {
    while (key) {
        key->dirty = 1;
        key = key->parent;
    }
}

reg_key_t* find_child_segment(reg_key_t* parent, const char* seg, size_t seg_len) {
    reg_key_t* curr = parent->children;
    while (curr) {
        if (seg_equals_icase(curr->name, seg, seg_len)) {
            return curr;
        }
        curr = curr->next;
    }
    return NULL;
}

static int traverse_path(reg_key_t* root, const char* path, int create, reg_key_t** out_key) {
    if (!out_key) return REG_ERR_INVALID_PARAM;

    spin_lock(&reg_lock);

    reg_key_t* curr = resolve_root(root);
    if (!curr) {
        spin_unlock(&reg_lock);
        return REG_ERR_INVALID_PARAM;
    }

    if (!path || *path == '\0') {
        *out_key = curr;
        spin_unlock(&reg_lock);
        return REG_SUCCESS;
    }

    const char* p = path;
    while (*p) {
        while (*p == '\\') p++;
        if (*p == '\0') break;

        const char* seg_start = p;
        while (*p && *p != '\\') p++;
        size_t seg_len = (size_t)(p - seg_start);

        reg_key_t* child = find_child_segment(curr, seg_start, seg_len);
        if (!child) {
            if (!create) {
                spin_unlock(&reg_lock);
                return REG_ERR_NOT_FOUND;
            }

            child = alloc_key_node(seg_start, seg_len, curr);
            if (!child) {
                spin_unlock(&reg_lock);
                return REG_ERR_NO_MEMORY;
            }

            child->next = curr->children;
            curr->children = child;
            mark_hive_dirty(curr);
        }

        curr = child;
    }

    *out_key = curr;
    spin_unlock(&reg_lock);
    return REG_SUCCESS;
}

void reg_init() {
    spin_lock(&reg_lock);
    root_hklm = alloc_key_node("HKEY_LOCAL_MACHINE", 18, NULL);
    root_hkcu = alloc_key_node("HKEY_CURRENT_USER", 17, NULL);
    root_hkcr = alloc_key_node("HKEY_CLASSES_ROOT", 17, NULL);
    spin_unlock(&reg_lock);
}

int reg_open_key(reg_key_t* root, const char* path, reg_key_t** out_key) {
    return traverse_path(root, path, 0, out_key);
}

int reg_create_key(reg_key_t* root, const char* path, reg_key_t** out_key) {
    return traverse_path(root, path, 1, out_key);
}

int reg_set_value(reg_key_t* key, const char* name, reg_type_t type, const void* data, uint32_t size) {
    if (!key || (!data && size > 0)) return REG_ERR_INVALID_PARAM;

    const char* val_name = name ? name : "";

    spin_lock(&reg_lock);

    reg_key_t* target = resolve_root(key);
    reg_value_t* val = target->values;

    while (val) {
        if (str_equals_icase(val->name, val_name)) {
            break;
        }
        val = val->next;
    }

    void* new_data = NULL;
    if (size > 0) {
        new_data = kmalloc(size);
        if (!new_data) {
            spin_unlock(&reg_lock);
            return REG_ERR_NO_MEMORY;
        }
        memcpy(new_data, data, size);
    }

    if (val) {
        if (val->data) kfree(val->data);
        val->data = new_data;
        val->data_size = size;
        val->type = type;
    } else {
        val = (reg_value_t*)kmalloc(sizeof(reg_value_t));
        if (!val) {
            if (new_data) kfree(new_data);
            spin_unlock(&reg_lock);
            return REG_ERR_NO_MEMORY;
        }

        val->name = k_strndup(val_name, strlen(val_name));
        if (!val->name) {
            if (new_data) kfree(new_data);
            kfree(val);
            spin_unlock(&reg_lock);
            return REG_ERR_NO_MEMORY;
        }

        val->type = type;
        val->data_size = size;
        val->data = new_data;
        val->next = target->values;
        target->values = val;
    }

    mark_hive_dirty(target);
    spin_unlock(&reg_lock);
    return REG_SUCCESS;
}

int reg_query_value(reg_key_t* key, const char* name, reg_type_t* out_type, void* out_buf, uint32_t* in_out_size) {
    if (!key || !in_out_size) return REG_ERR_INVALID_PARAM;

    const char* val_name = name ? name : "";

    spin_lock(&reg_lock);

    reg_key_t* target = resolve_root(key);
    reg_value_t* val = target->values;

    while (val) {
        if (str_equals_icase(val->name, val_name)) {
            if (out_type) *out_type = val->type;

            if (!out_buf || *in_out_size < val->data_size) {
                *in_out_size = val->data_size;
                spin_unlock(&reg_lock);
                return REG_ERR_BUFFER_SMALL;
            }

            if (val->data_size > 0 && val->data) {
                memcpy(out_buf, val->data, val->data_size);
            }
            *in_out_size = val->data_size;

            spin_unlock(&reg_lock);
            return REG_SUCCESS;
        }
        val = val->next;
    }

    spin_unlock(&reg_lock);
    return REG_ERR_NOT_FOUND;
}

int reg_delete_value(reg_key_t* key, const char* name) {
    if (!key) return REG_ERR_INVALID_PARAM;

    const char* val_name = name ? name : "";

    spin_lock(&reg_lock);

    reg_key_t* target = resolve_root(key);
    reg_value_t* prev = NULL;
    reg_value_t* curr = target->values;

    while (curr) {
        if (str_equals_icase(curr->name, val_name)) {
            if (prev) prev->next = curr->next;
            else target->values = curr->next;

            if (curr->name) kfree(curr->name);
            if (curr->data) kfree(curr->data);
            kfree(curr);

            mark_hive_dirty(target);
            spin_unlock(&reg_lock);
            return REG_SUCCESS;
        }
        prev = curr;
        curr = curr->next;
    }

    spin_unlock(&reg_lock);
    return REG_ERR_NOT_FOUND;
}

int reg_enum_key(reg_key_t* key, uint32_t index, char* out_name, uint32_t* in_out_name_len) {
    if (!key || !in_out_name_len) return REG_ERR_INVALID_PARAM;

    spin_lock(&reg_lock);

    reg_key_t* target = resolve_root(key);
    if (!target) {
        spin_unlock(&reg_lock);
        return REG_ERR_INVALID_PARAM;
    }

    reg_key_t* curr = target->children;
    uint32_t i = 0;
    while (curr && i < index) {
        curr = curr->next;
        i++;
    }

    if (!curr) {
        spin_unlock(&reg_lock);
        return REG_ERR_NO_MORE_ITEMS;
    }

    uint32_t name_len = (uint32_t)strlen(curr->name);
    uint32_t required_size = name_len + 1;

    if (!out_name || *in_out_name_len < required_size) {
        *in_out_name_len = required_size;
        spin_unlock(&reg_lock);
        return REG_ERR_BUFFER_SMALL;
    }

    memcpy(out_name, curr->name, required_size);
    *in_out_name_len = name_len; // Как в WinAPI: при успехе возвращаем длину без '\0'

    spin_unlock(&reg_lock);
    return REG_SUCCESS;
}

int reg_enum_value(
    reg_key_t* key,
    uint32_t index,
    char* out_name,
    uint32_t* in_out_name_len,
    reg_type_t* out_type,
    void* out_data,
    uint32_t* in_out_data_size
) {
    if (!key || !in_out_name_len) return REG_ERR_INVALID_PARAM;

    spin_lock(&reg_lock);

    reg_key_t* target = resolve_root(key);
    if (!target) {
        spin_unlock(&reg_lock);
        return REG_ERR_INVALID_PARAM;
    }

    reg_value_t* curr = target->values;
    uint32_t i = 0;
    while (curr && i < index) {
        curr = curr->next;
        i++;
    }

    if (!curr) {
        spin_unlock(&reg_lock);
        return REG_ERR_NO_MORE_ITEMS;
    }

    uint32_t name_len = (uint32_t)strlen(curr->name);
    uint32_t req_name_size = name_len + 1;
    int buffer_too_small = 0;

    if (!out_name || *in_out_name_len < req_name_size) {
        *in_out_name_len = req_name_size;
        buffer_too_small = 1;
    }

    if (in_out_data_size) {
        if ((out_data == NULL && curr->data_size > 0) || *in_out_data_size < curr->data_size) {
            *in_out_data_size = curr->data_size;
            buffer_too_small = 1;
        }
    }

    if (out_type) *out_type = curr->type;

    if (buffer_too_small) {
        spin_unlock(&reg_lock);
        return REG_ERR_BUFFER_SMALL;
    }

    memcpy(out_name, curr->name, req_name_size);
    *in_out_name_len = name_len;

    if (in_out_data_size) {
        if (out_data && curr->data_size > 0 && curr->data) {
            memcpy(out_data, curr->data, curr->data_size);
        }
        *in_out_data_size = curr->data_size;
    }

    spin_unlock(&reg_lock);
    return REG_SUCCESS;
}

int reg_query_info_key(reg_key_t* key, uint32_t* out_subkey_count, uint32_t* out_value_count) {
    if (!key) return REG_ERR_INVALID_PARAM;

    spin_lock(&reg_lock);

    reg_key_t* target = resolve_root(key);
    if (!target) {
        spin_unlock(&reg_lock);
        return REG_ERR_INVALID_PARAM;
    }

    if (out_subkey_count) {
        uint32_t count = 0;
        reg_key_t* c = target->children;
        while (c) { count++; c = c->next; }
        *out_subkey_count = count;
    }

    if (out_value_count) {
        uint32_t count = 0;
        reg_value_t* v = target->values;
        while (v) { count++; v = v->next; }
        *out_value_count = count;
    }

    spin_unlock(&reg_lock);
    return REG_SUCCESS;
}

static void free_all_values(reg_key_t* key) {
    reg_value_t* val = key->values;
    while (val) {
        reg_value_t* next_val = val->next;
        if (val->name) kfree(val->name);
        if (val->data) kfree(val->data);
        kfree(val);
        val = next_val;
    }
    key->values = NULL;
}
static void free_key_subtree(reg_key_t* node) {
    if (!node) return;

    reg_key_t* child = node->children;
    while (child) {
        reg_key_t* next_child = child->next;
        free_key_subtree(child);
        child = next_child;
    }

    free_all_values(node);

    if (node->name) kfree(node->name);
    kfree(node);
}

int reg_delete_key(reg_key_t* root, const char* path) {
    if (!root || !path || *path == '\0') {
        return REG_ERR_ACCESS_DENIED;
    }

    spin_lock(&reg_lock);

    reg_key_t* curr = resolve_root(root);
    if (!curr) {
        spin_unlock(&reg_lock);
        return REG_ERR_INVALID_PARAM;
    }

    const char* p = path;
    while (*p) {
        while (*p == '\\') p++;
        if (*p == '\0') break;

        const char* seg_start = p;
        while (*p && *p != '\\') p++;
        size_t seg_len = (size_t)(p - seg_start);

        reg_key_t* child = find_child_segment(curr, seg_start, seg_len);
        if (!child) {
            spin_unlock(&reg_lock);
            return REG_ERR_NOT_FOUND;
        }
        curr = child;
    }

    reg_key_t* parent = curr->parent;
    if (!parent) {
        spin_unlock(&reg_lock);
        return REG_ERR_ACCESS_DENIED;
    }

    reg_key_t* prev = NULL;
    reg_key_t* iter = parent->children;
    while (iter) {
        if (iter == curr) {
            if (prev) prev->next = iter->next;
            else parent->children = iter->next;
            break;
        }
        prev = iter;
        iter = iter->next;
    }

    mark_hive_dirty(parent);

    free_key_subtree(curr);

    spin_unlock(&reg_lock);
    return REG_SUCCESS;
}