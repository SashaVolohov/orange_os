/*-----------------------------------------------------------------------*/
/* Low level disk I/O module SKELETON for FatFs     (C)ChaN, 2025        */
/*-----------------------------------------------------------------------*/
/* If a working storage control module is available, it should be        */
/* attached to the FatFs via a glue function rather than modifying it.   */
/* This is an example of glue functions to attach various exsisting      */
/* storage control modules to the FatFs module with a defined API.       */
/*-----------------------------------------------------------------------*/

#include "ff.h"			/* Basic definitions of FatFs */
#include "diskio.h"		/* Declarations FatFs MAI */

/* Example: Declarations of the platform and disk functions in the project */
#include "core.h"
#include "disk.h"

/* Example: Mapping of physical drive number for each drive */
#define DEV_FLASH	0	/* Map FTL to physical drive 0 */
#define DEV_MMC		1	/* Map MMC/SD card to physical drive 1 */
#define DEV_USB		2	/* Map USB MSD to physical drive 2 */


/*-----------------------------------------------------------------------*/
/* Get Drive Status                                                      */
/*-----------------------------------------------------------------------*/

DSTATUS disk_status(BYTE pdrv) {
    Partition* part = get_partition(pdrv);
    if (!part) return STA_NOINIT;
    
    DSTATUS stat = 0;
    if (is_disk_read_only(part->drive_index)) {
        stat |= STA_PROTECT;
    }
    return stat;
}

/*-----------------------------------------------------------------------*/
/* Inidialize a Drive                                                    */
/*-----------------------------------------------------------------------*/

DSTATUS disk_initialize(BYTE pdrv) {
    return disk_status(pdrv);
}

static uint8_t aligned_sector_buf[512] __attribute__((aligned(512)));

/*-----------------------------------------------------------------------*/
/* Read Sector(s)                                                        */
/*-----------------------------------------------------------------------*/

DRESULT disk_read(BYTE pdrv, BYTE* buff, LBA_t sector, UINT count) {
    Partition* part = get_partition(pdrv);
    if (!part || (sector + count) > part->sector_count) return RES_PARERR;

    uint8_t* dst = buff;
    LBA_t cur_lba = part->start_lba + sector;
    UINT remaining = count;

    while (remaining > 0) {
        uintptr_t offset_in_page = (uintptr_t)dst & 0xFFF;
        size_t bytes_to_page_end = 4096 - offset_in_page;
        UINT sectors_to_page_end = (UINT)(bytes_to_page_end / 512);

        if ((offset_in_page % 512) != 0 || sectors_to_page_end == 0) {
            if (sys_disk_read(part->drive_index, cur_lba, 1, (uint64_t)aligned_sector_buf) != 0) {
                return RES_ERROR;
            }
            for (size_t i = 0; i < 512; i++) dst[i] = aligned_sector_buf[i];

            dst += 512;
            cur_lba += 1;
            remaining -= 1;
        } else {
            UINT step = (remaining < sectors_to_page_end) ? remaining : sectors_to_page_end;

            if (sys_disk_read(part->drive_index, cur_lba, step, (uint64_t)dst) != 0) {
                return RES_ERROR;
            }

            dst += (size_t)step * 512;
            cur_lba += step;
            remaining -= step;
        }
    }

    return RES_OK;
}

/*-----------------------------------------------------------------------*/
/* Write Sector(s)                                                       */
/*-----------------------------------------------------------------------*/

#if FF_FS_READONLY == 0

DRESULT disk_write(BYTE pdrv, const BYTE* buff, LBA_t sector, UINT count) {
    Partition* part = get_partition(pdrv);
    if (!part || (sector + count) > part->sector_count) return RES_PARERR;
    if (is_disk_read_only(part->drive_index)) return RES_WRPRT;

    if (sys_disk_write(part->drive_index, part->start_lba + sector, count, (uint64_t)buff) != 0) {
        return RES_ERROR;
    }
    return RES_OK;
}

#endif


/*-----------------------------------------------------------------------*/
/* Miscellaneous Functions                                               */
/*-----------------------------------------------------------------------*/

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void* buff) {
    Partition* part = get_partition(pdrv);
    if (!part) return RES_PARERR;

    switch (cmd) {
        case CTRL_SYNC:
            if (disk_sync(part->drive_index) != 0) {
                return RES_ERROR;
            }
            return RES_OK;

        case GET_SECTOR_COUNT:
            *(LBA_t*)buff = (LBA_t)part->sector_count;
            return RES_OK;

        case GET_SECTOR_SIZE:
            *(WORD*)buff = (WORD)get_disk_sector_size(part->drive_index);
            return RES_OK;

        case GET_BLOCK_SIZE:
            *(DWORD*)buff = 1;
            return RES_OK;
			
        case CTRL_TRIM: {
            LBA_t* lba_range = (LBA_t*)buff;
            LBA_t start = part->start_lba + lba_range[0];
            LBA_t end   = part->start_lba + lba_range[1];
            // Если у NVMe/SATA есть поддержка TRIM, можно пробросить сюда.
            // Иначе просто игнорируем и возвращаем RES_OK.
            (void)start;
            (void)end;
            return RES_OK;
        }
    }

    return RES_PARERR;
}

DWORD get_fattime() {
    int year, month, day, hour, min, sec;
    read_rtc(&year, &month, &day, &hour, &min, &sec);

    UINT final_year = (year >= 1980) ? (year - 1980) : 0;

    return ((DWORD)final_year << 25)
         | ((DWORD)month << 21)
         | ((DWORD)day << 16)
         | ((DWORD)hour << 11)
         | ((DWORD)min << 5)
         | ((DWORD)(sec / 2));
}