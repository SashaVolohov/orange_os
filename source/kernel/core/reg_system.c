#include "registry.h"
#include "vfs.h"
#include "core.h"

#include <stdint.h>
#include <stddef.h>


static char g_config_dir[128] = "/CONFIG";
static int g_is_persistent = 0;

static void rs_strcpy(char* dst, const char* src, size_t max_len) {
    size_t i = 0;
    if (max_len == 0) return;
    while (src[i] && i < max_len - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void rs_strcat(char* dst, const char* src, size_t max_len) {
    size_t dlen = 0;
    while (dst[dlen]) dlen++;
    size_t i = 0;
    if (dlen >= max_len - 1) return;
    while (src[i] && (dlen + i) < max_len - 1) {
        dst[dlen + i] = src[i];
        i++;
    }
    dst[dlen + i] = '\0';
}

static size_t rs_strlen(const char* s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

static void build_hive_path(const char* filename, char* out, size_t max_len) {
    rs_strcpy(out, g_config_dir, max_len);
    size_t len = rs_strlen(out);
    if (len > 0 && out[len - 1] != '/') {
        rs_strcat(out, "/", max_len);
    }
    rs_strcat(out, filename, max_len);
}

static void populate_default_registry() {
    reg_key_t* key = NULL;

    if (reg_create_key(HKEY_CURRENT_USER, "Control Panel\\Desktop", &key) == REG_SUCCESS) {
        const char* wp = "/BACK_S.BMP";
        uint32_t enable_alpha = 1;
        uint32_t taskbar_alpha = 200;

        reg_set_value(key, "Wallpaper", REG_SZ, wp, (uint32_t)rs_strlen(wp) + 1);
        reg_set_value(key, "EnableTransparency", REG_DWORD, &enable_alpha, sizeof(enable_alpha));
        reg_set_value(key, "TaskbarAlpha", REG_DWORD, &taskbar_alpha, sizeof(taskbar_alpha));
    }

    if (reg_create_key(HKEY_LOCAL_MACHINE, "SOFTWARE\\OrangeOS\\CurrentVersion", &key) == REG_SUCCESS) {
        const char* product = ORANGE_OS_VERSION;
        const char* theme = "Amber Glass";
        reg_set_value(key, "ProductName", REG_SZ, product, (uint32_t)rs_strlen(product) + 1);
        reg_set_value(key, "VisualStyle", REG_SZ, theme, (uint32_t)rs_strlen(theme) + 1);
    }

    if (reg_create_key(HKEY_LOCAL_MACHINE, "SOFTWARE\\OrangeOS\\Run", &key) == REG_SUCCESS) {
        // Автозагрузка типа
    }
}

void reg_system_init(const char* config_dir) {
    reg_init();

    if (config_dir && config_dir[0] != '\0') {
        rs_strcpy(g_config_dir, config_dir, sizeof(g_config_dir));
    }

    reg_key_t* hklm_sw = NULL;
    reg_key_t* hklm_sys = NULL;
    reg_key_t* hkcu_cp = NULL;

    reg_create_key(HKEY_LOCAL_MACHINE, "SOFTWARE", &hklm_sw);
    reg_create_key(HKEY_LOCAL_MACHINE, "SYSTEM", &hklm_sys);
    reg_create_key(HKEY_CURRENT_USER, "Control Panel", &hkcu_cp);

    char path_sw[160];
    char path_sys[160];
    char path_usr[160];

    build_hive_path("SOFTWARE", path_sw, sizeof(path_sw));
    build_hive_path("SYSTEM", path_sys, sizeof(path_sys));
    build_hive_path("ORUSER", path_usr, sizeof(path_usr));

    int res_sw  = reg_load_hive(hklm_sw, path_sw);
    int res_sys = reg_load_hive(hklm_sys, path_sys);
    int res_usr = reg_load_hive(hkcu_cp, path_usr);

    if (res_sw != REG_SUCCESS && res_usr != REG_SUCCESS) {
        populate_default_registry();

        vfs_mkdir(g_config_dir);
        if (reg_system_save_all() == REG_SUCCESS) {
            g_is_persistent = 1;
        }
    } else {
        g_is_persistent = 1;
        (void)res_sys;
    }
}

int reg_system_save_all() {
    reg_key_t* hklm_sw = NULL;
    reg_key_t* hklm_sys = NULL;
    reg_key_t* hkcu_cp = NULL;

    char path_sw[160];
    char path_sys[160];
    char path_usr[160];

    build_hive_path("SOFTWARE", path_sw, sizeof(path_sw));
    build_hive_path("SYSTEM", path_sys, sizeof(path_sys));
    build_hive_path("ORUSER", path_usr, sizeof(path_usr));

    int saved = 0;

    if (reg_open_key(HKEY_LOCAL_MACHINE, "SOFTWARE", &hklm_sw) == REG_SUCCESS && hklm_sw->dirty) {
        vfs_unlink(path_sw);
        if (reg_save_hive(hklm_sw, path_sw) == REG_SUCCESS) saved++;
    }

    if (reg_open_key(HKEY_LOCAL_MACHINE, "SYSTEM", &hklm_sys) == REG_SUCCESS && hklm_sys->dirty) {
        vfs_unlink(path_sys);
        if (reg_save_hive(hklm_sys, path_sys) == REG_SUCCESS) saved++;
    }

    if (reg_open_key(HKEY_CURRENT_USER, "Control Panel", &hkcu_cp) == REG_SUCCESS && hkcu_cp->dirty) {
        vfs_unlink(path_usr);
        if (reg_save_hive(hkcu_cp, path_usr) == REG_SUCCESS) saved++;
    }

    return (saved > 0) ? REG_SUCCESS : REG_ERR_IO;
}

int reg_get_string(reg_key_t* root, const char* path, const char* name, char* out_buf, uint32_t buf_size, const char* default_val) {
    if (!out_buf || buf_size == 0) return REG_ERR_INVALID_PARAM;

    reg_key_t* hkey = NULL;
    if (reg_open_key(root, path, &hkey) == REG_SUCCESS) {
        reg_type_t type = REG_NONE;
        uint32_t sz = buf_size;
        if (reg_query_value(hkey, name, &type, out_buf, &sz) == REG_SUCCESS && type == REG_SZ) {
            out_buf[buf_size - 1] = '\0';
            return REG_SUCCESS;
        }
    }

    if (default_val) rs_strcpy(out_buf, default_val, buf_size);
    else out_buf[0] = '\0';
    return REG_ERR_NOT_FOUND;
}

uint32_t reg_get_dword(reg_key_t* root, const char* path, const char* name, uint32_t default_val) {
    reg_key_t* hkey = NULL;
    if (reg_open_key(root, path, &hkey) == REG_SUCCESS) {
        reg_type_t type = REG_NONE;
        uint32_t val = 0;
        uint32_t sz = sizeof(val);
        if (reg_query_value(hkey, name, &type, &val, &sz) == REG_SUCCESS && type == REG_DWORD && sz == 4) {
            return val;
        }
    }
    return default_val;
}