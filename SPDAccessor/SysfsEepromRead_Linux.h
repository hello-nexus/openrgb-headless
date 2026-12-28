/*---------------------------------------------------------*\
| SysfsEepromRead_Linux.h                                   |
|                                                           |
|   Reads a DIMM SPD EEPROM through its sysfs eeprom file   |
|   and leaves the DIMM on SPD page 0                       |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <cstddef>
#include <cstdint>
#include <sys/types.h>
#include <unistd.h>

typedef ssize_t (*SysfsPreadFn)(int fd, void *buf, size_t count, off_t offset);

/*---------------------------------------------------------*\
| The ee1004 and spd5118 drivers keep the page of the last  |
| read selected, so a full read leaves the DIMM on its last |
| page and the BIOS reads the wrong SPD page on the next    |
| boot. A lone unbuffered read of byte 0 re-selects page 0, |
| on every path, failed or short reads included.            |
\*---------------------------------------------------------*/
inline size_t ReadSysfsEepromThenSelectPage0(int fd, uint8_t *buf, size_t size, SysfsPreadFn pread_fn = ::pread)
{
    size_t total = 0;

    while(total < size)
    {
        ssize_t got = pread_fn(fd, buf + total, size - total, (off_t)total);

        if(got <= 0)
        {
            break;
        }

        total += (size_t)got;
    }

    uint8_t first;
    (void)pread_fn(fd, &first, 1, 0);

    return total;
}
