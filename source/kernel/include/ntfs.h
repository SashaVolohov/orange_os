#pragma once

#include <stdint.h>
#include <stddef.h>
#include "vfs.h"

#define NTFS_MFT_ROOT_DIR      5
#define NTFS_FILE_SIGNATURE    0x454C4946
#define NTFS_INDX_SIGNATURE    0x58444E49

#define NTFS_ATTR_STANDARD_INFO    0x10
#define NTFS_ATTR_ATTRIBUTE_LIST   0x20
#define NTFS_ATTR_FILE_NAME        0x30
#define NTFS_ATTR_OBJECT_ID        0x40
#define NTFS_ATTR_VOLUME_NAME      0x60
#define NTFS_ATTR_VOLUME_INFO      0x70
#define NTFS_ATTR_DATA             0x80
#define NTFS_ATTR_INDEX_ROOT       0x90
#define NTFS_ATTR_INDEX_ALLOCATION 0xA0
#define NTFS_ATTR_BITMAP           0xB0
#define NTFS_ATTR_END              0xFFFFFFFF

#define NTFS_MFT_FLAG_IN_USE       0x0001
#define NTFS_MFT_FLAG_DIRECTORY    0x0002

#define NTFS_NAMESPACE_POSIX       0
#define NTFS_NAMESPACE_WIN32       1
#define NTFS_NAMESPACE_DOS         2
#define NTFS_NAMESPACE_WIN32_DOS   3

#define NTFS_INDEX_ENTRY_SUBNODE   0x01
#define NTFS_INDEX_ENTRY_END       0x02

#pragma pack(push, 1)

typedef struct {
    uint8_t  jump[3];
    char     oem_id[8];
    uint16_t bytes_per_sector;
    uint8_t  sectors_per_cluster;
    uint16_t reserved_sectors;
    uint8_t  zeros1[3];
    uint16_t unused1;
    uint8_t  media_descriptor;
    uint16_t zeros2;
    uint16_t sectors_per_track;
    uint16_t number_of_heads;
    uint32_t hidden_sectors;
    uint32_t unused2;
    uint32_t unused3;
    uint64_t total_sectors;
    uint64_t mft_cluster;
    uint64_t mft_mirr_cluster;
    int8_t   clusters_per_mft_record;
    uint8_t  unused4[3];
    int8_t   clusters_per_index_block;
    uint8_t  unused5[3];
    uint64_t volume_serial;
    uint32_t checksum;
    uint8_t  bootstrap[426];
    uint16_t end_marker;
} ntfs_bpb_t;

typedef struct {
    uint32_t signature;
    uint16_t usa_offset;
    uint16_t usa_count;
    uint64_t lsn;
    uint16_t sequence_number;
    uint16_t hard_link_count;
    uint16_t first_attr_offset;
    uint16_t flags;
    uint32_t used_size;
    uint32_t allocated_size;
    uint64_t base_mft_record;
    uint16_t next_attr_id;
    uint16_t align;
    uint32_t mft_record_number;
} ntfs_mft_header_t;

typedef struct {
    uint32_t type;
    uint32_t length;
    uint8_t  is_non_resident;
    uint8_t  name_length;
    uint16_t name_offset;
    uint16_t flags;
    uint16_t attribute_id;
    union {
        struct {
            uint32_t value_length;
            uint16_t value_offset;
            uint8_t  resident_flags;
            uint8_t  reserved;
        } resident;
        struct {
            uint64_t start_vcn;
            uint64_t end_vcn;
            uint16_t data_runs_offset;
            uint16_t compression_unit;
            uint32_t padding;
            uint64_t allocated_size;
            uint64_t data_size;
            uint64_t initialized_size;
        } non_resident;
    };
} ntfs_attr_header_t;

typedef struct {
    uint64_t creation_time;
    uint64_t modification_time;
    uint64_t mft_change_time;
    uint64_t last_access_time;
    uint32_t file_attributes;
} ntfs_std_info_t;

typedef struct {
    uint64_t parent_mft_ref;
    uint64_t creation_time;
    uint64_t modification_time;
    uint64_t mft_change_time;
    uint64_t last_access_time;
    uint64_t allocated_size;
    uint64_t data_size;
    uint32_t file_attributes;
    uint32_t reparse_tag;
    uint8_t  name_length;
    uint8_t  name_namespace;
    uint16_t name[];
} ntfs_file_name_attr_t;

typedef struct {
    uint32_t entries_offset;
    uint32_t index_length;
    uint32_t allocated_size;
    uint8_t  flags;
    uint8_t  reserved[3];
} ntfs_index_header_t;

typedef struct {
    uint32_t attr_type;
    uint32_t collation_rule;
    uint32_t index_block_size;
    uint8_t  clusters_per_index_block;
    uint8_t  reserved[3];
    ntfs_index_header_t header;
} ntfs_index_root_t;

typedef struct {
    uint32_t signature;
    uint16_t usa_offset;
    uint16_t usa_count;
    uint64_t lsn;
    uint64_t vcn;
    ntfs_index_header_t header;
} ntfs_indx_block_t;

typedef struct {
    uint64_t mft_ref;
    uint16_t length;
    uint16_t key_length;
    uint16_t flags;
    uint16_t reserved;
} ntfs_index_entry_t;

#pragma pack(pop)

void ntfs_register();