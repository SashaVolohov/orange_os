#include "ntfs.h"
#include "core.h"
#include "disk.h"
#include "terminal.h"

typedef struct {
    uint64_t lcn;
    uint64_t length;
} ntfs_data_run_t;

extern uint32_t* fb_back_buffer;

typedef struct {
    int disk_id;
    uint64_t start_lba;
    uint32_t bytes_per_sector;
    uint32_t sectors_per_cluster;
    uint32_t bytes_per_cluster;
    uint32_t mft_record_size;
    uint32_t index_block_size;

    ntfs_data_run_t* mft_runs;
    size_t mft_runs_count;
} ntfs_priv_t;

typedef struct {
    uint64_t mft_index;
    uint64_t size;
    uint8_t  is_dir;
    uint64_t ctime;
    uint64_t mtime;

    uint8_t* resident_data;
    ntfs_data_run_t* data_runs;
    size_t data_runs_count;

    vfs_dirent_t* dir_entries;
    size_t dir_count;
    size_t dir_pos;
} ntfs_file_priv_t;

static uint64_t ntfs_filetime_to_unix(uint64_t ft) {
    if (ft < 116444736000000000ULL) return 0;
    return (ft / 10000000ULL) - 11644473600ULL;
}

static void ntfs_utf16le_to_utf8(const uint16_t* src, size_t utf16_len, char* dst, size_t dst_max) {
    size_t out = 0;
    for (size_t i = 0; i < utf16_len && out + 1 < dst_max; i++) {
        uint16_t ch = src[i];
        if (ch < 0x80) {
            dst[out++] = (char)ch;
        } else if (ch < 0x800) {
            if (out + 2 >= dst_max) break;
            dst[out++] = (char)(0xC0 | (ch >> 6));
            dst[out++] = (char)(0x80 | (ch & 0x3F));
        } else {
            if (out + 3 >= dst_max) break;
            dst[out++] = (char)(0xE0 | (ch >> 12));
            dst[out++] = (char)(0x80 | ((ch >> 6) & 0x3F));
            dst[out++] = (char)(0x80 | (ch & 0x3F));
        }
    }
    dst[out] = '\0';
}

static int ntfs_name_equals(const char* a, const char* b) {
    size_t i = 0;
    while (a[i] && b[i]) {
        char c1 = a[i];
        char c2 = b[i];
        if (c1 >= 'A' && c1 <= 'Z') c1 += ('a' - 'A');
        if (c2 >= 'A' && c2 <= 'Z') c2 += ('a' - 'A');
        if (c1 != c2) return 0;
        i++;
    }
    return (a[i] == '\0' && b[i] == '\0');
}

static int ntfs_read_sectors(ntfs_priv_t* priv, uint64_t rel_lba, uint32_t count, void* buf) {
    return sys_disk_read(priv->disk_id, priv->start_lba + rel_lba, count, (uint64_t)buf);
}

static int ntfs_read_clusters(ntfs_priv_t* priv, uint64_t lcn, uint32_t count, void* buf) {
    uint64_t lba = lcn * priv->sectors_per_cluster;
    uint32_t sectors = count * priv->sectors_per_cluster;
    return ntfs_read_sectors(priv, lba, sectors, buf);
}

static int ntfs_apply_fixup(uint8_t* record, uint32_t record_size, uint16_t usa_offset, uint16_t usa_count, uint32_t sector_size) {
    if (usa_count < 2 || (uint32_t)usa_offset + (uint32_t)usa_count * 2U > record_size) {
        return -1;
    }

    uint16_t* usa = (uint16_t*)(record + usa_offset);
    uint16_t update_seq_num = usa[0];
    uint32_t sectors = record_size / sector_size;

    if ((uint32_t)(usa_count - 1) < sectors) {
        sectors = (uint32_t)(usa_count - 1);
    }

    for (uint32_t i = 0; i < sectors; i++) {
        uint16_t* sector_end = (uint16_t*)(record + (i + 1) * sector_size - 2);
        if (*sector_end != update_seq_num) {
            return -1;
        }
        *sector_end = usa[i + 1];
    }
    return 0;
}

static ntfs_data_run_t* ntfs_parse_data_runs(const uint8_t* run_list, size_t max_bytes, size_t* out_count) {
    size_t capacity = 8;
    size_t count = 0;
    ntfs_data_run_t* runs = (ntfs_data_run_t*)kmalloc(capacity * sizeof(ntfs_data_run_t));
    if (!runs) return NULL;

    size_t pos = 0;
    int64_t current_lcn = 0;

    while (pos < max_bytes) {
        uint8_t header = run_list[pos++];
        if (header == 0) break;

        uint8_t len_bytes = header & 0x0F;
        uint8_t off_bytes = (header >> 4) & 0x0F;

        if (len_bytes == 0 || pos + len_bytes + off_bytes > max_bytes) {
            kfree(runs);
            return NULL;
        }

        uint64_t run_length = 0;
        for (uint8_t i = 0; i < len_bytes; i++) {
            run_length |= ((uint64_t)run_list[pos++]) << (i * 8);
        }

        int64_t run_offset = 0;
        if (off_bytes > 0) {
            for (uint8_t i = 0; i < off_bytes; i++) {
                run_offset |= ((uint64_t)run_list[pos++]) << (i * 8);
            }
            if (run_list[pos - 1] & 0x80) {
                for (uint8_t i = off_bytes; i < 8; i++) {
                    run_offset |= (0xFFULL << (i * 8));
                }
            }
        }

        current_lcn += run_offset;

        if (count >= capacity) {
            capacity *= 2;
            ntfs_data_run_t* new_runs = (ntfs_data_run_t*)krealloc(runs, capacity * sizeof(ntfs_data_run_t));
            if (!new_runs) {
                kfree(runs);
                return NULL;
            }
            runs = new_runs;
        }

        runs[count].lcn = (off_bytes == 0) ? UINT64_MAX : (uint64_t)current_lcn;
        runs[count].length = run_length;
        count++;
    }

    *out_count = count;
    return runs;
}

static ntfs_attr_header_t* ntfs_find_attribute(uint8_t* mft_record, uint32_t record_size, uint32_t attr_type) {
    ntfs_mft_header_t* hdr = (ntfs_mft_header_t*)mft_record;
    uint32_t offset = hdr->first_attr_offset;

    while (offset + sizeof(ntfs_attr_header_t) <= record_size) {
        ntfs_attr_header_t* attr = (ntfs_attr_header_t*)(mft_record + offset);
        if (attr->type == NTFS_ATTR_END || attr->length == 0) {
            break;
        }
        if (attr->type == attr_type) {
            if (attr_type != NTFS_ATTR_DATA || attr->name_length == 0) {
                return attr;
            }
        }
        offset += attr->length;
    }
    return NULL;
}

static int64_t ntfs_read_from_runs(ntfs_priv_t* priv, const ntfs_data_run_t* runs, size_t runs_count,
                                   uint64_t offset, void* out_buf, size_t size) {
    uint8_t* dst = (uint8_t*)out_buf;
    size_t total_read = 0;
    uint64_t cur_vcn_start = 0;

    uint8_t* cluster_buf = (uint8_t*)kmalloc(priv->bytes_per_cluster);
    if (!cluster_buf) return -1;

    for (size_t i = 0; i < runs_count && total_read < size; i++) {
        uint64_t run_byte_start = cur_vcn_start * priv->bytes_per_cluster;
        uint64_t run_byte_len   = runs[i].length * priv->bytes_per_cluster;
        uint64_t run_byte_end   = run_byte_start + run_byte_len;

        if (offset < run_byte_end) {
            uint64_t offset_in_run = (offset > run_byte_start) ? (offset - run_byte_start) : 0;
            uint64_t avail_in_run  = run_byte_len - offset_in_run;
            size_t to_copy = (size - total_read < avail_in_run) ? (size - total_read) : (size_t)avail_in_run;

            if (runs[i].lcn == UINT64_MAX) {
                memset(dst + total_read, 0, to_copy);
            } else {
                uint64_t start_cluster = runs[i].lcn + (offset_in_run / priv->bytes_per_cluster);
                uint32_t off_in_cluster = (uint32_t)(offset_in_run % priv->bytes_per_cluster);
                size_t copied_in_run = 0;

                while (copied_in_run < to_copy) {
                    if (ntfs_read_clusters(priv, start_cluster, 1, cluster_buf) != 0) {
                        kfree(cluster_buf);
                        return -1;
                    }
                    size_t chunk = priv->bytes_per_cluster - off_in_cluster;
                    if (chunk > to_copy - copied_in_run) {
                        chunk = to_copy - copied_in_run;
                    }
                    memcpy(dst + total_read + copied_in_run, cluster_buf + off_in_cluster, chunk);
                    copied_in_run += chunk;
                    start_cluster++;
                    off_in_cluster = 0;
                }
            }

            total_read += to_copy;
            offset += to_copy;
        }

        cur_vcn_start += runs[i].length;
    }

    kfree(cluster_buf);
    return (int64_t)total_read;
}

static int ntfs_read_mft_record(ntfs_priv_t* priv, uint64_t record_index, uint8_t* out_record) {
    uint64_t byte_offset = record_index * priv->mft_record_size;

    if (ntfs_read_from_runs(priv, priv->mft_runs, priv->mft_runs_count, byte_offset, out_record, priv->mft_record_size) != (int64_t)priv->mft_record_size) {
        return -1;
    }

    ntfs_mft_header_t* hdr = (ntfs_mft_header_t*)out_record;
    if (hdr->signature != NTFS_FILE_SIGNATURE) {
        return -1;
    }

    if (ntfs_apply_fixup(out_record, priv->mft_record_size, hdr->usa_offset, hdr->usa_count, priv->bytes_per_sector) != 0) {
        return -1;
    }

    return 0;
}

static void ntfs_add_dir_entry(vfs_dirent_t** entries, size_t* count, size_t* cap,
                               const char* name, vfs_entry_type_t type, uint64_t size) {
    for (size_t i = 0; i < *count; i++) {
        if (strcmp((*entries)[i].name, name) == 0) {
            return;
        }
    }

    if (*count >= *cap) {
        size_t new_cap = (*cap == 0) ? 16 : (*cap * 2);
        vfs_dirent_t* new_arr = (vfs_dirent_t*)krealloc(*entries, new_cap * sizeof(vfs_dirent_t));
        if (!new_arr) return;
        *entries = new_arr;
        *cap = new_cap;
    }

    vfs_dirent_t* ent = &(*entries)[(*count)++];
    strncpy(ent->name, name, sizeof(ent->name) - 1);
    ent->name[sizeof(ent->name) - 1] = '\0';
    ent->type = type;
    ent->size = size;
}

static void ntfs_parse_index_entries(ntfs_priv_t* priv, uint8_t* entries_start, uint32_t max_len,
                                     vfs_dirent_t** entries, size_t* count, size_t* cap,
                                     const char* search_name, uint64_t* out_found_mft) {
    uint32_t offset = 0;
    uint8_t* temp_mft = (uint8_t*)kmalloc(priv->mft_record_size);
    if (!temp_mft) return;
    while (offset + sizeof(ntfs_index_entry_t) <= max_len) {
        ntfs_index_entry_t* ie = (ntfs_index_entry_t*)(entries_start + offset);
        if (ie->length == 0 || offset + ie->length > max_len) break;
        if (ie->flags & NTFS_INDEX_ENTRY_END) {
            break;
        }
        if (ie->key_length >= sizeof(ntfs_file_name_attr_t)) {
            ntfs_file_name_attr_t* fn = (ntfs_file_name_attr_t*)((uint8_t*)ie + sizeof(ntfs_index_entry_t));
            uint64_t mft_idx = ie->mft_ref & 0x0000FFFFFFFFFFFFULL;
            if (mft_idx >= 16 && fn->name_namespace != NTFS_NAMESPACE_DOS) {
                char utf8_name[1024];

                if (utf8_name[0] == '$' || (utf8_name[0] == '.' && utf8_name[1] == '\0')) {
                    offset += ie->length;
                    continue;
                }

                ntfs_utf16le_to_utf8(fn->name, fn->name_length, utf8_name, sizeof(utf8_name));

                if (search_name) {
                    if (ntfs_name_equals(utf8_name, search_name)) {
                        *out_found_mft = mft_idx;
                        kfree(temp_mft);
                        return;
                    }
                } else if (entries) {
                    vfs_entry_type_t type = VFS_TYPE_FILE;
                    uint64_t file_size = fn->data_size;
                    if (ntfs_read_mft_record(priv, mft_idx, temp_mft) == 0) {
                        ntfs_mft_header_t* mhdr = (ntfs_mft_header_t*)temp_mft;
                        if (mhdr->flags & NTFS_MFT_FLAG_DIRECTORY) {
                            type = VFS_TYPE_DIR;
                            file_size = 0;
                        } else {
                            ntfs_attr_header_t* data_attr = ntfs_find_attribute(temp_mft, priv->mft_record_size, NTFS_ATTR_DATA);
                            if (data_attr) {
                                file_size = data_attr->is_non_resident ? data_attr->non_resident.data_size : data_attr->resident.value_length;
                            }
                        }
                    }
                    ntfs_add_dir_entry(entries, count, cap, utf8_name, type, file_size);
                }
            }
        }
        offset += ie->length;
    }
    kfree(temp_mft);
}

static int ntfs_scan_directory(ntfs_priv_t* priv, uint64_t dir_mft_idx,
                                const char* search_name, uint64_t* out_found_mft,
                                vfs_dirent_t** out_entries, size_t* out_count) {

    uint8_t* mft_rec = (uint8_t*)kmalloc(priv->mft_record_size);
    if (!mft_rec) return -1;
    if (ntfs_read_mft_record(priv, dir_mft_idx, mft_rec) != 0) {
        kfree(mft_rec);
        return -1;
    }
    ntfs_mft_header_t* hdr = (ntfs_mft_header_t*)mft_rec;
    if (!(hdr->flags & NTFS_MFT_FLAG_DIRECTORY)) {
        kfree(mft_rec);
        return -1;
    }
    size_t count = 0, cap = 0;
    vfs_dirent_t* entries = NULL;
    if (out_found_mft) *out_found_mft = UINT64_MAX;
    ntfs_attr_header_t* ir_attr = ntfs_find_attribute(mft_rec, priv->mft_record_size, NTFS_ATTR_INDEX_ROOT);
    if (ir_attr && !ir_attr->is_non_resident) {
        ntfs_index_root_t* ir = (ntfs_index_root_t*)((uint8_t*)ir_attr + ir_attr->resident.value_offset);
        uint8_t* entries_ptr = (uint8_t*)&ir->header + ir->header.entries_offset;
        uint32_t entries_len = ir->header.index_length - ir->header.entries_offset;
        ntfs_parse_index_entries(priv, entries_ptr, entries_len, &entries, &count, &cap, search_name, out_found_mft);
        if (search_name && *out_found_mft != UINT64_MAX) {
            kfree(mft_rec);
            return 1;
        }
    }
    ntfs_attr_header_t* ia_attr = ntfs_find_attribute(mft_rec, priv->mft_record_size, NTFS_ATTR_INDEX_ALLOCATION);

    if (ia_attr && ia_attr->is_non_resident) {
        size_t runs_count = 0;
        const uint8_t* run_ptr = (const uint8_t*)ia_attr + ia_attr->non_resident.data_runs_offset;
        size_t max_run_bytes = ia_attr->length - ia_attr->non_resident.data_runs_offset;

        ntfs_data_run_t* runs = ntfs_parse_data_runs(run_ptr, max_run_bytes, &runs_count);
        if (runs) {
            uint64_t total_bytes = ia_attr->non_resident.data_size;
            if (total_bytes == 0) {
                total_bytes = ia_attr->non_resident.allocated_size;
            }
            uint8_t* indx_buf = (uint8_t*)kmalloc(priv->index_block_size);
            if (indx_buf) {
                for (uint64_t off = 0; off + priv->index_block_size <= total_bytes; off += priv->index_block_size) {
                    if (ntfs_read_from_runs(priv, runs, runs_count, off, indx_buf, priv->index_block_size) != (int64_t)priv->index_block_size) {
                        continue;
                    }
                    ntfs_indx_block_t* ib = (ntfs_indx_block_t*)indx_buf;
                    if (ib->signature != NTFS_INDX_SIGNATURE) continue;
                    if (ntfs_apply_fixup(indx_buf, priv->index_block_size, ib->usa_offset, ib->usa_count, priv->bytes_per_sector) != 0) {
                        continue;
                    }
                    uint8_t* entries_ptr = (uint8_t*)&ib->header + ib->header.entries_offset;
                    uint32_t entries_len = ib->header.index_length - ib->header.entries_offset;
                    ntfs_parse_index_entries(priv, entries_ptr, entries_len, &entries, &count, &cap, search_name, out_found_mft);
                    if (search_name && *out_found_mft != UINT64_MAX) {
                        kfree(indx_buf);
                        kfree(runs);
                        kfree(mft_rec);
                        return 1;
                    }
                }
                kfree(indx_buf);
            }
            kfree(runs);
        }
    }
    kfree(mft_rec);
    if (search_name) {
        return 0;
    }
    if (out_entries) *out_entries = entries;
    if (out_count) *out_count = count;
    return 0;
}

static int ntfs_resolve_path(ntfs_priv_t* priv, const char* rel_path, uint64_t* out_mft_idx) {
    if (!rel_path || rel_path[0] == '\0' || (rel_path[0] == '/' && rel_path[1] == '\0')) {
        *out_mft_idx = NTFS_MFT_ROOT_DIR;
        return 1;
    }
    uint64_t cur_mft = NTFS_MFT_ROOT_DIR;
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
        uint64_t next_mft = UINT64_MAX;
        int res = ntfs_scan_directory(priv, cur_mft, component, &next_mft, NULL, NULL);
        if (res <= 0 || next_mft == UINT64_MAX) {
            return 0;
        }
        cur_mft = next_mft;
    }
    *out_mft_idx = cur_mft;
    return 1;
}

static int64_t ntfs_vfs_read(vfs_file_t* file, void* buf, size_t size) {
    if (file->flags & VFS_O_DIRECTORY) return -1;
    ntfs_priv_t* priv = (ntfs_priv_t*)file->mount->fs_private;
    ntfs_file_priv_t* fpriv = (ntfs_file_priv_t*)file->private_data;
    if (file->pos >= fpriv->size || size == 0) return 0;
    uint64_t remaining = fpriv->size - file->pos;
    if (size > remaining) size = (size_t)remaining;
    if (fpriv->resident_data) {
        memcpy(buf, fpriv->resident_data + file->pos, size);
        file->pos += size;
        return (int64_t)size;
    }
    if (fpriv->data_runs) {
        int64_t read_bytes = ntfs_read_from_runs(priv, fpriv->data_runs, fpriv->data_runs_count, file->pos, buf, size);
        if (read_bytes > 0) {
            file->pos += (uint64_t)read_bytes;
        }
        return read_bytes;
    }
    return 0;
}

static int64_t ntfs_vfs_write(vfs_file_t* file, const void* buf, size_t size) {
    (void)file; (void)buf; (void)size;
    return -1;
}

static int64_t ntfs_vfs_seek(vfs_file_t* file, int64_t offset, int whence) {
    if (file->flags & VFS_O_DIRECTORY) return -1;
    ntfs_file_priv_t* fpriv = (ntfs_file_priv_t*)file->private_data;
    int64_t new_pos = 0;
    if (whence == VFS_SEEK_SET)      new_pos = offset;
    else if (whence == VFS_SEEK_CUR) new_pos = (int64_t)file->pos + offset;
    else if (whence == VFS_SEEK_END) new_pos = (int64_t)fpriv->size + offset;
    else return -1;
    if (new_pos < 0) return -1;
    file->pos = (uint64_t)new_pos;
    return new_pos;
}

static int ntfs_vfs_readdir(vfs_file_t* dir, vfs_dirent_t* entry) {
    if (!(dir->flags & VFS_O_DIRECTORY)) return -1;
    ntfs_file_priv_t* fpriv = (ntfs_file_priv_t*)dir->private_data;
    if (!fpriv->dir_entries || fpriv->dir_pos >= fpriv->dir_count) {
        return 0;
    }
    memcpy(entry, &fpriv->dir_entries[fpriv->dir_pos++], sizeof(vfs_dirent_t));
    return 1;
}

static int ntfs_vfs_fstat(vfs_file_t* file, vfs_stat_t* out_stat) {
    ntfs_file_priv_t* fpriv = (ntfs_file_priv_t*)file->private_data;
    if (fpriv->is_dir) {
        out_stat->type = VFS_TYPE_DIR;
        out_stat->size = 0;
        out_stat->mode = 0555;
    } else {
        out_stat->type = VFS_TYPE_FILE;
        out_stat->size = fpriv->size;
        out_stat->mode = 0444;
    }
    out_stat->ctime = fpriv->ctime;
    out_stat->mtime = fpriv->mtime;
    return 0;
}

static int ntfs_vfs_close(vfs_file_t* file) {
    ntfs_file_priv_t* fpriv = (ntfs_file_priv_t*)file->private_data;
    if (fpriv) {
        if (fpriv->resident_data) kfree(fpriv->resident_data);
        if (fpriv->data_runs) kfree(fpriv->data_runs);
        if (fpriv->dir_entries) kfree(fpriv->dir_entries);
        kfree(fpriv);
    }
    kfree(file);
    return 0;
}

static file_ops_t ntfs_file_ops = {
    .read    = ntfs_vfs_read,
    .write   = ntfs_vfs_write,
    .seek    = ntfs_vfs_seek,
    .readdir = ntfs_vfs_readdir,
    .fstat   = ntfs_vfs_fstat,
    .close   = ntfs_vfs_close
};

static int ntfs_vfs_mount(int partition_id, vfs_mount_t** out_mnt) {
    Partition* part = get_partition(partition_id);
    if (!part) return -1;
    uint8_t* boot_sector = (uint8_t*)kmalloc(512);
    if (!boot_sector) return -1;
    if (sys_disk_read(part->drive_index, part->start_lba, 1, (uint64_t)boot_sector) != 0) {
        kfree(boot_sector);
        return -1;
    }
    ntfs_bpb_t* bpb = (ntfs_bpb_t*)boot_sector;
    if (memcmp(bpb->oem_id, "NTFS    ", 8) != 0 || bpb->bytes_per_sector == 0 || bpb->sectors_per_cluster == 0) {
        kfree(boot_sector);
        return -1;
    }

    ntfs_priv_t* priv = (ntfs_priv_t*)kcalloc(1, sizeof(ntfs_priv_t));
    if (!priv) {
        kfree(boot_sector);
        return -1;
    }
    priv->disk_id             = part->drive_index;
    priv->start_lba           = part->start_lba;
    priv->bytes_per_sector    = bpb->bytes_per_sector;
    priv->sectors_per_cluster = bpb->sectors_per_cluster;
    priv->bytes_per_cluster   = priv->bytes_per_sector * priv->sectors_per_cluster;
    if (bpb->clusters_per_mft_record > 0) {
        priv->mft_record_size = (uint32_t)bpb->clusters_per_mft_record * priv->bytes_per_cluster;
    } else {
        priv->mft_record_size = 1U << (uint32_t)(-bpb->clusters_per_mft_record);
    }
    if (bpb->clusters_per_index_block > 0) {
        priv->index_block_size = (uint32_t)bpb->clusters_per_index_block * priv->bytes_per_cluster;
    } else {
        priv->index_block_size = 1U << (uint32_t)(-bpb->clusters_per_index_block);
    }
    uint64_t mft_start_cluster = bpb->mft_cluster;
    kfree(boot_sector);
    uint8_t* mft0 = (uint8_t*)kmalloc(priv->mft_record_size);
    if (!mft0) {
        kfree(priv);
        return -1;
    }
    uint32_t mft_sectors = priv->mft_record_size / priv->bytes_per_sector;
    if (ntfs_read_sectors(priv, mft_start_cluster * priv->sectors_per_cluster, mft_sectors, mft0) != 0) {
        kfree(mft0);
        kfree(priv);
        return -1;
    }
    ntfs_mft_header_t* mft0_hdr = (ntfs_mft_header_t*)mft0;
    if (mft0_hdr->signature != NTFS_FILE_SIGNATURE || ntfs_apply_fixup(mft0, priv->mft_record_size, mft0_hdr->usa_offset, mft0_hdr->usa_count, priv->bytes_per_sector) != 0) {
        kfree(mft0);
        kfree(priv);
        return -1;
    }
    ntfs_attr_header_t* mft_data = ntfs_find_attribute(mft0, priv->mft_record_size, NTFS_ATTR_DATA);
    if (!mft_data || !mft_data->is_non_resident) {
        kfree(mft0);
        kfree(priv);
        return -1;
    }
    const uint8_t* run_ptr = (const uint8_t*)mft_data + mft_data->non_resident.data_runs_offset;
    size_t max_run_bytes = mft_data->length - mft_data->non_resident.data_runs_offset;
    priv->mft_runs = ntfs_parse_data_runs(run_ptr, max_run_bytes, &priv->mft_runs_count);
    kfree(mft0);
    if (!priv->mft_runs || priv->mft_runs_count == 0) {
        kfree(priv);
        return -1;
    }
    vfs_mount_t* mnt = (vfs_mount_t*)kcalloc(1, sizeof(vfs_mount_t));
    if (!mnt) {
        kfree(priv->mft_runs);
        kfree(priv);
        return -1;
    }
    mnt->fs_private = priv;
    *out_mnt = mnt;
    return 0;
}

static int ntfs_vfs_open(vfs_mount_t* mnt, const char* rel_path, uint32_t flags, vfs_file_t** out_file) {
    if ((flags & 0x3) == VFS_O_WRONLY || (flags & 0x3) == VFS_O_RDWR || (flags & VFS_O_CREAT)) {
        return -1;
    }
    ntfs_priv_t* priv = (ntfs_priv_t*)mnt->fs_private;
    uint64_t mft_idx = UINT64_MAX;
    if (ntfs_resolve_path(priv, rel_path, &mft_idx) <= 0) {
        return -1;
    }
    uint8_t* mft_rec = (uint8_t*)kmalloc(priv->mft_record_size);
    if (!mft_rec) return -1;
    if (ntfs_read_mft_record(priv, mft_idx, mft_rec) != 0) {
        kfree(mft_rec);
        return -1;
    }
    ntfs_mft_header_t* hdr = (ntfs_mft_header_t*)mft_rec;
    int is_dir = (hdr->flags & NTFS_MFT_FLAG_DIRECTORY) ? 1 : 0;
    if ((flags & VFS_O_DIRECTORY) && !is_dir) {
        kfree(mft_rec);
        return -1;
    }
    if (!(flags & VFS_O_DIRECTORY) && is_dir) {
        kfree(mft_rec);
        return -1;
    }
    ntfs_file_priv_t* fpriv = (ntfs_file_priv_t*)kcalloc(1, sizeof(ntfs_file_priv_t));
    if (!fpriv) {
        kfree(mft_rec);
        return -1;
    }
    fpriv->mft_index = mft_idx;
    fpriv->is_dir    = (uint8_t)is_dir;
    ntfs_attr_header_t* std_attr = ntfs_find_attribute(mft_rec, priv->mft_record_size, NTFS_ATTR_STANDARD_INFO);
    if (std_attr && !std_attr->is_non_resident) {
        ntfs_std_info_t* si = (ntfs_std_info_t*)((uint8_t*)std_attr + std_attr->resident.value_offset);
        fpriv->ctime = ntfs_filetime_to_unix(si->creation_time);
        fpriv->mtime = ntfs_filetime_to_unix(si->modification_time);
    }
    if (is_dir) {
        ntfs_scan_directory(priv, mft_idx, NULL, NULL, &fpriv->dir_entries, &fpriv->dir_count);
    } else {
        ntfs_attr_header_t* data_attr = ntfs_find_attribute(mft_rec, priv->mft_record_size, NTFS_ATTR_DATA);
        if (data_attr) {
            if (!data_attr->is_non_resident) {
                fpriv->size = data_attr->resident.value_length;
                if (fpriv->size > 0) {
                    fpriv->resident_data = (uint8_t*)kmalloc(fpriv->size);
                    if (!fpriv->resident_data) {
                        kfree(fpriv);
                        kfree(mft_rec);
                        return -1;
                    }
                    memcpy(fpriv->resident_data, (uint8_t*)data_attr + data_attr->resident.value_offset, fpriv->size);
                }
            } else {
                if (data_attr->flags & 0x4001) {
                    kfree(fpriv);
                    kfree(mft_rec);
                    return -1;
                }
                fpriv->size = data_attr->non_resident.data_size;
                const uint8_t* run_ptr = (const uint8_t*)data_attr + data_attr->non_resident.data_runs_offset;
                size_t max_run_bytes = data_attr->length - data_attr->non_resident.data_runs_offset;
                fpriv->data_runs = ntfs_parse_data_runs(run_ptr, max_run_bytes, &fpriv->data_runs_count);
            }
        }
    }
    kfree(mft_rec);
    vfs_file_t* vfile = (vfs_file_t*)kcalloc(1, sizeof(vfs_file_t));
    if (!vfile) {
        if (fpriv->resident_data) kfree(fpriv->resident_data);
        if (fpriv->data_runs) kfree(fpriv->data_runs);
        if (fpriv->dir_entries) kfree(fpriv->dir_entries);
        kfree(fpriv);
        return -1;
    }
    vfile->ops          = &ntfs_file_ops;
    vfile->private_data = fpriv;
    *out_file = vfile;
    return 0;
}

static int ntfs_vfs_stat(vfs_mount_t* mnt, const char* rel_path, vfs_stat_t* out_stat) {
    ntfs_priv_t* priv = (ntfs_priv_t*)mnt->fs_private;
    uint64_t mft_idx = UINT64_MAX;
    if (ntfs_resolve_path(priv, rel_path, &mft_idx) <= 0) {
        return -1;
    }
    uint8_t* mft_rec = (uint8_t*)kmalloc(priv->mft_record_size);
    if (!mft_rec) return -1;
    if (ntfs_read_mft_record(priv, mft_idx, mft_rec) != 0) {
        kfree(mft_rec);
        return -1;
    }
    ntfs_mft_header_t* hdr = (ntfs_mft_header_t*)mft_rec;
    if (hdr->flags & NTFS_MFT_FLAG_DIRECTORY) {
        out_stat->type = VFS_TYPE_DIR;
        out_stat->size = 0;
        out_stat->mode = 0555;
    } else {
        out_stat->type = VFS_TYPE_FILE;
        out_stat->mode = 0444;
        out_stat->size = 0;
        ntfs_attr_header_t* data_attr = ntfs_find_attribute(mft_rec, priv->mft_record_size, NTFS_ATTR_DATA);
        if (data_attr) {
            out_stat->size = data_attr->is_non_resident ? data_attr->non_resident.data_size : data_attr->resident.value_length;
        }
    }
    ntfs_attr_header_t* std_attr = ntfs_find_attribute(mft_rec, priv->mft_record_size, NTFS_ATTR_STANDARD_INFO);
    if (std_attr && !std_attr->is_non_resident) {
        ntfs_std_info_t* si = (ntfs_std_info_t*)((uint8_t*)std_attr + std_attr->resident.value_offset);
        out_stat->ctime = ntfs_filetime_to_unix(si->creation_time);
        out_stat->mtime = ntfs_filetime_to_unix(si->modification_time);
    } else {
        out_stat->ctime = 0;
        out_stat->mtime = 0;
    }
    kfree(mft_rec);
    return 0;
}

static fs_driver_t ntfs_driver = {
    .name    = "ntfs",
    .mount   = ntfs_vfs_mount,
    .unmount = NULL,
    .open    = ntfs_vfs_open,
    .mkdir   = NULL,
    .unlink  = NULL,
    .stat    = ntfs_vfs_stat
};

void ntfs_register() {
    vfs_register_driver(&ntfs_driver);
}