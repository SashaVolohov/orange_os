#include "vfs.h"
#include "terminal.h"

static int64_t console_write(vfs_file_t* file, const void* buf, size_t size) {
    (void)file;
    const char* str = (const char*)buf;
    for (size_t i = 0; i < size; i++) {
        kputc(str[i]);
    }
    return (int64_t)size;
}

static int64_t console_read(vfs_file_t* file, void* buf, size_t size) {
    (void)file;
    if (size == 0) return 0;

    char* out = (char*)buf;
    size_t count = 0;

    while (count < size) {
        char c = kgetc_blocking();

        if (c == '\b' || c == 0x7F) {
            if (count > 0) {
                count--;
                kputc('\b');
                kputc(' ');
                kputc('\b');
            }
            continue;
        }

        kputc(c);
        out[count++] = c;

        if (c == '\n') {
            break;
        }
    }

    return (int64_t)count;
}

static int64_t console_seek(vfs_file_t* file, int64_t offset, int whence) {
    (void)file; (void)offset; (void)whence;
    return -1;
}

static int console_readdir(vfs_file_t* dir, vfs_dirent_t* entry) {
    (void)dir; (void)entry;
    return -1;
}

static int console_close(vfs_file_t* file) {
    (void)file;
    return 0;
}

static file_ops_t console_ops = {
    .read    = console_read,
    .write   = console_write,
    .seek    = console_seek,
    .readdir = console_readdir,
    .close   = console_close
};

static vfs_file_t global_console_file = {
    .mount        = NULL,
    .ops          = &console_ops,
    .flags        = VFS_O_RDWR,
    .pos          = 0,
    .ref_count    = 1,
    .private_data = NULL
};

vfs_file_t* vfs_get_console_file() {
    return &global_console_file;
}