#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

typedef enum {
    BUS_TYPE_UNKNOWN = 0,
    BUS_TYPE_PCI     = 1,
    BUS_TYPE_USB     = 2,
    BUS_TYPE_ISA     = 3,
    BUS_TYPE_ACPI    = 4,
    BUS_TYPE_PS2     = 5
} bus_type_t;

struct device;

typedef struct {
    bus_type_t bus;
    uint32_t   match_flags;

    uint32_t   vendor_id;
    uint32_t   device_id;

    uint32_t   class_code;
    uint32_t   class_mask;

    const char* hid;
} device_match_t;

typedef struct driver {
    const char* name;
    const device_match_t* match_table;

    int  (*probe)(struct device* dev, const device_match_t* match); 
    void (*remove)(struct device* dev);

    struct driver* next;
} driver_t;

typedef struct device {
    int32_t        id;
    bus_type_t     bus;
    uint32_t       class_code;
    uint32_t       vendor_id;
    uint32_t       device_id;
    const char*    hid;
    void*          bus_data;
    driver_t*      driver;

    struct device* next;
    struct device* prev;
} device_t;

#define MATCH_VENDOR      (1 << 0)
#define MATCH_DEVICE      (1 << 1)
#define MATCH_CLASS       (1 << 2)
#define MATCH_HID         (1 << 3)

int32_t registerDevice(bus_type_t bus, uint32_t class_code, uint32_t vendor_id, uint32_t device_id, const char* hid, void* bus_data);