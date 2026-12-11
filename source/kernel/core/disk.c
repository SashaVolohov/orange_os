#include "ata.h"
#include "ahci.h"
#include "nvme.h"
#include "disk.h"
#include "pci.h"
#include "xhci.h"

Drive drives[64];
int total_drives = 0;
Partition partitions[256];

int total_partitions = 0;

static cache_entry_t* free_list = NULL;

static cache_entry_t* hash_table[HASH_TABLE_SIZE];
static cache_entry_t* lru_head = NULL;
static cache_entry_t* lru_tail = NULL;

static spinlock_t cache_lock;

static uint64_t last_sample_tick = 0;

extern uint32_t* fb_back_buffer;

int raw_disk_read(int disk_id, uint64_t lba, uint32_t count, uint64_t target_addr) {

    if(disk_id < 0 || disk_id >= 32) return -1;

    if(drives[disk_id].type == 0) { // IDE
        if(drives[disk_id].atapi == 0) {
            return ata_dma_read_sector(lba, count, target_addr, get_ata_disk_id_on_bus(drives[disk_id].port));
        } else {
            read_atapi_sector((void*)target_addr, lba, count, drives[disk_id].port);
            return 0;
        }
    } else if(drives[disk_id].type == 1) { // SATA
        if(drives[disk_id].atapi == 0) {
            return ahci_read(drives[disk_id].port, lba, count, target_addr);
        } else {
            return !ahci_atapi_read(drives[disk_id].port, lba, count, (void*)target_addr);
        }
    } else if(drives[disk_id].type == 2) { // NVMe
        return !nvme_read_sectors(lba, count, (void*)target_addr, drives[disk_id].port);
    } else if(drives[disk_id].type == 3) { // USB

        uint64_t current_addr = target_addr;

        for (uint32_t i = 0; i < count; i++) {
            int res = xhci_disk_read_sector(drives[disk_id].port, lba + i, current_addr);
            if (res != 0) {
                return res;
            }
            current_addr += 512;
        }
        return 0;
    }

    return -1;

}

int raw_disk_write(int disk_id, uint64_t lba, uint32_t count, uint64_t source_addr) {

    if(disk_id < 0 || disk_id >= 32) return -1;

    if(drives[disk_id].type == 0) { // IDE
        if(drives[disk_id].atapi == 0) {
            return ata_dma_write_sector(lba, count, source_addr, get_ata_disk_id_on_bus(drives[disk_id].port));
        } else {
            return -1;
        }
    } else if(drives[disk_id].type == 1) { // SATA
        return ahci_write(drives[disk_id].port, lba, count, source_addr);
    } else if(drives[disk_id].type == 2) { // NVMe
        return !nvme_write_sectors(lba, count, (void*)source_addr, drives[disk_id].port);
    }

    return -1;

}

int get_disk_sector_size(int disk_id) {
    if(disk_id < 0 || disk_id >= 32) return -1;
    if(drives[disk_id].atapi == 1) return 2048;
    else return 512;
}

uint8_t is_disk_read_only(int disk_id) {
    if(disk_id < 0 || disk_id >= 32) return -1;
    return drives[disk_id].atapi;
}

void disk_cache_init() {
    for (size_t i = 0; i < MAX_CACHE_BLOCKS; i++) {
        cache_entry_t* entry = (cache_entry_t*)kmalloc(sizeof(cache_entry_t));
        entry->data = (uint8_t*)alloc_page(); 
        
        entry->is_valid = 0;
        entry->is_dirty = 0;
        entry->is_busy = 0;
        entry->pin_count = 0;

        entry->next = free_list;
        free_list = entry;
    }
}

static cache_entry_t* alloc_new_entry(void) {
    if (!free_list) {
        return NULL;
    }

    cache_entry_t* entry = free_list;
    free_list = free_list->next;

    entry->prev = NULL;
    entry->next = NULL;
    entry->hash_next = NULL;
    return entry;
}

static inline uint32_t get_hash(int disk_id, uint64_t aligned_lba) {
    uint64_t key = ((uint64_t)(uint32_t)disk_id * 2654435761ULL) ^ (aligned_lba >> 1);
    key ^= (key >> 16);
    return (uint32_t)(key & (HASH_TABLE_SIZE - 1));
}

static void hash_insert(cache_entry_t* entry) {
    uint32_t hash = get_hash(entry->disk_id, entry->aligned_lba);
    
    entry->hash_next = hash_table[hash];
    hash_table[hash] = entry;
}

static void hash_remove(cache_entry_t* entry) {
    uint32_t hash = get_hash(entry->disk_id, entry->aligned_lba);
    cache_entry_t* curr = hash_table[hash];
    cache_entry_t* prev = NULL;

    while (curr) {
        if (curr == entry) {
            if (prev) {
                prev->hash_next = curr->hash_next;
            } else {
                hash_table[hash] = curr->hash_next;
            }
            entry->hash_next = NULL;
            return;
        }
        prev = curr;
        curr = curr->hash_next;
    }
}

static cache_entry_t* find_eviction_candidate(void) {
    cache_entry_t* curr = lru_tail;
    while (curr) {
        if (!curr->is_busy && curr->pin_count == 0) {
            return curr;
        }
        curr = curr->prev;
    }
    return NULL;
}

static void lru_touch(cache_entry_t* entry) {
    if (entry == lru_head) return;

    if (entry->prev) entry->prev->next = entry->next;
    if (entry->next) entry->next->prev = entry->prev;
    if (entry == lru_tail) lru_tail = entry->prev;

    entry->prev = NULL;
    entry->next = lru_head;
    if (lru_head) lru_head->prev = entry;
    lru_head = entry;
    if (!lru_tail) lru_tail = entry;
}

static void lru_remove(cache_entry_t* entry) {
    if (entry->prev) entry->prev->next = entry->next;
    if (entry->next) entry->next->prev = entry->prev;
    if (entry == lru_head) lru_head = entry->next;
    if (entry == lru_tail) lru_tail = entry->prev;

    entry->prev = NULL;
    entry->next = NULL;
}

static cache_entry_t* cache_get_block(int disk_id, uint64_t aligned_lba, uint32_t sector_size, uint8_t skip_read) {
    uint32_t sectors_per_block = CACHE_BLOCK_SIZE / sector_size;

retry:
    spin_lock(&cache_lock);

    uint32_t hash = get_hash(disk_id, aligned_lba);
    cache_entry_t* curr = hash_table[hash];
    while (curr) {
        if (curr->disk_id == disk_id && curr->aligned_lba == aligned_lba) {
            if (curr->is_busy) {
                spin_unlock(&cache_lock);
                asm volatile("pause");
                goto retry;
            }
            if (curr->is_valid) {
                curr->pin_count++;
                lru_touch(curr);
                spin_unlock(&cache_lock);
                return curr;
            }
        }
        curr = curr->hash_next;
    }

    cache_entry_t* entry = alloc_new_entry();
    if (!entry) {
        entry = find_eviction_candidate();
        if (!entry) {
            spin_unlock(&cache_lock);
            asm volatile("pause");
            goto retry;
        }

        if (entry->is_valid && entry->is_dirty) {
            entry->is_busy = 1;
            int old_disk = entry->disk_id;
            uint64_t old_lba = entry->aligned_lba;
            uint32_t old_sectors = CACHE_BLOCK_SIZE / entry->sector_size;

            spin_unlock(&cache_lock);
            int write_res = raw_disk_write(old_disk, old_lba, old_sectors, (uint64_t)entry->data);
            spin_lock(&cache_lock);

            entry->is_busy = 0;
            if (write_res != 0) {
                spin_unlock(&cache_lock);
                return NULL;
            }
            entry->is_dirty = 0;
        }

        hash_remove(entry);
    }

    entry->disk_id = disk_id;
    entry->aligned_lba = aligned_lba;
    entry->sector_size = sector_size;
    entry->is_valid = 0;
    entry->is_dirty = 0;
    entry->pin_count = 1;

    if (skip_read) {
        entry->is_busy = 0;
        entry->is_valid = 1;
        hash_insert(entry);
        lru_touch(entry);
        spin_unlock(&cache_lock);
        return entry;
    }

    entry->is_busy = 1;
    hash_insert(entry);
    lru_touch(entry);
    spin_unlock(&cache_lock);

    int read_res = raw_disk_read(disk_id, aligned_lba, sectors_per_block, (uint64_t)entry->data);

    spin_lock(&cache_lock);
    entry->is_busy = 0;

    if (read_res != 0) {
        hash_remove(entry);
        entry->pin_count = 0;
        entry->is_valid = 0;
        spin_unlock(&cache_lock);
        return NULL;
    }

    entry->is_valid = 1;
    spin_unlock(&cache_lock);

    return entry;
}

static void cache_unpin_block(cache_entry_t* entry, uint8_t mark_dirty) {
    spin_lock(&cache_lock);
    if (mark_dirty) {
        entry->is_dirty = 1;
    }
    if (entry->pin_count > 0) {
        entry->pin_count--;
    }
    spin_unlock(&cache_lock);
}

int sys_disk_read(int disk_id, uint64_t lba, uint32_t count, uint64_t target_addr) {
    uint32_t sector_size = get_disk_sector_size(disk_id);
    if (sector_size == 0 || CACHE_BLOCK_SIZE % sector_size != 0) {
        return raw_disk_read(disk_id, lba, count, target_addr);
    }

    uint32_t sectors_per_block = CACHE_BLOCK_SIZE / sector_size;
    uint8_t* dst = (uint8_t*)target_addr;
    uint32_t sectors_left = count;
    uint64_t current_lba = lba;

    while (sectors_left > 0) {
        uint64_t aligned_lba = current_lba & ~(uint64_t)(sectors_per_block - 1);
        uint32_t offset_sectors = (uint32_t)(current_lba - aligned_lba);
        uint32_t copy_sectors = sectors_per_block - offset_sectors;

        if (copy_sectors > sectors_left) {
            copy_sectors = sectors_left;
        }

        cache_entry_t* block = cache_get_block(disk_id, aligned_lba, sector_size, 0);
        if (!block) return -1;

        memcpy(dst, block->data + (offset_sectors * sector_size), copy_sectors * sector_size);

        cache_unpin_block(block, 0);

        dst += copy_sectors * sector_size;
        current_lba += copy_sectors;
        sectors_left -= copy_sectors;
    }

    return 0;
}

int sys_disk_write(int disk_id, uint64_t lba, uint32_t count, uint64_t source_addr) {
    if (is_disk_read_only(disk_id)) {
        return -1; 
    }

    uint32_t sector_size = get_disk_sector_size(disk_id);
    if (sector_size == 0 || CACHE_BLOCK_SIZE % sector_size != 0) {
        return raw_disk_write(disk_id, lba, count, source_addr);
    }

    uint32_t sectors_per_block = CACHE_BLOCK_SIZE / sector_size;
    const uint8_t* src = (const uint8_t*)source_addr;
    uint32_t sectors_left = count;
    uint64_t current_lba = lba;

    while (sectors_left > 0) {
        uint64_t aligned_lba = current_lba & ~(uint64_t)(sectors_per_block - 1);
        uint32_t offset_sectors = (uint32_t)(current_lba - aligned_lba);
        uint32_t copy_sectors = sectors_per_block - offset_sectors;

        if (copy_sectors > sectors_left) {
            copy_sectors = sectors_left;
        }

        uint8_t full_block_overwrite = (offset_sectors == 0 && copy_sectors == sectors_per_block);

        cache_entry_t* block = cache_get_block(disk_id, aligned_lba, sector_size, full_block_overwrite);
        if (!block) return -1;

        memcpy(block->data + (offset_sectors * sector_size), src, copy_sectors * sector_size);

        cache_unpin_block(block, 1);

        src += copy_sectors * sector_size;
        current_lba += copy_sectors;
        sectors_left -= copy_sectors;
    }

    return 0;
}

void registerDisk(uint64_t type, uint8_t port, uint8_t port2, uint64_t sector_count, uint8_t atapi) {
    drives[total_drives].type = type;
    drives[total_drives].port = port;
    drives[total_drives].port2 = port2;
    drives[total_drives].sector_count = sector_count;
    drives[total_drives].atapi = atapi;

    total_drives++;
}

Drive* get_disk(int drive) {
    if(drive >= 64) return 0;

    return &drives[drive];
}

int get_drives_count() {
    return total_drives;
}

void registerATADevices() {

    const int drive_ports[] = {0xA0, 0xB0};
    const int num_drives = sizeof(drive_ports) / sizeof(drive_ports[0]);

    for (int i = 0; i < num_drives; i++) {
        DriveInfo info = ata_detect_drive(drive_ports[i]);
        if (info.type == 1) {
            registerDisk(0, drive_ports[i], 0, info.sector_count, 0);
            ata_set_udma3(drive_ports[i]);
        } else if(info.type == 2) {
            registerDisk(0, drive_ports[i], 0, info.sector_count, 1);
        }
    }

}

void registerSATADevices() {

    for(int i = 0; i < 32; i++) {
        int sata_port = get_ahch_port(i);
        if(sata_port == 1) {
            registerDisk(1, i, 0, ahci_get_sectors(i), 0);
        }
    }

}

void registerSATAPIDevices() {

    for(int i = 0; i < 32; i++) {
        int sata_port = get_ahch_port(i);
        if(sata_port == 2) {
            registerDisk(1, i, 0, get_satapi_sectors(i), 1);
        }
    }

}

uint8_t gpt_guid_to_mbr_type(uint64_t low, uint64_t high) {
    if (low == 0x11D2F81FC12A7328ULL && high == 0x3BC93EC9A0004BBAULL) {
        return 0xEF;
    }
    if (low == 0x4433B9E5EBD0A0A2ULL && high == 0xC79926B7B668C087ULL) {
        return 0x07;
    }
    if (low == 0x477284830FC63DAFULL && high == 0xE47D47D8693D798EULL) {
        return 0x83;
    }
    return 0x07;
}

void add_logical_partition(int disk_id, int64_t starting_lba, int64_t size_in_sectors, int64_t fs_type, int8_t bootable) {
    partitions[total_partitions].drive_index = disk_id;
    partitions[total_partitions].fs_type = fs_type;
    partitions[total_partitions].is_active = bootable;
    partitions[total_partitions].sector_count = size_in_sectors;
    partitions[total_partitions].start_lba = starting_lba;

    total_partitions++;
}

uint32_t gpt_crc32(const void* data, uint64_t length) {
    const uint8_t* bytes = (const uint8_t*)data;
    uint32_t crc = 0xFFFFFFFFU;

    for (uint64_t i = 0; i < length; i++) {
        crc ^= (uint32_t)(*(bytes + i));
        for (int bit = 0; bit < 8; bit++) {
            if (crc & 1) {
                crc = (crc >> 1) ^ 0xEDB88320U;
            } else {
                crc >>= 1;
            }
        }
    }
    return ~crc;
}

void fill_gpt_entry(
    uint8_t* entry_buf,
    uint64_t type_low,
    uint64_t type_high,
    uint64_t uniq_low,
    uint64_t uniq_high,
    uint64_t start_lba,
    uint64_t end_lba,
    const char* ascii_name
) {
    memset(entry_buf, 0, 128);
    *(uint64_t*)(entry_buf + 0)  = type_low;
    *(uint64_t*)(entry_buf + 8)  = type_high;
    *(uint64_t*)(entry_buf + 16) = uniq_low;
    *(uint64_t*)(entry_buf + 24) = uniq_high;
    *(uint64_t*)(entry_buf + 32) = start_lba;
    *(uint64_t*)(entry_buf + 40) = end_lba;
    *(uint64_t*)(entry_buf + 48) = 0;

    uint16_t* name_utf16 = (uint16_t*)(entry_buf + 56);
    for (int i = 0; i < 35 && *(ascii_name + i) != 0; i++) {
        *(name_utf16 + i) = (uint16_t)(*(ascii_name + i));
    }
}

int format_disk_gpt(
    int drive_idx,
    uint64_t total_sectors,
    uint32_t esp_size_mb,
    uint64_t* out_esp_start_lba,
    uint64_t* out_esp_sectors,
    uint64_t* out_os_start_lba,
    uint64_t* out_os_sectors
) {
    if (total_sectors < 262144) {
        return -1;
    }
    if (esp_size_mb < 64) {
        esp_size_mb = 64;
    }

    uint8_t* work_buf = (uint8_t*)kmalloc(34 * 512);
    if (!work_buf) {
        return -2;
    }
    memset(work_buf, 0, 34 * 512);

    uint8_t* mbr = work_buf;
    MbrPartitionEntry* pmbr_entry = (MbrPartitionEntry*)(mbr + 0x1BE);
    pmbr_entry->boot_indicator = 0x00;
    pmbr_entry->starting_chs[0] = 0x00;
    pmbr_entry->starting_chs[1] = 0x02;
    pmbr_entry->starting_chs[2] = 0x00;
    pmbr_entry->os_type = 0xEE;
    pmbr_entry->ending_chs[0] = 0xFF;
    pmbr_entry->ending_chs[1] = 0xFF;
    pmbr_entry->ending_chs[2] = 0xFF;
    pmbr_entry->starting_lba = 1;
    pmbr_entry->size_in_sectors = (total_sectors - 1 > 0xFFFFFFFFULL)
                                  ? 0xFFFFFFFFU
                                  : (uint32_t)(total_sectors - 1);
    *(mbr + 510) = 0x55;
    *(mbr + 511) = 0xAA;

    uint64_t first_usable = 34;
    uint64_t last_usable  = total_sectors - 34;

    uint64_t esp_start = 2048;
    uint64_t esp_sects = (uint64_t)esp_size_mb * 2048ULL;
    uint64_t esp_end   = esp_start + esp_sects - 1;

    uint64_t os_start = (esp_end + 2048ULL) & ~2047ULL;
    uint64_t os_end   = last_usable & ~2047ULL;
    if (os_end > last_usable) {
        os_end -= 2048ULL;
    }
    uint64_t os_sects = os_end - os_start + 1;

    uint8_t* entries_base = work_buf + 1024;

    fill_gpt_entry(
        entries_base + 0,
        0x11D2F81FC12A7328ULL, 0x3BC93EC9A0004BBAULL,
        0x4F52414E47450001ULL, 0x1122334455667788ULL,
        esp_start, esp_end,
        "EFI System Partition"
    );

    fill_gpt_entry(
        entries_base + 128,
        0x4433B9E5EBD0A0A2ULL, 0xC79926B7B668C087ULL,
        0x4F52414E47450002ULL, 0x8877665544332211ULL,
        os_start, os_end,
        "OrangeOS"
    );

    uint32_t entries_crc = gpt_crc32(entries_base, 128 * 128);

    GptHeader* primary_hdr = (GptHeader*)(work_buf + 512);
    primary_hdr->signature                   = 0x5452415020494645ULL;
    primary_hdr->revision                    = 0x00010000U;
    primary_hdr->header_size                 = 92;
    primary_hdr->header_crc32                = 0;
    primary_hdr->reserved                    = 0;
    primary_hdr->my_lba                      = 1;
    primary_hdr->alternate_lba               = total_sectors - 1;
    primary_hdr->first_usable_lba            = first_usable;
    primary_hdr->last_usable_lba             = last_usable;
    primary_hdr->disk_guid_low               = 0x4F52414E47454F53ULL;
    primary_hdr->disk_guid_high              = 0x9988776655443322ULL;
    primary_hdr->partition_entry_lba         = 2;
    primary_hdr->num_partition_entries       = 128;
    primary_hdr->size_of_partition_entry     = 128;
    primary_hdr->partition_entry_array_crc32 = entries_crc;

    primary_hdr->header_crc32 = gpt_crc32(primary_hdr, 92);

    for (uint64_t s = 0; s < 34; s++) {
        sys_disk_write(drive_idx, s, 1, (uint64_t)(work_buf + s * 512));
    }

    uint64_t backup_entries_lba = total_sectors - 33;
    for (uint64_t s = 0; s < 32; s++) {
        sys_disk_write(drive_idx, backup_entries_lba + s, 1, (uint64_t)(entries_base + s * 512));
    }

    GptHeader* backup_hdr = (GptHeader*)(work_buf + 512);
    backup_hdr->header_crc32        = 0;
    backup_hdr->my_lba              = total_sectors - 1;
    backup_hdr->alternate_lba       = 1;
    backup_hdr->partition_entry_lba = backup_entries_lba;
    backup_hdr->header_crc32        = gpt_crc32(backup_hdr, 92);

    sys_disk_write(drive_idx, total_sectors - 1, 1, (uint64_t)backup_hdr);

    kfree(work_buf);

    if (out_esp_start_lba) *out_esp_start_lba = esp_start;
    if (out_esp_sectors)   *out_esp_sectors   = esp_sects;
    if (out_os_start_lba)  *out_os_start_lba  = os_start;
    if (out_os_sectors)    *out_os_sectors    = os_sects;

    return 0;
}

void parse_gpt_partitions(int drive_idx) {
    uint8_t gpt_buf[512];
    sys_disk_read(drive_idx, 1, 1, (uint64_t)gpt_buf);

    GptHeader* hdr = (GptHeader*)gpt_buf;
    if (hdr->signature != 0x5452415020494645ULL) {
        return;
    }

    uint32_t entry_size = hdr->size_of_partition_entry;
    uint32_t num_entries = hdr->num_partition_entries;
    uint64_t current_lba = hdr->partition_entry_lba;

    if (entry_size == 0 || entry_size > 512) {
        return;
    }

    uint32_t entries_per_sector = 512 / entry_size;
    uint32_t total_sectors = (num_entries + entries_per_sector - 1) / entries_per_sector;

    for (uint32_t s = 0; s < total_sectors; s++) {
        sys_disk_read(drive_idx, current_lba + s, 1, (uint64_t)gpt_buf);

        for (uint32_t e = 0; e < entries_per_sector; e++) {
            uint32_t global_idx = s * entries_per_sector + e;
            if (global_idx >= num_entries) {
                break;
            }

            GptPartitionEntry* entry = (GptPartitionEntry*)(gpt_buf + e * entry_size);

            if (entry->type_guid_low == 0 && entry->type_guid_high == 0) {
                continue;
            }

            if (entry->ending_lba >= entry->starting_lba) {
                uint64_t sector_count = entry->ending_lba - entry->starting_lba + 1;
                uint8_t pseudo_os_type = gpt_guid_to_mbr_type(entry->type_guid_low, entry->type_guid_high);
                uint8_t is_bootable = (pseudo_os_type == 0xEF) ? 1 : 0;

                add_logical_partition(drive_idx, entry->starting_lba, sector_count, pseudo_os_type, is_bootable);
            }
        }
    }
}

void partition_scan_all_drives() {
    uint8_t sector_buf[512];
    
    for (int d = 0; d < total_drives; d++) {

        if (drives[d].atapi == 1) {
            add_logical_partition(d, 0, drives[d].sector_count, 0x96, 1);
            continue;
        }

        sys_disk_read(d, 0, 1, (uint64_t)sector_buf);
        
        if (sector_buf[510] == 0x55 && sector_buf[511] == 0xAA) {
            MbrPartitionEntry* table = (MbrPartitionEntry*)&sector_buf[0x1BE];

            int is_gpt = 0;
            for (int i = 0; i < 4; i++) {
                if (table[i].os_type == 0xEE && table[i].size_in_sectors > 0) {
                    is_gpt = 1;
                    break;
                }
            }

            if (is_gpt) {
                parse_gpt_partitions(d);
                continue;
            }
            
            for (int i = 0; i < 4; i++) {
                if (table[i].size_in_sectors > 0) {
                    add_logical_partition(
                        d,
                        table[i].starting_lba,
                        table[i].size_in_sectors,
                        table[i].os_type,
                        (table[i].boot_indicator == 0x80) ? 1 : 0
                    );
                }
            }
        }
    }

}

Partition* get_partition(int partition) {
    if(partition >= 256) return 0;
    return &partitions[partition];
}

int get_partition_count() {
    return total_partitions;
}

int disk_sync(int disk_id) {
    int final_result = 0;

    for (size_t i = 0; i < HASH_TABLE_SIZE; i++) {
    rescan_bucket:
        spin_lock(&cache_lock);

        cache_entry_t* curr = hash_table[i];
        while (curr) {
            if (curr->is_valid && curr->is_dirty && (disk_id == -1 || curr->disk_id == disk_id)) {
                
                if (curr->is_busy || curr->pin_count > 0) {
                    spin_unlock(&cache_lock);
                    asm volatile("pause");
                    goto rescan_bucket;
                }

                curr->is_busy = 1;
                curr->pin_count++;

                int target_disk = curr->disk_id;
                uint64_t target_lba = curr->aligned_lba;
                uint32_t sectors_count = CACHE_BLOCK_SIZE / curr->sector_size;
                uint64_t data_addr = (uint64_t)curr->data;

                spin_unlock(&cache_lock);

                int res = raw_disk_write(target_disk, target_lba, sectors_count, data_addr);

                spin_lock(&cache_lock);

                curr->is_busy = 0;
                if (curr->pin_count > 0) {
                    curr->pin_count--;
                }

                if (res == 0) {
                    curr->is_dirty = 0;
                } else {
                    final_result = -1;
                    curr->is_dirty = 0; 
                }

                spin_unlock(&cache_lock);

                asm volatile("pause");
                goto rescan_bucket;
            }

            curr = curr->hash_next;
        }

        spin_unlock(&cache_lock);
    }

    return final_result;
}

void disk_invalidate(int disk_id) {
retry:
    spin_lock(&cache_lock);

    for (size_t i = 0; i < HASH_TABLE_SIZE; i++) {
        cache_entry_t* curr = hash_table[i];
        while (curr) {
            cache_entry_t* next = curr->hash_next;

            if (curr->disk_id == disk_id) {
                if (curr->is_busy || curr->pin_count > 0) {
                    spin_unlock(&cache_lock);
                    asm volatile("pause");
                    goto retry;
                }

                hash_remove(curr);
                lru_remove(curr);

                curr->is_valid = 0;
                curr->is_dirty = 0;
                curr->next = free_list;
                free_list = curr;
            }

            curr = next;
        }
    }

    spin_unlock(&cache_lock);
}

void kernel_cache_sync_thread() {
    while (1) {
        if (cmos_ticks - last_sample_tick >= 3000) {
            last_sample_tick = cmos_ticks;
            disk_sync(-1);
        }
        asm volatile("hlt");
    }
}