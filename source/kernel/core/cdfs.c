#include "cdfs.h"
#include "core.h"
#include "disk.h"

#define ISO_SECTOR_SIZE 2048
#define ISO_FLAG_DIR    0x02

typedef struct {
    int disk_id;
    uint64_t start_lba;
    uint32_t root_dir_lba;
    uint32_t root_dir_size;
} cdfs_priv_t;

typedef struct {
    uint32_t extent_lba;
    uint32_t size;
    uint8_t  flags;
    uint8_t  recording_time[7];
    uint8_t* dir_cache;
    uint32_t dir_offset;
} cdfs_file_priv_t;

static int cdfs_read_blocks(int disk_id, uint64_t iso_lba, uint32_t count, void* target_buf) {
    Drive* disk = get_disk(disk_id);
    if (!disk) return -1;

    if (disk->atapi == 0) {
        return sys_disk_read(disk_id, iso_lba * 4, count * 4, (uint64_t)target_buf);
    } else {
        return sys_disk_read(disk_id, iso_lba, count, (uint64_t)target_buf);
    }
}

static int iso_name_equals(const char* iso_name, uint32_t iso_len, const char* query_name) {
    uint32_t i = 0;
    for (; i < iso_len; i++) {
        char c1 = iso_name[i];
        char c2 = query_name[i];
        if (c2 == '\0') return 0;

        if (c1 >= 'A' && c1 <= 'Z') c1 += ('a' - 'A');
        if (c2 >= 'A' && c2 <= 'Z') c2 += ('a' - 'A');
        if (c1 != c2) return 0;
    }
    return (query_name[i] == '\0');
}

static uint64_t iso_time_to_unix(const uint8_t t[7]) {
    uint32_t year  = 1900 + t[0];
    uint32_t month = (t[1] == 0) ? 1 : t[1];
    uint32_t day   = (t[2] == 0) ? 1 : t[2];
    uint32_t hour  = t[3];
    uint32_t min   = t[4];
    uint32_t sec   = t[5];

    if (year < 1970) return 0;

    static const uint16_t days_before_month[12] = {
        0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334
    };

    uint64_t y = year - 1970;
    uint64_t leap_days = (year - 1969) / 4 - (year - 1901) / 100 + (year - 1601) / 400;
    uint64_t total_days = y * 365 + leap_days + days_before_month[month - 1] + (day - 1);

    if (month > 2 && ((year % 4 == 0 && year % 100 != 0) || (year % 400 == 0))) {
        total_days++;
    }
    return total_days * 86400ULL + hour * 3600ULL + min * 60ULL + sec;
}

static int cdfs_find_in_dir(int disk_id, uint32_t dir_lba, uint32_t dir_size,
                            const char* name, struct cdfs_dir_record* out_rec) {
    uint32_t sectors = (dir_size + ISO_SECTOR_SIZE - 1) / ISO_SECTOR_SIZE;
    if (sectors == 0) sectors = 1;

    uint8_t* dir_buf = (uint8_t*)kmalloc(sectors * ISO_SECTOR_SIZE);
    if (!dir_buf) return -1;

    if (cdfs_read_blocks(disk_id, dir_lba, sectors, dir_buf) != 0) {
        kfree(dir_buf);
        return -1;
    }

    uint32_t offset = 0;
    while (offset < dir_size) {
        struct cdfs_dir_record* record = (struct cdfs_dir_record*)&dir_buf[offset];

        if (record->length == 0) {
            offset = ((offset / ISO_SECTOR_SIZE) + 1) * ISO_SECTOR_SIZE;
            continue;
        }

        if (record->name_length == 1 && (record->name[0] == 0 || record->name[0] == 1)) {
            offset += record->length;
            continue;
        }

        uint32_t actual_len = record->name_length;
        for (uint32_t i = 0; i < record->name_length; i++) {
            if (record->name[i] == ';') {
                actual_len = i;
                break;
            }
        }
        if (actual_len > 0 && record->name[actual_len - 1] == '.') {
            actual_len--;
        }

        if (iso_name_equals(record->name, actual_len, name)) {
            memcpy(out_rec, record, sizeof(struct cdfs_dir_record));
            kfree(dir_buf);
            return 1;
        }

        offset += record->length;
    }

    kfree(dir_buf);
    return 0;
}

static int cdfs_resolve_entry(cdfs_priv_t* priv, const char* rel_path, struct cdfs_dir_record* out_rec) {
    if (!rel_path || (rel_path[0] == '/' && rel_path[1] == '\0')) {
        memset(out_rec, 0, sizeof(struct cdfs_dir_record));
        out_rec->extent_lba  = priv->root_dir_lba;
        out_rec->data_length = priv->root_dir_size;
        out_rec->flags       = ISO_FLAG_DIR;
        return 1;
    }

    uint32_t cur_lba  = priv->root_dir_lba;
    uint32_t cur_size = priv->root_dir_size;
    struct cdfs_dir_record rec;

    const char* p = rel_path;
    while (*p == '/') p++;

    char component[1024];
    while (*p) {
        size_t len = 0;
        while (*p && *p != '/' && len + 1 < sizeof(component)) {
            component[len++] = *p++;
        }
        component[len] = '\0';
        while (*p == '/') p++;

        int res = cdfs_find_in_dir(priv->disk_id, cur_lba, cur_size, component, &rec);
        if (res <= 0) return res;

        if (*p != '\0' && !(rec.flags & ISO_FLAG_DIR)) {
            return 0;
        }

        cur_lba  = rec.extent_lba;
        cur_size = rec.data_length;
    }

    memcpy(out_rec, &rec, sizeof(struct cdfs_dir_record));
    return 1;
}

static int64_t cdfs_vfs_read(vfs_file_t* file, void* buf, size_t size) {
    if (file->flags & VFS_O_DIRECTORY) return -1;

    cdfs_priv_t* priv = (cdfs_priv_t*)file->mount->fs_private;
    cdfs_file_priv_t* fpriv = (cdfs_file_priv_t*)file->private_data;

    if (file->pos >= fpriv->size || size == 0) return 0;

    uint64_t remaining = fpriv->size - file->pos;
    if (size > remaining) size = (size_t)remaining;

    uint32_t start_sector = (uint32_t)(file->pos / ISO_SECTOR_SIZE);
    uint32_t end_sector   = (uint32_t)((file->pos + size - 1) / ISO_SECTOR_SIZE);
    uint32_t sector_count = end_sector - start_sector + 1;
    uint32_t offset_in_first = (uint32_t)(file->pos % ISO_SECTOR_SIZE);

    uint8_t* temp_buf = (uint8_t*)kmalloc(sector_count * ISO_SECTOR_SIZE);
    if (!temp_buf) return -1;

    if (cdfs_read_blocks(priv->disk_id, fpriv->extent_lba + start_sector, sector_count, temp_buf) != 0) {
        kfree(temp_buf);
        return -1;
    }

    memcpy(buf, temp_buf + offset_in_first, size);
    kfree(temp_buf);

    file->pos += size;
    return (int64_t)size;
}

static int64_t cdfs_vfs_write(vfs_file_t* file, const void* buf, size_t size) {
    (void)file; (void)buf; (void)size;
    return -1;
}

static int64_t cdfs_vfs_seek(vfs_file_t* file, int64_t offset, int whence) {
    if (file->flags & VFS_O_DIRECTORY) return -1;
    cdfs_file_priv_t* fpriv = (cdfs_file_priv_t*)file->private_data;

    int64_t new_pos = 0;
    if (whence == VFS_SEEK_SET)      new_pos = offset;
    else if (whence == VFS_SEEK_CUR) new_pos = (int64_t)file->pos + offset;
    else if (whence == VFS_SEEK_END) new_pos = (int64_t)fpriv->size + offset;
    else return -1;

    if (new_pos < 0) return -1;
    file->pos = (uint64_t)new_pos;
    return new_pos;
}

static int cdfs_vfs_readdir(vfs_file_t* dir, vfs_dirent_t* entry) {
    if (!(dir->flags & VFS_O_DIRECTORY)) return -1;
    cdfs_file_priv_t* fpriv = (cdfs_file_priv_t*)dir->private_data;
    if (!fpriv->dir_cache) return -1;

    while (fpriv->dir_offset < fpriv->size) {
        struct cdfs_dir_record* record = (struct cdfs_dir_record*)&fpriv->dir_cache[fpriv->dir_offset];

        if (record->length == 0) {
            fpriv->dir_offset = ((fpriv->dir_offset / ISO_SECTOR_SIZE) + 1) * ISO_SECTOR_SIZE;
            continue;
        }

        fpriv->dir_offset += record->length;

        if (record->name_length == 1 && (record->name[0] == 0 || record->name[0] == 1)) {
            continue;
        }

        uint32_t actual_len = record->name_length;
        for (uint32_t i = 0; i < record->name_length; i++) {
            if (record->name[i] == ';') {
                actual_len = i;
                break;
            }
        }
        if (actual_len > 0 && record->name[actual_len - 1] == '.') {
            actual_len--;
        }

        size_t copy_len = (actual_len < sizeof(entry->name) - 1) ? actual_len : (sizeof(entry->name) - 1);
        memcpy(entry->name, record->name, copy_len);
        entry->name[copy_len] = '\0';

        if (record->flags & ISO_FLAG_DIR) {
            entry->type = VFS_TYPE_DIR;
            entry->size = 0;
        } else {
            entry->type = VFS_TYPE_FILE;
            entry->size = record->data_length;
        }
        return 1;
    }

    return 0;
}

static int cdfs_vfs_fstat(vfs_file_t* file, vfs_stat_t* out_stat) {
    cdfs_file_priv_t* fpriv = (cdfs_file_priv_t*)file->private_data;
    if (fpriv->flags & ISO_FLAG_DIR) {
        out_stat->type = VFS_TYPE_DIR;
        out_stat->size = 0;
        out_stat->mode = 0555;
    } else {
        out_stat->type = VFS_TYPE_FILE;
        out_stat->size = fpriv->size;
        out_stat->mode = 0444;
    }
    uint64_t ts = iso_time_to_unix(fpriv->recording_time);
    out_stat->mtime = ts;
    out_stat->ctime = ts;
    return 0;
}

static int cdfs_vfs_close(vfs_file_t* file) {
    cdfs_file_priv_t* fpriv = (cdfs_file_priv_t*)file->private_data;
    if (fpriv) {
        if (fpriv->dir_cache) kfree(fpriv->dir_cache);
        kfree(fpriv);
    }
    kfree(file);
    return 0;
}

static file_ops_t cdfs_file_ops = {
    .read    = cdfs_vfs_read,
    .write   = cdfs_vfs_write,
    .seek    = cdfs_vfs_seek,
    .readdir = cdfs_vfs_readdir,
    .fstat   = cdfs_vfs_fstat,
    .close   = cdfs_vfs_close
};

static int cdfs_vfs_mount(int partition_id, vfs_mount_t** out_mnt) {
    Partition* part = get_partition(partition_id);
    if (!part) return -1;
    uint8_t* buf = (uint8_t*)kmalloc(ISO_SECTOR_SIZE);
    if (!buf) return -1;
    uint64_t pvd_lba = (part->start_lba / 4) + 16;
    if (cdfs_read_blocks(part->drive_index, pvd_lba, 1, buf) != 0) {
        kfree(buf);
        return -1;
    }
    struct cdfs_pvd* pvd = (struct cdfs_pvd*)buf;
    if (pvd->type != 1 || memcmp(pvd->id, "CD001", 5) != 0) {
        kfree(buf);
        return -1;
    }
    cdfs_priv_t* priv = (cdfs_priv_t*)kmalloc(sizeof(cdfs_priv_t));
    if (!priv) { kfree(buf); return -1; }
    priv->disk_id       = part->drive_index;
    priv->start_lba     = part->start_lba / 4;
    priv->root_dir_lba  = pvd->root_dir_record.extent_lba;
    priv->root_dir_size = pvd->root_dir_record.data_length;
    kfree(buf);
    vfs_mount_t* mnt = (vfs_mount_t*)kmalloc(sizeof(vfs_mount_t));
    if (!mnt) { kfree(priv); return -1; }
    mnt->fs_private = priv;
    *out_mnt = mnt;
    return 0;
}
static int cdfs_vfs_open(vfs_mount_t* mnt, const char* rel_path, uint32_t flags, vfs_file_t** out_file) {
    if ((flags & 0x3) == VFS_O_WRONLY || (flags & 0x3) == VFS_O_RDWR || (flags & VFS_O_CREAT)) {
        return -1;
    }

    cdfs_priv_t* priv = (cdfs_priv_t*)mnt->fs_private;
    struct cdfs_dir_record rec;
    if (cdfs_resolve_entry(priv, rel_path, &rec) <= 0) {
        return -1;
    }
    int is_dir = (rec.flags & ISO_FLAG_DIR) ? 1 : 0;
    if ((flags & VFS_O_DIRECTORY) && !is_dir) return -1;
    if (!(flags & VFS_O_DIRECTORY) && is_dir) return -1;
    cdfs_file_priv_t* fpriv = (cdfs_file_priv_t*)kmalloc(sizeof(cdfs_file_priv_t));
    if (!fpriv) return -1;
    fpriv->extent_lba = rec.extent_lba;
    fpriv->size       = rec.data_length;
    fpriv->flags      = rec.flags;
    fpriv->dir_cache  = NULL;
    fpriv->dir_offset = 0;
    memcpy(fpriv->recording_time, rec.recording_time, 7);
    if (is_dir) {
        uint32_t sectors = (rec.data_length + ISO_SECTOR_SIZE - 1) / ISO_SECTOR_SIZE;
        if (sectors == 0) sectors = 1;
        fpriv->dir_cache = (uint8_t*)kmalloc(sectors * ISO_SECTOR_SIZE);
        if (!fpriv->dir_cache || cdfs_read_blocks(priv->disk_id, rec.extent_lba, sectors, fpriv->dir_cache) != 0) {
            if (fpriv->dir_cache) kfree(fpriv->dir_cache);
            kfree(fpriv);
            return -1;
        }
    }
    vfs_file_t* vfile = (vfs_file_t*)kmalloc(sizeof(vfs_file_t));
    if (!vfile) {
        if (fpriv->dir_cache) kfree(fpriv->dir_cache);
        kfree(fpriv);
        return -1;
    }
    vfile->ops          = &cdfs_file_ops;
    vfile->private_data = fpriv;
    *out_file = vfile;
    return 0;
}

static int cdfs_vfs_stat(vfs_mount_t* mnt, const char* rel_path, vfs_stat_t* out_stat) {
    cdfs_priv_t* priv = (cdfs_priv_t*)mnt->fs_private;
    struct cdfs_dir_record rec;
    if (cdfs_resolve_entry(priv, rel_path, &rec) <= 0) {
        return -1;
    }
    if (rec.flags & ISO_FLAG_DIR) {
        out_stat->type = VFS_TYPE_DIR;
        out_stat->size = 0;
        out_stat->mode = 0555;
    } else {
        out_stat->type = VFS_TYPE_FILE;
        out_stat->size = rec.data_length;
        out_stat->mode = 0444;
    }
    uint64_t ts = iso_time_to_unix(rec.recording_time);
    out_stat->mtime = ts;
    out_stat->ctime = ts;
    return 0;
}

static fs_driver_t cdfs_driver = {
    .name    = "cdfs",
    .mount   = cdfs_vfs_mount,
    .unmount = NULL,
    .open    = cdfs_vfs_open,
    .mkdir   = NULL,
    .unlink  = NULL,
    .stat    = cdfs_vfs_stat
};

void cdfs_register() {
    vfs_register_driver(&cdfs_driver);
}