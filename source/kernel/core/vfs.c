#include "core.h"

#define MAX_FS_DRIVERS 16
static fs_driver_t* registered_drivers[MAX_FS_DRIVERS];
static vfs_mount_t* mount_list = NULL;

extern uint32_t* fb_back_buffer;

void vfs_init() {
    for (int i = 0; i < MAX_FS_DRIVERS; i++) registered_drivers[i] = NULL;
    mount_list = NULL;
}

int vfs_normalize_path(const char* cwd, const char* raw_path, char* out_path, size_t max_len) {
    if (!raw_path || raw_path[0] == '\0' || !out_path || max_len < 2) return -1;

    char combined[MAX_PATH_LEN * 2];
    size_t pos = 0;

    if (raw_path[0] != '/') {
        const char* base = (cwd && cwd[0] == '/') ? cwd : "/";
        for (size_t i = 0; base[i] && pos + 2 < sizeof(combined); i++) {
            combined[pos++] = base[i];
        }
        if (pos > 0 && combined[pos - 1] != '/') {
            combined[pos++] = '/';
        }
    }

    for (size_t i = 0; raw_path[i] && pos + 1 < sizeof(combined); i++) {
        combined[pos++] = raw_path[i];
    }
    combined[pos] = '\0';

    const char* segments[64];
    int seg_count = 0;

    char* p = combined;
    while (*p) {
        while (*p == '/') p++;
        if (*p == '\0') break;

        char* start = p;
        while (*p && *p != '/') p++;
        if (*p == '/') {
            *p = '\0';
            p++;
        }

        if (start[0] == '.' && start[1] == '\0') {
            continue;
        } else if (start[0] == '.' && start[1] == '.' && start[2] == '\0') {
            if (seg_count > 0) seg_count--;
        } else {
            if (seg_count >= 64) return -1;
            segments[seg_count++] = start;
        }
    }

    if (seg_count == 0) {
        out_path[0] = '/';
        out_path[1] = '\0';
        return 0;
    }

    size_t out_pos = 0;
    for (int i = 0; i < seg_count; i++) {
        if (out_pos + 1 >= max_len) return -1;
        out_path[out_pos++] = '/';

        const char* s = segments[i];
        for (size_t j = 0; s[j]; j++) {
            if (out_pos + 1 >= max_len) return -1;
            out_path[out_pos++] = s[j];
        }
    }
    out_path[out_pos] = '\0';
    return 0;
}

int vfs_register_driver(fs_driver_t* driver) {
    for (int i = 0; i < MAX_FS_DRIVERS; i++) {
        if (!registered_drivers[i]) {
            registered_drivers[i] = driver;
            return 0;
        }
    }
    return -1;
}

int vfs_mount(const char* mount_point, int partition_id, const char* fs_name) {
    fs_driver_t* drv = NULL;
    for (int i = 0; i < MAX_FS_DRIVERS; i++) {
        if (registered_drivers[i] && strcmp(registered_drivers[i]->name, fs_name) == 0) {
            drv = registered_drivers[i];
            break;
        }
    }
    if (!drv) return -1;

    vfs_mount_t* mnt = NULL;
    if (drv->mount(partition_id, &mnt) != 0 || !mnt) {
        return -1;
    }

    strncpy(mnt->mount_point, mount_point, sizeof(mnt->mount_point));
    mnt->partition_id = partition_id;
    mnt->driver = drv;
    mnt->next = mount_list;
    mount_list = mnt;
    return 0;
}

static vfs_mount_t* vfs_resolve_path(const char* path, const char** out_rel_path) {
    if (!path || path[0] != '/') return NULL;

    vfs_mount_t* best_mnt = NULL;
    size_t best_len = 0;

    for (vfs_mount_t* m = mount_list; m != NULL; m = m->next) {
        size_t mlen = strlen(m->mount_point);
        if (strncmp(path, m->mount_point, mlen) == 0) {
            if (mlen == 1 || path[mlen] == '/' || path[mlen] == '\0') {
                if (mlen > best_len) {
                    best_len = mlen;
                    best_mnt = m;
                }
            }
        }
    }

    if (!best_mnt) return NULL;

    const char* rel = path + best_len;
    if (*rel == '\0') rel = "/";
    *out_rel_path = rel;
    return best_mnt;
}

vfs_file_t* vfs_open(const char* path, uint32_t flags) {
    const char* rel_path = NULL;
    vfs_mount_t* mnt = vfs_resolve_path(path, &rel_path);
    if (!mnt || !mnt->driver->open) return NULL;

    vfs_file_t* file = NULL;
    if (mnt->driver->open(mnt, rel_path, flags, &file) != 0) return NULL;

    file->mount = mnt;
    file->flags = flags;
    file->pos = 0;
    
    file->ref_count = 1;

    if (flags & VFS_O_DIRECTORY) {
        strncpy(file->dir_abs_path, path, sizeof(file->dir_abs_path));
    } else {
        file->dir_abs_path[0] = '\0';
    }

    return file;
}

int64_t vfs_read(vfs_file_t* file, void* buf, size_t size) {
    if (!file || !file->ops || !file->ops->read) return -1;
    return file->ops->read(file, buf, size);
}

int64_t vfs_write(vfs_file_t* file, const void* buf, size_t size) {
    if (!file || !file->ops || !file->ops->write) return -1;
    return file->ops->write(file, buf, size);
}

int64_t vfs_seek(vfs_file_t* file, int64_t offset, int whence) {
    if (!file || !file->ops || !file->ops->seek) return -1;
    return file->ops->seek(file, offset, whence);
}

int vfs_readdir(vfs_file_t* dir, vfs_dirent_t* entry) {
    if (!dir || !dir->ops || !dir->ops->readdir) return -1;

    int res = dir->ops->readdir(dir, entry);
    if (res != 0) {
        return res;
    }

    size_t parent_len = strlen(dir->dir_abs_path);
    int cur_idx = 0;

    for (vfs_mount_t* m = mount_list; m != NULL; m = m->next) {
        if (m->mount_point[0] == '/' && m->mount_point[1] == '\0') continue;

        if (strncmp(m->mount_point, dir->dir_abs_path, parent_len) == 0) {
            const char* sub = m->mount_point + parent_len;
            if (parent_len > 1) {
                if (*sub != '/') continue;
                sub++;
            }

            if (*sub != '\0') {
                int has_slash = 0;
                for (size_t i = 0; sub[i]; i++) {
                    if (sub[i] == '/') { has_slash = 1; break; }
                }
                if (has_slash) continue;

                if (cur_idx == dir->mount_read_idx) {
                    dir->mount_read_idx++;
                    strncpy(entry->name, sub, sizeof(entry->name));
                    entry->type = VFS_TYPE_DIR;
                    entry->size = 0;
                    return 1;
                }
                cur_idx++;
            }
        }
    }

    return 0;
}

int vfs_close(vfs_file_t* file) {
    if (!file || !file->ops || !file->ops->close) return -1;
    if (--file->ref_count > 0) return 0;
    return file->ops->close(file);
}

int vfs_mkdir(const char* path) {
    const char* rel_path = NULL;
    vfs_mount_t* mnt = vfs_resolve_path(path, &rel_path);
    if (!mnt || !mnt->driver->mkdir) return -1;
    return mnt->driver->mkdir(mnt, rel_path);
}

int vfs_unlink(const char* path) {
    const char* rel_path = NULL;
    vfs_mount_t* mnt = vfs_resolve_path(path, &rel_path);
    if (!mnt || !mnt->driver->unlink) return -1;
    return mnt->driver->unlink(mnt, rel_path);
}

static int alloc_fd(pcb_t* proc, vfs_file_t* file) {
    for (int fd = 0; fd < MAX_PROCESS_FDS; fd++) {
        if (proc->fd_table[fd] == NULL) {
            proc->fd_table[fd] = file;
            return fd;
        }
    }
    return -1;
}

static vfs_file_t* get_file(pcb_t* proc, int fd) {
    if (fd < 0 || fd >= MAX_PROCESS_FDS) return NULL;
    return proc->fd_table[fd];
}

int vfs_stat(const char* abs_path, vfs_stat_t* out_stat) {
    if (!abs_path || !out_stat) return -1;

    const char* rel_path = NULL;
    vfs_mount_t* mnt = vfs_resolve_path(abs_path, &rel_path);
    if (!mnt) return -1;

    if (rel_path[0] == '/' && rel_path[1] == '\0') {
        out_stat->type  = VFS_TYPE_DIR;
        out_stat->mode  = 0755;
        out_stat->size  = 0;
        out_stat->mtime = 0;
        out_stat->ctime = 0;
        return 0;
    }

    if (!mnt->driver || !mnt->driver->stat) return -1;
    return mnt->driver->stat(mnt, rel_path, out_stat);
}

int vfs_fstat(vfs_file_t* file, vfs_stat_t* out_stat) {
    if (!file || !out_stat || !file->ops || !file->ops->fstat) return -1;
    return file->ops->fstat(file, out_stat);
}

int sys_open(const char* path, uint32_t flags) {
    pcb_t* proc = get_current_process();

    if((uint64_t)path >= 0x0000800000000000) {
        return -1;
    }

    vfs_file_t* file = vfs_open(path, flags);
    if (!file) return -1;

    int fd = alloc_fd(proc, file);
    if (fd < 0) {
        vfs_close(file);
        return -1;
    }
    return fd;
}

int64_t sys_read(int fd, void* buf, size_t count) {

    if((uint64_t)buf >= 0x0000800000000000) {
        return -1;
    }

    vfs_file_t* file = get_file(get_current_process(), fd);
    if (!file) return -1;
    return vfs_read(file, buf, count);
}

int64_t sys_write(int fd, const void* buf, size_t count) {

    if((uint64_t)buf >= 0x0000800000000000) {
        return -1;
    }

    vfs_file_t* file = get_file(get_current_process(), fd);
    if (!file) return -1;
    return vfs_write(file, buf, count);
}

int64_t sys_lseek(int fd, int64_t offset, int whence) {
    vfs_file_t* file = get_file(get_current_process(), fd);
    if (!file) return -1;
    return vfs_seek(file, offset, whence);
}

int sys_close(int fd) {
    pcb_t* proc = get_current_process();
    vfs_file_t* file = get_file(proc, fd);
    if (!file) return -1;

    proc->fd_table[fd] = NULL;
    return vfs_close(file);
}

int sys_dup2(int old_fd, int new_fd) {
    pcb_t* proc = get_current_process();
    if (new_fd < 0 || new_fd >= MAX_PROCESS_FDS) return -1;

    vfs_file_t* file = get_file(proc, old_fd);
    if (!file) return -1;
    if (old_fd == new_fd) return new_fd;

    if (proc->fd_table[new_fd] != NULL) {
        sys_close(new_fd);
    }

    file->ref_count++;
    proc->fd_table[new_fd] = file;
    return new_fd;
}

int sys_chdir(const char* path) {
    pcb_t* proc = get_current_process();
    char abs_path[MAX_PATH_LEN];

    if (vfs_normalize_path(proc->cwd, path, abs_path, sizeof(abs_path)) != 0) {
        return -1;
    }

    vfs_file_t* dir = vfs_open(abs_path, VFS_O_RDONLY | VFS_O_DIRECTORY);
    if (!dir) {
        return -1;
    }
    vfs_close(dir);

    size_t i = 0;
    for (; abs_path[i] && i + 1 < MAX_PATH_LEN; i++) {
        proc->cwd[i] = abs_path[i];
    }
    proc->cwd[i] = '\0';
    return 0;
}

int sys_getcwd(char* buf, size_t size) {
    pcb_t* proc = get_current_process();
    if (!buf || size == 0) return -1;

    size_t len = 0;
    while (proc->cwd[len]) len++;

    if (len + 1 > size) return -1;

    for (size_t i = 0; i <= len; i++) {
        buf[i] = proc->cwd[i];
    }
    return 0;
}

int sys_stat(const char* path, vfs_stat_t* out_stat) {
    pcb_t* proc = get_current_process();
    if (!path || !out_stat) return -1;

    char abs_path[MAX_PATH_LEN];
    if (vfs_normalize_path(proc->cwd, path, abs_path, sizeof(abs_path)) != 0) {
        return -1;
    }
    return vfs_stat(abs_path, out_stat);
}

int sys_fstat(int fd, vfs_stat_t* out_stat) {
    vfs_file_t* file = get_file(get_current_process(), fd);
    if (!file || !out_stat) return -1;
    return vfs_fstat(file, out_stat);
}

int64_t vfs_read_entire_file(const char* path, void** out_buf, size_t* out_size) {
    vfs_stat_t st;
    if (vfs_stat(path, &st) != 0 || st.type != VFS_TYPE_FILE || st.size == 0) {
        return -1;
    }

    void* buf = kmalloc(st.size + 4096);
    if (!buf) return -1;

    vfs_file_t* f = vfs_open(path, VFS_O_RDONLY);
    if (!f) {
        kfree(buf);
        return -1;
    }

    int64_t bytes = vfs_read(f, buf, st.size);
    vfs_close(f);

    if (bytes != (int64_t)st.size) {
        kfree(buf);
        return -1;
    }

    *out_buf = buf;
    if (out_size) *out_size = st.size;
    return bytes;
}