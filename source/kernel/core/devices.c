#include "devices.h"
#include "pci.h"
#include "core.h"

static device_t* device_list_head = NULL;
static device_t* device_list_tail = NULL;
static spinlock_t device_list_lock = {0};

static driver_t* driver_list_head = NULL;
static spinlock_t driver_list_lock = {0};

static uint32_t next_device_id = 1;

static uint8_t str_equal(const char* a, const char* b) {
    if (a == b) return 1;
    if (!a || !b) return 0;
    while (*a && *b) {
        if (*a != *b) return 0;
        a++;
        b++;
    }
    return *a == *b;
}

static uint8_t match_rule(const device_t* dev, const device_match_t* rule) {
    if (dev->bus != rule->bus) return 0;

    if (rule->match_flags == 0) return 0;

    if (rule->match_flags & MATCH_VENDOR) {
        if (dev->vendor_id != rule->vendor_id) return 0;
    }
    if (rule->match_flags & MATCH_DEVICE) {
        if (dev->device_id != rule->device_id) return 0;
    }
    if (rule->match_flags & MATCH_CLASS) {
        if ((dev->class_code & rule->class_mask) != (rule->class_code & rule->class_mask)) {
            return 0;
        }
    }
    if (rule->match_flags & MATCH_HID) {
        if (!str_equal(dev->hid, rule->hid)) return 0;
    }

    return 1;
}

void add_to_device_list(device_t* dev) {
    if (!dev) return;

    dev->next = NULL;
    dev->prev = NULL;

    spin_lock(&device_list_lock);

    if (device_list_tail == NULL) {
        device_list_head = dev;
        device_list_tail = dev;
    } else {
        dev->prev = device_list_tail;
        device_list_tail->next = dev;
        device_list_tail = dev;
    }

    spin_unlock(&device_list_lock);
}

void remove_from_device_list(device_t* dev) {
    if (!dev) return;

    spin_lock(&device_list_lock);

    if (dev->prev) {
        dev->prev->next = dev->next;
    } else {
        device_list_head = dev->next;
    }

    if (dev->next) {
        dev->next->prev = dev->prev;
    } else {
        device_list_tail = dev->prev;
    }

    dev->next = NULL;
    dev->prev = NULL;

    spin_unlock(&device_list_lock);
}

int32_t allocate_device_id(void) {
    return (int32_t)__atomic_fetch_add(&next_device_id, 1, __ATOMIC_SEQ_CST);
}


driver_t* find_matching_driver(const device_t* dev, const device_match_t** out_rule) {
    if (!dev) return NULL;

    spin_lock(&driver_list_lock);

    for (driver_t* drv = driver_list_head; drv != NULL; drv = drv->next) {
        if (!drv->match_table) continue;

        for (const device_match_t* rule = drv->match_table; rule->match_flags != 0; rule++) {
            uint8_t is_specific = (rule->match_flags & (MATCH_VENDOR | MATCH_DEVICE)) == (MATCH_VENDOR | MATCH_DEVICE)
                            || (rule->match_flags & MATCH_HID);

            if (is_specific && match_rule(dev, rule)) {
                if (out_rule) *out_rule = rule;
                spin_unlock(&driver_list_lock);
                return drv;
            }
        }
    }

    for (driver_t* drv = driver_list_head; drv != NULL; drv = drv->next) {
        if (!drv->match_table) continue;

        for (const device_match_t* rule = drv->match_table; rule->match_flags != 0; rule++) {
            if (match_rule(dev, rule)) {
                if (out_rule) *out_rule = rule;
                spin_unlock(&driver_list_lock);
                return drv;
            }
        }
    }

    spin_unlock(&driver_list_lock);
    return NULL;
}

int32_t registerDevice(bus_type_t bus, uint32_t class_code, uint32_t vendor_id, uint32_t device_id, const char* hid, void* bus_data) {
    device_t* dev = kmalloc(sizeof(device_t));
    if (!dev) return -1;

    dev->id         = allocate_device_id();
    dev->bus        = bus;
    dev->class_code = class_code;
    dev->vendor_id  = vendor_id;
    dev->device_id  = device_id;
    dev->hid        = hid;
    dev->bus_data   = bus_data;
    dev->driver     = NULL;

    add_to_device_list(dev);

    const device_match_t* matched_rule = NULL;
    driver_t* drv = find_matching_driver(dev, &matched_rule);

    if (drv && drv->probe) {
        if (drv->probe(dev, matched_rule) == 0) {
            dev->driver = drv;
        }
    }

    return dev->id;
}

void unregisterDevice(device_t* dev) {
    if (!dev) return;

    if (dev->driver) {
        if (dev->driver->remove) {
            dev->driver->remove(dev);
        }
        dev->driver = NULL;
    }

    remove_from_device_list(dev);

    kfree(dev);
}

void registerDriver(driver_t* drv) {
    if (!drv) return;

    drv->next = NULL;

    spin_lock(&driver_list_lock);
    drv->next = driver_list_head;
    driver_list_head = drv;
    spin_unlock(&driver_list_lock);

    spin_lock(&device_list_lock);
    device_t* curr = device_list_head;
    spin_unlock(&device_list_lock);

    while (curr != NULL) {
        spin_lock(&device_list_lock);
        device_t* next_dev = curr->next;
        uint8_t is_unbound = (curr->driver == NULL);
        spin_unlock(&device_list_lock);

        if (is_unbound && drv->match_table) {
            for (const device_match_t* rule = drv->match_table; rule->match_flags != 0; rule++) {
                if (match_rule(curr, rule)) {
                    if (drv->probe && drv->probe(curr, rule) == 0) {
                        curr->driver = drv;
                    }
                    break;
                }
            }
        }

        curr = next_dev;
    }
}

void registerPCIDevices() {

    for (uint64_t i = 0; i < total_devices; i++) {
        uint32_t full_class_code = ((uint32_t)pci_devices[i].class_code << 16) |
                                ((uint32_t)pci_devices[i].subclass_code << 8) |
                                ((uint32_t)pci_devices[i].prog_if);

        registerDevice(BUS_TYPE_PCI, full_class_code, pci_devices[i].vendor_id, pci_devices[i].device_id, NULL, &pci_devices[i]);
    }

}