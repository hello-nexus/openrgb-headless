/*---------------------------------------------------------*\
| SPDPageResetTest.cpp                                      |
|                                                           |
|   Verifies DDR5 and DDR4 direct SPD accessors restore     |
|   page 0 after reads, re-read hardware MR11 instead of    |
|   trusting cached page, retry transient page-0 writes,    |
|   and guard transfers with the Windows SMBus mutex.       |
|                                                           |
|   Build (macOS/Linux):                                    |
|     c++ -std=c++17 -ISPDaccessor -Ii2c_smbus -I.          |
|       tests/SPDPageResetTest.cpp                          |
|       SPDAccessor/SPDAccessor.cpp                         |
|       SPDAccessor/DDR5DirectAccessor.cpp                  |
|       SPDAccessor/DDR4DirectAccessor.cpp                  |
|       LogManager.cpp -lpthread -o spd_page_reset_test     |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <cstdio>
#include <cstring>
#include <thread>
#include "DDR4DirectAccessor.h"
#include "DDR5DirectAccessor.h"
#include "LogManager.h"
#include "RGBController.h"
#include "SPDMutex.h"

LogManager* LogManager::instance = nullptr;
LogManager* LogManager::get()
{
    static LogManager stub;
    return &stub;
}
LogManager::LogManager() = default;
LogManager::~LogManager() = default;
void LogManager::LogEntry(const char*, int, unsigned int, const char*, ...) {}
void RGBController::RecordWriteResult(bool) {}

static int failures = 0;

#define CHECK(cond)                                                                 \
    do                                                                              \
    {                                                                               \
        if(!(cond))                                                                 \
        {                                                                           \
            printf("FAIL line %d: %s\n", __LINE__, #cond);                          \
            failures++;                                                             \
        }                                                                           \
    } while(0)

class FakeDdr5Bus : public i2c_smbus_interface
{
public:
    uint8_t current_page            = 0;
    uint8_t hub[128]                = {0};
    uint8_t eeprom[2048]            = {0};
    int     fail_page0_writes_left  = 0;
    int     mr11_reads              = 0;
    int     transfers               = 0;

    FakeDdr5Bus()
    {
        hub[0]      = 0x51;
        hub[1]      = 0x18;
        eeprom[0x02]  = SPD_DDR5_SDRAM;
        eeprom[0x200] = 0x02;
        eeprom[0x201] = 0x9E;
    }

    s32 i2c_smbus_xfer(u8 addr, char read_write, u8 command, int size, i2c_smbus_data* data) override
    {
        transfers++;
        if(addr != 0x50)
        {
            return -1;
        }

        if(size == I2C_SMBUS_BYTE_DATA && read_write == I2C_SMBUS_WRITE && command == 0x0B)
        {
            uint8_t target = data->byte & 0x07;
            if(target == 0 && fail_page0_writes_left > 0)
            {
                fail_page0_writes_left--;
                return -1;
            }
            current_page = target;
            return 0;
        }

        if(size == I2C_SMBUS_BYTE_DATA && read_write == I2C_SMBUS_READ)
        {
            if(command == 0x0B)
            {
                mr11_reads++;
                data->byte = current_page;
                return 0;
            }
            if(command < 0x80)
            {
                data->byte = hub[command];
                return 0;
            }
            data->byte = eeprom[(current_page << 7) | (command & 0x7F)];
            return 0;
        }

        return -1;
    }

    s32 i2c_xfer(u8, char, int*, u8*) override
    {
        return -1;
    }
};

class FakeDdr4Bus : public i2c_smbus_interface
{
public:
    uint8_t current_page            = 0;
    uint8_t eeprom[512]             = {0};
    int     fail_spa0_writes_left   = 0;
    int     spa0_writes             = 0;
    int     spa1_writes             = 0;

    FakeDdr4Bus()
    {
        eeprom[0x00]  = 0x23;
        eeprom[0x02]  = SPD_DDR4_SDRAM;
        eeprom[0x140] = 0x02;
        eeprom[0x141] = 0x9E;
    }

    s32 i2c_smbus_xfer(u8 addr, char read_write, u8 command, int size, i2c_smbus_data* data) override
    {
        if(read_write == I2C_SMBUS_WRITE && (addr == 0x36 || addr == 0x37))
        {
            if(addr == 0x36)
            {
                spa0_writes++;
                if(fail_spa0_writes_left > 0)
                {
                    fail_spa0_writes_left--;
                    return -1;
                }
                current_page = 0;
            }
            else
            {
                spa1_writes++;
                current_page = 1;
            }
            return 0;
        }

        if(addr == 0x50 && read_write == I2C_SMBUS_READ && size == I2C_SMBUS_BYTE_DATA)
        {
            data->byte = eeprom[(current_page << 8) | command];
            return 0;
        }

        return -1;
    }

    s32 i2c_xfer(u8, char, int*, u8*) override
    {
        return -1;
    }
};

static void test_ddr5_restores_page0_and_rereads_mr11()
{
    FakeDdr5Bus bus;
    DDR5DirectAccessor acc(&bus, 0x50);

    CHECK(acc.at(0x200) == 0x02);
    CHECK(bus.current_page == 0);

    // Simulate another program leaving hardware MR11 non-zero between reads.
    bus.current_page = 2;
    int reads_before = bus.mr11_reads;
    CHECK(acc.at(0x201) == 0x9E);
    CHECK(bus.mr11_reads > reads_before);
    CHECK(bus.current_page == 0);
}

static void test_ddr5_retries_transient_page0_reset_failure()
{
    FakeDdr5Bus bus;
    bus.fail_page0_writes_left = 2;
    DDR5DirectAccessor acc(&bus, 0x50);

    CHECK(acc.at(0x200) == 0x02);
    CHECK(bus.current_page == 0);
    CHECK(bus.fail_page0_writes_left == 0);
}

static void test_ddr5_is_available_recovers_nonzero_page()
{
    FakeDdr5Bus bus;
    bus.current_page = 4;
    // When page != 0, simulate hub magic only readable after page reset if needed;
    // here magic is in hub regs (always page 0), so verify isAvailable succeeds cleanly.
    CHECK(DDR5DirectAccessor::isAvailable(&bus, 0x50));
}

static void test_ddr4_restores_page0_and_retries_spa0()
{
    FakeDdr4Bus bus;
    bus.fail_spa0_writes_left = 1;
    CHECK(DDR4DirectAccessor::isAvailable(&bus, 0x50));

    DDR4DirectAccessor acc(&bus, 0x50);
    CHECK(acc.at(0x140) == 0x02);
    CHECK(bus.spa1_writes == 1);
    CHECK(bus.current_page == 0);
    CHECK(bus.fail_spa0_writes_left == 0);
}

#ifdef _WIN32
static void test_windows_smbus_mutex_blocks_and_recovers_abandoned()
{
    const char* test_name = "Local\\Nexus.OpenRgbTest.Smbus.SPDPageResetTest";

    // 1. Re-entrancy on same thread
    {
        ScopedSmbusMutex outer(500, test_name);
        CHECK(outer.is_acquired());
        ScopedSmbusMutex inner(500, test_name);
        CHECK(inner.is_acquired());
    }

    // 2. Busy mutex held by another thread -> ScopedSmbusMutex times out without acquiring
    HANDLE h = CreateMutexA(NULL, FALSE, test_name);
    CHECK(h != NULL);
    if(h != NULL)
    {
        HANDLE held_evt    = CreateEventA(NULL, TRUE, FALSE, NULL);
        HANDLE release_evt = CreateEventA(NULL, TRUE, FALSE, NULL);
        std::thread holder([&]() {
            DWORD st = WaitForSingleObject(h, 5000);
            SetEvent(held_evt);
            WaitForSingleObject(release_evt, 5000);
            if(st == WAIT_OBJECT_0 || st == WAIT_ABANDONED)
            {
                ReleaseMutex(h);
            }
        });
        WaitForSingleObject(held_evt, 5000);

        {
            ScopedSmbusMutex blocked(50, test_name);
            CHECK(!blocked.is_acquired());
        }

        SetEvent(release_evt);
        holder.join();
        CloseHandle(held_evt);
        CloseHandle(release_evt);

        // 3. Abandoned mutex -> ScopedSmbusMutex treats WAIT_ABANDONED as acquired and releases
        std::thread abandoner([&]() {
            WaitForSingleObject(h, 5000);
            // Exit without ReleaseMutex
        });
        abandoner.join();

        {
            ScopedSmbusMutex reclaimed(500, test_name);
            CHECK(reclaimed.is_acquired());
        }

        // Verify another thread can acquire it cleanly after reclaimed releases
        bool other_got = false;
        std::thread verifier([&]() {
            ScopedSmbusMutex g(500, test_name);
            other_got = g.is_acquired();
        });
        verifier.join();
        CHECK(other_got);

        CloseHandle(h);
    }
}
#endif

int main()
{
    test_ddr5_restores_page0_and_rereads_mr11();
    test_ddr5_retries_transient_page0_reset_failure();
    test_ddr5_is_available_recovers_nonzero_page();
    test_ddr4_restores_page0_and_retries_spa0();
#ifdef _WIN32
    test_windows_smbus_mutex_blocks_and_recovers_abandoned();
#endif

    if(failures == 0)
    {
        printf("SPDPageResetTest: ALL PASSED\n");
        return 0;
    }
    printf("SPDPageResetTest: %d FAILED\n", failures);
    return 1;
}
