/*---------------------------------------------------------*\
| SPDPageResetTest.cpp                                      |
|                                                           |
|   Verifies DDR5 and DDR4 direct SPD accessors restore     |
|   page 0 after reads, re-read hardware MR11 instead of    |
|   trusting cached page, retry transient page-0 writes,    |
|   and guard transfers with the Windows SMBus mutex.       |
|                                                           |
|   Build from the repository root (macOS/Linux):           |
|     c++ -std=c++17 -DSPD_MUTEX_STANDALONE_TEST            |
|       -ISPDAccessor -Ii2c_smbus -IRGBController           |
|       -Idependencies/json -I.                             |
|       tests/SPDPageResetTest.cpp                          |
|       SPDAccessor/SPDAccessor.cpp                         |
|       SPDAccessor/DDR5DirectAccessor.cpp                  |
|       SPDAccessor/DDR4DirectAccessor.cpp                  |
|       i2c_smbus/i2c_smbus.cpp                             |
|       -lpthread -o spd_page_reset_test                    |
|                                                           |
|   Build from the repository root (Windows MSVC):          |
|     cl /nologo /EHsc /std:c++17 /DWIN32                   |
|       /DSPD_MUTEX_STANDALONE_TEST                         |
|       /ISPDAccessor /Ii2c_smbus /Ii2c_smbus/Windows       |
|       /IRGBController /Idependencies/json /I.             |
|       tests/SPDPageResetTest.cpp                          |
|       SPDAccessor/SPDAccessor.cpp                         |
|       SPDAccessor/DDR5DirectAccessor.cpp                  |
|       SPDAccessor/DDR4DirectAccessor.cpp                  |
|       i2c_smbus/i2c_smbus.cpp                             |
|       /Fe:spd_page_reset_test.exe                         |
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

// Fork-only stub: hello-nexus/openrgb-headless calls RGBController::RecordWriteResult from i2c_smbus.cpp.
#include "RGBController.h"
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
        hub[0]        = 0x51;
        hub[1]        = 0x18;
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

static void test_ddr4_restores_page0_and_retries_spa0()
{
    FakeDdr4Bus bus;
    CHECK(DDR4DirectAccessor::isAvailable(&bus, 0x50));

    // Inject the transient SPA0 failure after isAvailable so at()'s restore_page0() exercises the retry.
    bus.fail_spa0_writes_left = 1;
    int spa0_before_at = bus.spa0_writes;

    DDR4DirectAccessor acc(&bus, 0x50);
    CHECK(acc.at(0x140) == 0x02);
    CHECK(bus.spa1_writes == 1);
    CHECK(bus.spa0_writes == spa0_before_at + 2);
    CHECK(bus.current_page == 0);
    CHECK(bus.fail_spa0_writes_left == 0);
}

#ifdef _WIN32
static const DWORD TEST_MUTEX_WAIT_MS         = 5000;
static const DWORD TEST_MUTEX_BUSY_TIMEOUT_MS = 50;

static void test_windows_smbus_mutex_blocks_recovers_and_respects_setting()
{
    const char* test_name = "Local\\Nexus.OpenRgbTest.Smbus.SPDPageResetTest";

    // 1. Re-entrancy on same thread
    {
        ScopedSmbusMutex outer(TEST_MUTEX_WAIT_MS, test_name);
        CHECK(outer.is_acquired());
        ScopedSmbusMutex inner(TEST_MUTEX_WAIT_MS, test_name);
        CHECK(inner.is_acquired());
    }

    // 2. Busy mutex held by another thread -> ScopedSmbusMutex times out when shared_smbus_access is on,
    //    and proceeds immediately when shared_smbus_access is off.
    HANDLE h = CreateMutexA(NULL, FALSE, test_name);
    CHECK(h != NULL);
    if(h != NULL)
    {
        HANDLE held_evt    = CreateEventA(NULL, TRUE, FALSE, NULL);
        HANDLE release_evt = CreateEventA(NULL, TRUE, FALSE, NULL);
        std::thread holder([&]() {
            DWORD st = WaitForSingleObject(h, TEST_MUTEX_WAIT_MS);
            SetEvent(held_evt);
            WaitForSingleObject(release_evt, TEST_MUTEX_WAIT_MS);
            if(st == WAIT_OBJECT_0 || st == WAIT_ABANDONED)
            {
                ReleaseMutex(h);
            }
        });
        WaitForSingleObject(held_evt, TEST_MUTEX_WAIT_MS);

        {
            ScopedSmbusMutex blocked(TEST_MUTEX_BUSY_TIMEOUT_MS, test_name);
            CHECK(!blocked.is_acquired());
        }

        ScopedSmbusMutex::shared_smbus_access_override() = false;
        {
            ScopedSmbusMutex bypassed(TEST_MUTEX_BUSY_TIMEOUT_MS, test_name);
            CHECK(bypassed.is_acquired());
        }
        ScopedSmbusMutex::shared_smbus_access_override() = true;

        SetEvent(release_evt);
        holder.join();
        CloseHandle(held_evt);
        CloseHandle(release_evt);

        // 3. Abandoned mutex -> ScopedSmbusMutex treats WAIT_ABANDONED as acquired and releases
        std::thread abandoner([&]() {
            WaitForSingleObject(h, TEST_MUTEX_WAIT_MS);
        });
        abandoner.join();

        {
            ScopedSmbusMutex reclaimed(TEST_MUTEX_WAIT_MS, test_name);
            CHECK(reclaimed.is_acquired());
        }

        bool other_got = false;
        std::thread verifier([&]() {
            ScopedSmbusMutex g(TEST_MUTEX_WAIT_MS, test_name);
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
    test_ddr4_restores_page0_and_retries_spa0();
#ifdef _WIN32
    test_windows_smbus_mutex_blocks_recovers_and_respects_setting();
#endif

    if(failures == 0)
    {
        printf("SPDPageResetTest: ALL PASSED\n");
        return 0;
    }
    printf("SPDPageResetTest: %d FAILED\n", failures);
    return 1;
}
