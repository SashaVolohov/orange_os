#include <stdint.h>

#define NVME_MAX_CONTROLLERS 8

typedef struct {
    uint64_t cap;
    uint32_t vs;
    uint32_t intms;
    uint32_t intmc;
    uint32_t cc;
    uint32_t rsvd1;
    uint32_t csts;
    uint32_t nssr;
    uint32_t aqa;
    uint64_t asq;
    uint64_t acq;
    uint32_t cmbloc;
    uint32_t cmbsz;
} __attribute__((packed)) nvme_regs_t;

typedef struct {
    uint8_t  opc;
    uint8_t  flags;
    uint16_t cid;
    uint32_t nsid;
    uint64_t rsvd1;
    uint64_t mptr;
    uint64_t prp1;
    uint64_t prp2;
    
    uint32_t cdw10;
    uint32_t cdw11;
    uint32_t cdw12;
    uint32_t cdw13;
    uint32_t cdw14;
    uint32_t cdw15;
} __attribute__((packed)) nvme_cmd_t;

typedef struct {
    uint32_t cdw0;
    uint32_t rsvd;
    uint16_t sq_head;
    uint16_t sq_id;
    uint16_t cid;
    uint16_t status;
} __attribute__((packed)) nvme_cpl_t;

typedef struct {
    nvme_cmd_t* sq;
    nvme_cpl_t* cq;
    uint64_t    sq_phys;
    uint64_t    cq_phys;
    uint16_t    size;
    uint16_t    sq_tail;
    uint16_t    cq_head;
    uint8_t     phase;
    
    volatile uint32_t* sq_doorbell;
    volatile uint32_t* cq_doorbell;
} nvme_queue_t;

typedef struct {
    uintptr_t base_phys;
    volatile nvme_regs_t* regs;

    nvme_queue_t admin_queue;
    nvme_queue_t io_queue;

    uint16_t vendor_id;
    uint16_t device_id;

    uint32_t namespace_count;
    int initialized;
    uint64_t disk_size_mb;
    uint64_t total_sectors;
    char model[41];
    int supports_trim;
} nvme_controller_t;

typedef struct {
    uint32_t cattr;
    uint32_t nlb;
    uint64_t slba;
} __attribute__((packed)) nvme_dsm_range_t;

#define NVME_CC_EN (1U << 0)
#define NVME_CSTS_RDY (1U << 0)
#define NVME_CSTS_CFS (1U << 1)

extern int nvme_controller_count;

int init_nvme();
int nvme_controller_reset(int id);
void nvme_identify_disk(int id);
void nvme_identify_namespace(int id);
int nvme_create_io_queues(int id);
int nvme_read_sectors(uint64_t lba, uint16_t count, void* buffer, int id);
int nvme_write_sectors(uint64_t lba, uint16_t count, const void* buffer, int id);
int64_t nvme_get_sectors_count(int id);
int nvme_trim_sectors(uint64_t lba, uint32_t count, int id);