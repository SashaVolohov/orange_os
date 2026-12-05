#pragma once

#include <stdint.h>
#include <stddef.h>

#define VFS_O_RDONLY    0x0000
#define VFS_O_WRONLY    0x0001
#define VFS_O_RDWR      0x0002
#define VFS_O_CREAT     0x0040
#define VFS_O_TRUNC     0x0200
#define VFS_O_APPEND    0x0400
#define VFS_O_DIRECTORY 0x10000

#define VFS_SEEK_SET    0
#define VFS_SEEK_CUR    1
#define VFS_SEEK_END    2

typedef enum {
    VFS_TYPE_UNKNOWN = 0,
    VFS_TYPE_FILE    = 1,
    VFS_TYPE_DIR     = 2,
    VFS_TYPE_CHARDEV = 3,
    VFS_TYPE_BLKDEV  = 4
} vfs_entry_type_t;

typedef struct vfs_stat {
    vfs_entry_type_t type;
    uint32_t mode;
    uint64_t size;
    uint64_t mtime;
    uint64_t ctime;
} vfs_stat_t;

typedef struct vfs_dirent {
    char name[1024];
    vfs_entry_type_t type;
    uint64_t size;
} vfs_dirent_t;

struct vfs_mount;
struct vfs_file;

typedef struct file_ops {
    int64_t (*read)(struct vfs_file* file, void* buf, size_t size);
    int64_t (*write)(struct vfs_file* file, const void* buf, size_t size);
    int64_t (*seek)(struct vfs_file* file, int64_t offset, int whence);
    int     (*readdir)(struct vfs_file* dir, vfs_dirent_t* entry);
    int     (*close)(struct vfs_file* file);

    int (*fstat)(struct vfs_file* file, vfs_stat_t* out_stat);
} file_ops_t;

typedef struct fs_driver {
    const char* name;
    int (*mount)(int partition_id, struct vfs_mount** out_mnt);
    int (*unmount)(struct vfs_mount* mnt);
    int (*open)(struct vfs_mount* mnt, const char* rel_path, uint32_t flags, struct vfs_file** out_file);
    int (*mkdir)(struct vfs_mount* mnt, const char* rel_path);
    int (*unlink)(struct vfs_mount* mnt, const char* rel_path);

    int (*stat)(struct vfs_mount* mnt, const char* rel_path, vfs_stat_t* out_stat);
} fs_driver_t;

typedef struct vfs_mount {
    char mount_point[1024];
    int partition_id;
    fs_driver_t* driver;
    void* fs_private;
    struct vfs_mount* next;
} vfs_mount_t;

typedef struct vfs_file {
    vfs_mount_t* mount;
    file_ops_t* ops;
    uint32_t flags;
    uint64_t pos;
    uint32_t ref_count;
    int mount_read_idx;
    char dir_abs_path[1024];
    void* private_data;
} vfs_file_t;

void vfs_init();
int  vfs_register_driver(fs_driver_t* driver);
int  vfs_mount(const char* mount_point, int partition_id, const char* fs_name);

vfs_file_t* vfs_open(const char* path, uint32_t flags);
int64_t     vfs_read(vfs_file_t* file, void* buf, size_t size);
int64_t     vfs_write(vfs_file_t* file, const void* buf, size_t size);
int64_t     vfs_seek(vfs_file_t* file, int64_t offset, int whence);
int         vfs_readdir(vfs_file_t* dir, vfs_dirent_t* entry);
int         vfs_close(vfs_file_t* file);
int         vfs_mkdir(const char* path);
int         vfs_unlink(const char* path);

int64_t vfs_read_entire_file(const char* path, void** out_buf, size_t* out_size);
int vfs_normalize_path(const char* cwd, const char* raw_path, char* out_path, size_t max_len);