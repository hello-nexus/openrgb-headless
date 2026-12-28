/*---------------------------------------------------------*\
| SysfsEepromPage0Test.cpp                                  |
|                                                           |
|   Linux only. Checks that ReadSysfsEepromThenSelectPage0  |
|   ends every read with a lone 1-byte read at offset 0,    |
|   which leaves an ee1004 or spd5118 DIMM on SPD page 0.   |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <vector>
#include "SysfsEepromRead_Linux.h"

struct Call
{
    size_t count;
    off_t  offset;
};

static std::vector<Call> calls;
static std::vector<ssize_t> script;
static size_t eeprom_size;

static ssize_t fake_pread(int /*fd*/, void *buf, size_t count, off_t offset)
{
    calls.push_back({count, offset});
    ssize_t got;
    if(!script.empty())
    {
        got = script.front();
        script.erase(script.begin());
        if(got > (ssize_t)count) got = (ssize_t)count;
    }
    else
    {
        got = (offset >= (off_t)eeprom_size) ? 0 : (ssize_t)std::min(count, eeprom_size - (size_t)offset);
    }
    if(got > 0) memset(buf, 0x5A, (size_t)got);
    return got;
}

static int failures = 0;

static void check(bool ok, const char *what)
{
    if(!ok)
    {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

static void reset(size_t size)
{
    calls.clear();
    script.clear();
    eeprom_size = size;
}

static bool ends_on_page0()
{
    return !calls.empty() && calls.back().count == 1 && calls.back().offset == 0;
}

int main()
{
    uint8_t buf[2048];

    /*-----------------------------------------------------*\
    | DDR4 ee1004: 512 bytes in one read                    |
    \*-----------------------------------------------------*/
    reset(512);
    check(ReadSysfsEepromThenSelectPage0(3, buf, 512, fake_pread) == 512, "ddr4 full read returns 512");
    check(calls.size() == 2 && calls[0].count == 512 && calls[0].offset == 0, "ddr4 one full read first");
    check(ends_on_page0(), "ddr4 full read ends with byte 0");

    /*-----------------------------------------------------*\
    | Short reads continue where they stopped               |
    \*-----------------------------------------------------*/
    reset(512);
    script = {256, 256};
    check(ReadSysfsEepromThenSelectPage0(3, buf, 512, fake_pread) == 512, "short reads total 512");
    check(calls.size() == 3 && calls[1].offset == 256, "second read starts at 256");
    check(ends_on_page0(), "short reads end with byte 0");

    /*-----------------------------------------------------*\
    | A failed read mid-way still re-selects page 0         |
    \*-----------------------------------------------------*/
    reset(512);
    script = {256, -1};
    check(ReadSysfsEepromThenSelectPage0(3, buf, 512, fake_pread) == 256, "failed read returns bytes read");
    check(ends_on_page0(), "failed read ends with byte 0");

    /*-----------------------------------------------------*\
    | DDR5 spd5118: 2048-byte buffer, 1024-byte EEPROM      |
    \*-----------------------------------------------------*/
    reset(1024);
    check(ReadSysfsEepromThenSelectPage0(3, buf, 2048, fake_pread) == 1024, "ddr5 stops at end of file");
    check(ends_on_page0(), "ddr5 ends with byte 0");

    /*-----------------------------------------------------*\
    | Real file through ::pread                             |
    \*-----------------------------------------------------*/
    char path[] = "/tmp/spd-page0-test.XXXXXX";
    int fd = mkstemp(path);
    check(fd >= 0, "temp file created");
    if(fd >= 0)
    {
        uint8_t src[512];
        for(size_t i = 0; i < sizeof(src); i++) src[i] = (uint8_t)i;
        check(write(fd, src, sizeof(src)) == (ssize_t)sizeof(src), "temp file written");
        memset(buf, 0, sizeof(buf));
        check(ReadSysfsEepromThenSelectPage0(fd, buf, 512) == 512, "real file read returns 512");
        check(memcmp(buf, src, sizeof(src)) == 0, "real file contents match");
        close(fd);
        unlink(path);
    }

    if(failures == 0)
    {
        printf("SysfsEepromPage0Test: all checks passed\n");
        return 0;
    }
    return 1;
}
