#include "registry.h"

#include "core.h"
#include "vfs.h"

extern spinlock_t reg_lock;
extern reg_key_t* resolve_root(reg_key_t* root);
extern reg_key_t* alloc_key_node(const char* name, size_t name_len, reg_key_t* parent);
extern reg_key_t* find_child_segment(reg_key_t* parent, const char* seg, size_t seg_len);

static uint32_t calc_crc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int j = 0; j < 8; j++) {
            uint32_t mask = -(crc & 1);
            crc = (crc >> 1) ^ (0xEDB88320 & mask);
        }
    }
    return ~crc;
}

static size_t calc_subtree_size(reg_key_t* key) {
    size_t total = 0;

    reg_value_t* val = key->values;
    while (val) {
        uint16_t name_len = (uint16_t)strlen(val->name);
        total += 1 + 1 + 2 + name_len + 4 + val->data_size;
        val = val->next;
    }

    reg_key_t* child = key->children;
    while (child) {
        uint16_t child_name_len = (uint16_t)strlen(child->name);
        total += 1 + 2 + child_name_len;
        total += calc_subtree_size(child);
        total += 1;
        child = child->next;
    }

    return total;
}

static uint8_t* write_subtree_buf(reg_key_t* key, uint8_t* ptr) {
    reg_value_t* val = key->values;
    while (val) {
        uint16_t name_len = (uint16_t)strlen(val->name);

        *ptr++ = REG_REC_VALUE;
        *ptr++ = (uint8_t)val->type;

        memcpy(ptr, &name_len, 2);
        ptr += 2;

        memcpy(ptr, val->name, name_len);
        ptr += name_len;

        memcpy(ptr, &val->data_size, 4);
        ptr += 4;

        if (val->data_size > 0 && val->data) {
            memcpy(ptr, val->data, val->data_size);
            ptr += val->data_size;
        }

        val = val->next;
    }

    reg_key_t* child = key->children;
    while (child) {
        uint16_t child_name_len = (uint16_t)strlen(child->name);

        *ptr++ = REG_REC_ENTER_KEY;
        memcpy(ptr, &child_name_len, 2);
        ptr += 2;
        memcpy(ptr, child->name, child_name_len);
        ptr += child_name_len;

        ptr = write_subtree_buf(child, ptr);

        *ptr++ = REG_REC_LEAVE_KEY;
        child = child->next;
    }

    return ptr;
}

static void clear_dirty_recursive(reg_key_t* key) {
    key->dirty = 0;
    reg_key_t* child = key->children;
    while (child) {
        clear_dirty_recursive(child);
        child = child->next;
    }
}


static int vfs_write_all(vfs_file_t* file, const void* buf, size_t size) {
    const uint8_t* ptr = (const uint8_t*)buf;
    size_t remaining = size;

    while (remaining > 0) {
        int64_t written = vfs_write(file, ptr, remaining);
        if (written <= 0) return -1;
        ptr += (size_t)written;
        remaining -= (size_t)written;
    }
    return 0;
}

static int vfs_read_all(vfs_file_t* file, void* buf, size_t size) {
    uint8_t* ptr = (uint8_t*)buf;
    size_t remaining = size;

    while (remaining > 0) {
        int64_t bytes_read = vfs_read(file, ptr, remaining);
        if (bytes_read <= 0) return -1;
        ptr += (size_t)bytes_read;
        remaining -= (size_t)bytes_read;
    }
    return 0;
}

int reg_save_hive(reg_key_t* hive_root, const char* vfs_path) {
    if (!hive_root || !vfs_path) return REG_ERR_INVALID_PARAM;

    spin_lock(&reg_lock);

    reg_key_t* root = resolve_root(hive_root);
    if (!root) {
        spin_unlock(&reg_lock);
        return REG_ERR_INVALID_PARAM;
    }

    size_t body_size = calc_subtree_size(root);
    size_t total_size = sizeof(reg_hive_header_t) + body_size;

    uint8_t* file_buf = (uint8_t*)kmalloc(total_size);
    if (!file_buf) {
        spin_unlock(&reg_lock);
        return REG_ERR_NO_MEMORY;
    }

    uint8_t* body_ptr = file_buf + sizeof(reg_hive_header_t);
    write_subtree_buf(root, body_ptr);

    reg_hive_header_t* hdr = (reg_hive_header_t*)file_buf;
    hdr->magic = REG_HIVE_MAGIC;
    hdr->version = REG_HIVE_VERSION;
    hdr->data_size = (uint32_t)body_size;
    hdr->crc32 = calc_crc32(body_ptr, body_size);

    clear_dirty_recursive(root);
    spin_unlock(&reg_lock);

    // Если vfs_open не обрезает старый файл при перезаписи, можно раскомментировать:
    // vfs_unlink(vfs_path);

    vfs_file_t* file = vfs_open(vfs_path, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    if (!file) {
        kfree(file_buf);
        return REG_ERR_IO;
    }

    int write_res = vfs_write_all(file, file_buf, total_size);
    vfs_close(file);
    kfree(file_buf);

    if (write_res < 0) return REG_ERR_IO;
    return REG_SUCCESS;
}

int reg_load_hive(reg_key_t* hive_root, const char* vfs_path) {
    if (!hive_root || !vfs_path) return REG_ERR_INVALID_PARAM;

    vfs_file_t* file = vfs_open(vfs_path, VFS_O_RDONLY);
    if (!file) return REG_ERR_NOT_FOUND;

    reg_hive_header_t hdr;
    if (vfs_read_all(file, &hdr, sizeof(hdr)) < 0) {
        vfs_close(file);
        return REG_ERR_IO;
    }

    if (hdr.magic != REG_HIVE_MAGIC || hdr.version != REG_HIVE_VERSION) {
        vfs_close(file);
        return REG_ERR_CORRUPT;
    }

    uint8_t* body = NULL;
    if (hdr.data_size > 0) {
        body = (uint8_t*)kmalloc(hdr.data_size);
        if (!body) {
            vfs_close(file);
            return REG_ERR_NO_MEMORY;
        }

        if (vfs_read_all(file, body, hdr.data_size) < 0) {
            kfree(body);
            vfs_close(file);
            return REG_ERR_IO;
        }
    }
    vfs_close(file);

    if (calc_crc32(body, hdr.data_size) != hdr.crc32) {
        if (body) kfree(body);
        return REG_ERR_CORRUPT;
    }

    spin_lock(&reg_lock);
    reg_key_t* curr = resolve_root(hive_root);
    if (!curr) {
        spin_unlock(&reg_lock);
        if (body) kfree(body);
        return REG_ERR_INVALID_PARAM;
    }

    const uint8_t* ptr = body;
    const uint8_t* end = body + hdr.data_size;
    int status = REG_SUCCESS;

    while (ptr < end) {
        uint8_t tag = *ptr++;

        if (tag == REG_REC_ENTER_KEY) {
            if (ptr + 2 > end) { status = REG_ERR_CORRUPT; break; }
            uint16_t name_len;
            memcpy(&name_len, ptr, 2);
            ptr += 2;

            if (ptr + name_len > end) { status = REG_ERR_CORRUPT; break; }
            const char* name_ptr = (const char*)ptr;
            ptr += name_len;

            reg_key_t* child = find_child_segment(curr, name_ptr, name_len);
            if (!child) {
                child = alloc_key_node(name_ptr, name_len, curr);
                if (!child) { status = REG_ERR_NO_MEMORY; break; }
                child->next = curr->children;
                curr->children = child;
            }
            curr = child;

        } else if (tag == REG_REC_VALUE) {
            if (ptr + 1 + 2 > end) { status = REG_ERR_CORRUPT; break; }
            reg_type_t type = (reg_type_t)(*ptr++);

            uint16_t name_len;
            memcpy(&name_len, ptr, 2);
            ptr += 2;

            if (ptr + name_len + 4 > end) { status = REG_ERR_CORRUPT; break; }
            char* val_name = (char*)kmalloc(name_len + 1);
            if (!val_name) { status = REG_ERR_NO_MEMORY; break; }
            memcpy(val_name, ptr, name_len);
            val_name[name_len] = '\0';
            ptr += name_len;

            uint32_t data_size;
            memcpy(&data_size, ptr, 4);
            ptr += 4;

            if (ptr + data_size > end) {
                kfree(val_name);
                status = REG_ERR_CORRUPT;
                break;
            }

            reg_value_t* val = (reg_value_t*)kmalloc(sizeof(reg_value_t));
            void* val_data = (data_size > 0) ? kmalloc(data_size) : NULL;

            if (!val || (data_size > 0 && !val_data)) {
                if (val_name) kfree(val_name);
                if (val) kfree(val);
                if (val_data) kfree(val_data);
                status = REG_ERR_NO_MEMORY;
                break;
            }

            if (data_size > 0) memcpy(val_data, ptr, data_size);
            ptr += data_size;

            val->name = val_name;
            val->type = type;
            val->data_size = data_size;
            val->data = val_data;
            val->next = curr->values;
            curr->values = val;

        } else if (tag == REG_REC_LEAVE_KEY) {
            if (curr->parent) curr = curr->parent;
        } else {
            status = REG_ERR_CORRUPT;
            break;
        }
    }

    clear_dirty_recursive(resolve_root(hive_root));
    spin_unlock(&reg_lock);

    if (body) kfree(body);
    return status;
}