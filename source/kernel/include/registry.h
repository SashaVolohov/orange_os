#ifndef REGISTRY_H
#define REGISTRY_H

#include <stdint.h>
#include <stddef.h>

#define REG_SUCCESS             0
#define REG_ERR_NOT_FOUND      -1
#define REG_ERR_NO_MEMORY      -2
#define REG_ERR_INVALID_PARAM  -3
#define REG_ERR_BUFFER_SMALL   -4

#define HKEY_LOCAL_MACHINE     ((reg_key_t*)0x1)
#define HKEY_CURRENT_USER      ((reg_key_t*)0x2)
#define HKEY_CLASSES_ROOT      ((reg_key_t*)0x3)

typedef enum {
    REG_NONE   = 0,
    REG_SZ     = 1,
    REG_BINARY = 3,
    REG_DWORD  = 4,
    REG_QWORD  = 11
} reg_type_t;

typedef struct reg_value {
    char* name;
    reg_type_t type;
    uint32_t data_size;
    void* data;
    struct reg_value* next;
} reg_value_t;

typedef struct reg_key {
    char* name;
    struct reg_key* parent;
    struct reg_key* children;
    struct reg_key* next;
    reg_value_t* values;
    uint8_t dirty;
} reg_key_t;

void reg_init();

int reg_open_key(reg_key_t* root, const char* path, reg_key_t** out_key);
int reg_create_key(reg_key_t* root, const char* path, reg_key_t** out_key);
int reg_set_value(reg_key_t* key, const char* name, reg_type_t type, const void* data, uint32_t size);
int reg_query_value(reg_key_t* key, const char* name, reg_type_t* out_type, void* out_buf, uint32_t* in_out_size);
int reg_delete_value(reg_key_t* key, const char* name);

#define REG_HIVE_MAGIC   0x4745524F
#define REG_HIVE_VERSION 1

#define REG_REC_ENTER_KEY 0x01
#define REG_REC_VALUE     0x02
#define REG_REC_LEAVE_KEY 0x03

#define REG_ERR_IO              -5
#define REG_ERR_CORRUPT         -6
#define REG_ERR_ACCESS_DENIED   -8

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t version;
    uint32_t data_size;
    uint32_t crc32;
} reg_hive_header_t;

int reg_save_hive(reg_key_t* hive_root, const char* vfs_path);
int reg_load_hive(reg_key_t* hive_root, const char* vfs_path);

#define REG_ERR_NO_MORE_ITEMS  -7

int reg_enum_key(
    reg_key_t* key,
    uint32_t index,
    char* out_name,
    uint32_t* in_out_name_len
);

int reg_enum_value(
    reg_key_t* key,
    uint32_t index,
    char* out_name,
    uint32_t* in_out_name_len,
    reg_type_t* out_type,
    void* out_data,
    uint32_t* in_out_data_size
);

int reg_query_info_key(
    reg_key_t* key,
    uint32_t* out_subkey_count,
    uint32_t* out_value_count
);

int reg_delete_key(reg_key_t* root, const char* path);

void reg_system_init(const char* config_dir);

int reg_system_save_all();

int reg_get_string(reg_key_t* root, const char* path, const char* name, char* out_buf, uint32_t buf_size, const char* default_val);
uint32_t reg_get_dword(reg_key_t* root, const char* path, const char* name, uint32_t default_val);

#endif