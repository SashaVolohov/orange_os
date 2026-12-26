#include "core.h"
#include "ff.h"
#include "disk.h"

typedef struct {
    FATFS fs;
    BYTE pdrv;
} fatfs_priv_t;

static void build_fat_path(BYTE pdrv, const char* rel_path, char* out, size_t max_len) {
    size_t idx = 0;
    if (pdrv >= 10) out[idx++] = '0' + (pdrv / 10);
    out[idx++] = '0' + (pdrv % 10);
    out[idx++] = ':';

    if (rel_path[0] != '/') out[idx++] = '/';

    for (size_t i = 0; rel_path[i] && idx + 1 < max_len; i++) {
        out[idx++] = rel_path[i];
    }
    out[idx] = '\0';
}

static int64_t fat_read(vfs_file_t* file, void* buf, size_t size) {
    if (file->flags & VFS_O_DIRECTORY) return -1;
    FIL* fp = (FIL*)file->private_data;
    
    uint8_t* dst = (uint8_t*)buf;
    size_t total_read = 0;
    const size_t CHUNK_SIZE = 65536;

    while (total_read < size) {
        UINT to_read = (size - total_read > CHUNK_SIZE) ? CHUNK_SIZE : (UINT)(size - total_read);
        UINT br = 0;
        if (f_read(fp, dst + total_read, to_read, &br) != FR_OK) {
            return -1;
        }
        total_read += br;
        if (br < to_read) break;
    }

    file->pos = f_tell(fp);
    return (int64_t)total_read;
}

static int64_t fat_write(vfs_file_t* file, const void* buf, size_t size) {
    if (file->flags & VFS_O_DIRECTORY) return -1;
    FIL* fp = (FIL*)file->private_data;
    UINT bw = 0;
    if (f_write(fp, buf, (UINT)size, &bw) != FR_OK) return -1;
    file->pos = f_tell(fp);
    return (int64_t)bw;
}

static int64_t fat_seek(vfs_file_t* file, int64_t offset, int whence) {
    if (file->flags & VFS_O_DIRECTORY) return -1;
    FIL* fp = (FIL*)file->private_data;
    FSIZE_t target = 0;

    if (whence == VFS_SEEK_SET)      target = (FSIZE_t)offset;
    else if (whence == VFS_SEEK_CUR) target = f_tell(fp) + offset;
    else if (whence == VFS_SEEK_END) target = f_size(fp) + offset;
    else return -1;

    if (f_lseek(fp, target) != FR_OK) return -1;
    file->pos = f_tell(fp);
    return (int64_t)file->pos;
}

static int fat_readdir(vfs_file_t* dir, vfs_dirent_t* entry) {
    if (!(dir->flags & VFS_O_DIRECTORY)) return -1;
    DIR* dp = (DIR*)dir->private_data;
    FILINFO fno;

    if (f_readdir(dp, &fno) != FR_OK) return -1;
    if (fno.fname[0] == '\0') return 0;

    size_t i = 0;
    for (; i + 1 < sizeof(entry->name) && fno.fname[i]; i++) {
        entry->name[i] = fno.fname[i];
    }
    entry->name[i] = '\0';

    entry->type = (fno.fattrib & AM_DIR) ? VFS_TYPE_DIR : VFS_TYPE_FILE;
    entry->size = (fno.fattrib & AM_DIR) ? 0 : (uint64_t)fno.fsize;
    return 1;
}

static int fat_close(vfs_file_t* file) {
    FRESULT res;
    if (file->flags & VFS_O_DIRECTORY) {
        DIR* dp = (DIR*)file->private_data;
        res = f_closedir(dp);
        kfree(dp);
    } else {
        FIL* fp = (FIL*)file->private_data;
        res = f_close(fp);
        kfree(fp);
    }
    kfree(file);
    return (res == FR_OK) ? 0 : -1;
}

static int fat_fstat(vfs_file_t* file, vfs_stat_t* out_stat) {
    if (file->flags & VFS_O_DIRECTORY) {
        out_stat->type = VFS_TYPE_DIR;
        out_stat->size = 0;
        out_stat->mode = 0755;
    } else {
        FIL* fp = (FIL*)file->private_data;
        out_stat->type = VFS_TYPE_FILE;
        out_stat->size = (uint64_t)f_size(fp);
        out_stat->mode = 0644;
    }
    out_stat->mtime = 0;
    out_stat->ctime = 0;
    return 0;
}

static file_ops_t fatfs_file_ops = {
    .read    = fat_read,
    .write   = fat_write,
    .seek    = fat_seek,
    .readdir = fat_readdir,
    .close   = fat_close,
    .fstat = fat_fstat
};

static int is_valid_fat_vbr(const uint8_t* vbr) {
    if (vbr[510] != 0x55 || vbr[511] != 0xAA) return 0;
    if (vbr[0] != 0xEB && vbr[0] != 0xE9) return 0;

    uint16_t bytes_per_sec = *(const uint16_t*)(vbr + 0x0B);
    if (bytes_per_sec != 512) return 0;

    uint8_t sec_per_clus = vbr[0x0D];
    if (sec_per_clus == 0 || (sec_per_clus & (sec_per_clus - 1)) != 0) return 0;

    uint8_t num_fats = vbr[0x10];
    if (num_fats == 0 || num_fats > 2) return 0;

    int is_fat12_16 = (memcmp(vbr + 0x36, "FAT12   ", 8) == 0) ||
                      (memcmp(vbr + 0x36, "FAT16   ", 8) == 0);
    int is_fat32    = (memcmp(vbr + 0x52, "FAT32   ", 8) == 0);

    return (is_fat12_16 || is_fat32);
}

static int fat_mount(int partition_id, vfs_mount_t** out_mnt) {
    Partition* part = get_partition(partition_id);
    if (!part) return -1;

    Drive* disk = get_disk(part->drive_index);
    if (!disk || disk->atapi != 0) return -1;

    uint8_t* vbr = (uint8_t*)kmalloc(4096);
    if (!vbr) return -1;

    if (sys_disk_read(part->drive_index, part->start_lba, 1, (uint64_t)vbr) != 0) {
        kfree(vbr);
        return -1;
    }

    int valid = is_valid_fat_vbr(vbr);
    kfree(vbr);
    if (!valid) return -1;

    fatfs_priv_t* priv = (fatfs_priv_t*)kmalloc(sizeof(fatfs_priv_t) + 2048);
    if (!priv) return -1;
    priv->pdrv = (BYTE)partition_id;

    char drv_str[16];
    build_fat_path(priv->pdrv, "", drv_str, sizeof(drv_str));

    if (f_mount(&priv->fs, drv_str, 1) != FR_OK) {
        kfree(priv);
        return -1;
    }

    vfs_mount_t* mnt = (vfs_mount_t*)kmalloc(sizeof(vfs_mount_t) + 2048);
    if (!mnt) {
        f_mount(NULL, drv_str, 0);
        kfree(priv);
        return -1;
    }

    mnt->fs_private = priv;
    *out_mnt = mnt;
    return 0;
}

static int fat_open(vfs_mount_t* mnt, const char* rel_path, uint32_t flags, vfs_file_t** out_file) {
    fatfs_priv_t* priv = (fatfs_priv_t*)mnt->fs_private;
    char fat_path[1024];
    build_fat_path(priv->pdrv, rel_path, fat_path, sizeof(fat_path));

    vfs_file_t* vfile = (vfs_file_t*)kmalloc(sizeof(vfs_file_t));
    if (!vfile) return -1;
    vfile->ops = &fatfs_file_ops;

    if (flags & VFS_O_DIRECTORY) {
        DIR* dp = (DIR*)kmalloc(sizeof(DIR));
        if (!dp) { kfree(vfile); return -1; }

        if (f_opendir(dp, fat_path) != FR_OK) {
            kfree(dp);
            kfree(vfile);
            return -1;
        }
        vfile->private_data = dp;
    } else {
        FIL* fp = (FIL*)kmalloc(sizeof(FIL) + 512);
        if (!fp) { kfree(vfile); return -1; }

        BYTE mode = 0;
        if ((flags & 0x3) == VFS_O_RDONLY) mode |= FA_READ;
        if ((flags & 0x3) == VFS_O_WRONLY) mode |= FA_WRITE;
        if ((flags & 0x3) == VFS_O_RDWR)   mode |= (FA_READ | FA_WRITE);

        if (flags & VFS_O_CREAT) {
            if (flags & VFS_O_TRUNC)       mode |= FA_CREATE_ALWAYS;
            else if (flags & VFS_O_APPEND) mode |= FA_OPEN_APPEND;
            else                           mode |= FA_OPEN_ALWAYS;
        } else if (flags & VFS_O_TRUNC) {
            mode |= FA_CREATE_ALWAYS;
        }

        if (f_open(fp, fat_path, mode) != FR_OK) {
            kfree(fp);
            kfree(vfile);
            return -1;
        }
        vfile->private_data = fp;
    }

    *out_file = vfile;
    return 0;
}

static int fat_mkdir(vfs_mount_t* mnt, const char* rel_path) {
    fatfs_priv_t* priv = (fatfs_priv_t*)mnt->fs_private;
    char fat_path[1024];
    build_fat_path(priv->pdrv, rel_path, fat_path, sizeof(fat_path));
    return (f_mkdir(fat_path) == FR_OK) ? 0 : -1;
}

static int fat_unlink(vfs_mount_t* mnt, const char* rel_path) {
    fatfs_priv_t* priv = (fatfs_priv_t*)mnt->fs_private;
    char fat_path[1024];
    build_fat_path(priv->pdrv, rel_path, fat_path, sizeof(fat_path));
    return (f_unlink(fat_path) == FR_OK) ? 0 : -1;
}

static uint64_t fat_time_to_unix(WORD fdate, WORD ftime) {
    uint32_t year  = ((fdate >> 9) & 0x7F) + 1980;
    uint32_t month = (fdate >> 5) & 0x0F;
    uint32_t day   = fdate & 0x1F;
    uint32_t hour  = (ftime >> 11) & 0x1F;
    uint32_t min   = (ftime >> 5) & 0x3F;
    uint32_t sec   = (ftime & 0x1F) * 2;

    if (month == 0) month = 1;
    if (day == 0) day = 1;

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

static int fat_stat(vfs_mount_t* mnt, const char* rel_path, vfs_stat_t* out_stat) {
    fatfs_priv_t* priv = (fatfs_priv_t*)mnt->fs_private;
    char fat_path[1024];
    build_fat_path(priv->pdrv, rel_path, fat_path, sizeof(fat_path));

    FILINFO fno;
    if (f_stat(fat_path, &fno) != FR_OK) {
        return -1;
    }

    if (fno.fattrib & AM_DIR) {
        out_stat->type = VFS_TYPE_DIR;
        out_stat->size = 0;
        out_stat->mode = (fno.fattrib & AM_RDO) ? 0555 : 0755;
    } else {
        out_stat->type = VFS_TYPE_FILE;
        out_stat->size = (uint64_t)fno.fsize;
        out_stat->mode = (fno.fattrib & AM_RDO) ? 0444 : 0644;
    }

    uint64_t ts = fat_time_to_unix(fno.fdate, fno.ftime);
    out_stat->mtime = ts;
    out_stat->ctime = ts;
    return 0;
}

static fs_driver_t fatfs_driver = {
    .name    = "fatfs",
    .mount   = fat_mount,
    .unmount = NULL,
    .open    = fat_open,
    .mkdir   = fat_mkdir,
    .unlink  = fat_unlink,
    .stat = fat_stat,
};

void fatfs_register() {
    vfs_register_driver(&fatfs_driver);
}