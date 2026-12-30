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
|       SPDAccessor/SPDDetector.cpp                         |
|       SPDAccessor/SPDWrapper.cpp                          |
|       i2c_smbus/i2c_smbus.cpp                             |
|       -lpthread -o spd_page_reset_test                    |
|     On Linux, also add                                    |
|       SPDAccessor/EE1004Accessor_Linux.cpp                |
|       SPDAccessor/SPD5118Accessor_Linux.cpp               |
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
|       SPDAccessor/SPDDetector.cpp                         |
|       SPDAccessor/SPDWrapper.cpp                          |
|       i2c_smbus/i2c_smbus.cpp                             |
|       i2c_smbus/Windows/SMBusExitGate.cpp                 |
|       /Fe:spd_page_reset_test.exe                         |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <cstdio>
#include <cstring>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <thread>
#include "DDR4DirectAccessor.h"
#include "DDR5DirectAccessor.h"
#include "LogManager.h"
#include "SPDDetector.h"
#include "SPDMutex.h"
#include "SPDWrapper.h"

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
    int     fail_page_writes_left   = 0;
    int     mr11_reads              = 0;
    int     transfers               = 0;
    bool    mr11_write_fails        = false;
    bool    mr11_write_switches     = true;
    bool    mr11_readable           = true;
    bool    hub_hidden_off_page0    = false;    // hub magic reads 0 while MR11 is non-zero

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
            if(target != 0 && fail_page_writes_left > 0)
            {
                fail_page_writes_left--;
                return -1;
            }
            if(!mr11_write_fails || mr11_write_switches)
            {
                current_page = target;
            }
            return mr11_write_fails ? -1 : 0;
        }

        if(size == I2C_SMBUS_BYTE_DATA && read_write == I2C_SMBUS_READ)
        {
            if(command == 0x0B)
            {
                mr11_reads++;
                if(!mr11_readable)
                {
                    return -1;
                }
                data->byte = current_page;
                return 0;
            }
            if(command < 0x80)
            {
                data->byte = (hub_hidden_off_page0 && current_page != 0) ? 0 : hub[command];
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
    int     fail_spa1_writes_left   = 0;
    int     spa0_writes             = 0;
    int     spa1_writes             = 0;
    int     transfers               = 0;
    bool    spa_acks                = true;     // page-select writes report success
    bool    spa_switches            = true;     // page-select writes take effect
    bool    page_readable           = true;     // 0x36 acknowledges a read while on page 0
    bool    other_acks_page0        = false;    // another device acknowledges reads of 0x36

    FakeDdr4Bus()
    {
        eeprom[0x00]  = 0x23;
        eeprom[0x02]  = SPD_DDR4_SDRAM;
        eeprom[0x140] = 0x02;
        eeprom[0x141] = 0x9E;
    }

    s32 i2c_smbus_xfer(u8 addr, char read_write, u8 command, int size, i2c_smbus_data* data) override
    {
        transfers++;
        if(addr == 0x36 && read_write == I2C_SMBUS_READ)
        {
            data->byte = 0;
            return (other_acks_page0 || (page_readable && current_page == 0)) ? 0 : -1;
        }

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
            }
            else
            {
                spa1_writes++;
                if(fail_spa1_writes_left > 0)
                {
                    fail_spa1_writes_left--;
                    return -1;
                }
            }
            if(spa_switches)
            {
                current_page = (addr == 0x36) ? 0 : 1;
            }
            return spa_acks ? 0 : -1;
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

static void test_ddr5_probe_retries_page0_reset()
{
    FakeDdr5Bus bus;
    bus.hub_hidden_off_page0   = true;
    bus.current_page           = 3;
    bus.fail_page0_writes_left = 1;

    CHECK(DDR5DirectAccessor::isAvailable(&bus, 0x50));
    CHECK(bus.current_page == 0);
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

static void test_ddr4_normal_write()
{
    FakeDdr4Bus bus;
    DDR4DirectAccessor acc(&bus, 0x50);

    CHECK(acc.at(0x02) == SPD_DDR4_SDRAM);
    CHECK(bus.transfers == 2);
    CHECK(bus.current_page == 0);

    bus.transfers = 0;
    CHECK(acc.at(0x140) == 0x02);
    CHECK(bus.transfers == 3);
    CHECK(bus.current_page == 0);
}

static void test_ddr4_switches_without_ack()
{
    FakeDdr4Bus bus;
    bus.spa_acks = false;
    CHECK(DDR4DirectAccessor::isAvailable(&bus, 0x50));

    DDR4DirectAccessor acc(&bus, 0x50);

    bus.transfers = 0;
    CHECK(acc.at(0x02) == SPD_DDR4_SDRAM);
    CHECK(bus.transfers == 3);
    CHECK(bus.current_page == 0);

    bus.transfers = 0;
    CHECK(acc.at(0x141) == 0x9E);
    CHECK(bus.transfers == 5);
    CHECK(bus.current_page == 0);

    CHECK(acc.jedec_id() == 0x021D);
}

static void test_ddr4_write_fails_without_switching()
{
    FakeDdr4Bus bus;
    bus.spa_acks     = false;
    bus.spa_switches = false;
    bus.eeprom[0x40] = 0x55;
    DDR4DirectAccessor acc(&bus, 0x50);

    // Page 0 is still readable; a page 1 address must not return the page 0 byte.
    CHECK(acc.at(0x02) == SPD_DDR4_SDRAM);
    bus.transfers = 0;
    CHECK(acc.at(0x140) == 0xFF);
    CHECK(bus.transfers == 8);
    CHECK(bus.current_page == 0);
}

static void test_ddr4_retries_transient_spa1_failure()
{
    FakeDdr4Bus bus;
    bus.fail_spa1_writes_left = 1;
    DDR4DirectAccessor acc(&bus, 0x50);

    CHECK(acc.at(0x140) == 0x02);
    CHECK(bus.current_page == 0);
}

static void test_ddr4_unreadable_page_still_reads()
{
    FakeDdr4Bus bus;
    bus.spa_acks      = false;
    bus.page_readable = false;
    DDR4DirectAccessor acc(&bus, 0x50);

    bus.transfers = 0;
    CHECK(acc.at(0x02) == SPD_DDR4_SDRAM);
    CHECK(bus.transfers == 9);

    bus.transfers = 0;
    CHECK(acc.at(0x140) == 0x02);
    CHECK(bus.transfers == 9);
    CHECK(bus.current_page == 0);
}

static void test_ddr4_other_device_acks_page0()
{
    FakeDdr4Bus bus;
    bus.spa_acks         = false;
    bus.other_acks_page0 = true;
    DDR4DirectAccessor acc(&bus, 0x50);

    CHECK(acc.at(0x140) == 0x02);
    CHECK(bus.current_page == 0);
}

static void test_ddr4_failed_restore_keeps_byte()
{
    FakeDdr4Bus bus;
    bus.fail_spa0_writes_left = 100;
    DDR4DirectAccessor acc(&bus, 0x50);

    CHECK(acc.at(0x140) == 0x02);
    CHECK(bus.spa0_writes == 3);
    CHECK(bus.current_page == 1);

    // The next page 0 read recovers once the bus does.
    bus.fail_spa0_writes_left = 0;
    CHECK(acc.at(0x02) == SPD_DDR4_SDRAM);
    CHECK(bus.current_page == 0);
}

static void test_ddr5_failed_page_write()
{
    // The write errors but the page did switch.
    {
        FakeDdr5Bus bus;
        bus.mr11_write_fails = true;
        DDR5DirectAccessor acc(&bus, 0x50);
        CHECK(acc.at(0x200) == 0x02);
    }

    // The write errors and MR11 cannot be read.
    {
        FakeDdr5Bus bus;
        bus.mr11_write_fails = true;
        bus.mr11_readable    = false;
        DDR5DirectAccessor acc(&bus, 0x50);
        CHECK(acc.at(0x200) == 0x02);
    }

    // The hub rejects writes: Kingston Fury modules are detected by their page 0 bytes.
    {
        FakeDdr5Bus bus;
        bus.mr11_write_fails    = true;
        bus.mr11_write_switches = false;
        bus.eeprom[0x00]        = 0x30;
        bus.eeprom[0x01]        = 0x10;
        DDR5DirectAccessor acc(&bus, 0x50);
        CHECK(acc.jedec_id() == JEDEC_KINGSTON_2);
        bus.transfers = 0;
        CHECK(acc.at(0x200) == 0x30);
        CHECK(bus.transfers == 6);
    }

    // One failed page write is retried.
    {
        FakeDdr5Bus bus;
        bus.fail_page_writes_left = 1;
        DDR5DirectAccessor acc(&bus, 0x50);
        CHECK(acc.at(0x200) == 0x02);
        CHECK(bus.current_page == 0);
    }
}

// The detector holds the bus lock while the accessors take it again.
static void test_detector_holds_lock_across_probe()
{
    {
        FakeDdr4Bus bus;
        SPDDetector det(&bus, 0x50, SPD_RESERVED);
        CHECK(det.is_valid());
        CHECK(det.memory_type() == SPD_DDR4_SDRAM);
        CHECK(bus.current_page == 0);
    }

    {
        FakeDdr5Bus bus;
        SPDDetector det(&bus, 0x50, SPD_RESERVED);
        CHECK(det.is_valid());
        CHECK(det.memory_type() == SPD_DDR5_SDRAM);
        CHECK(bus.current_page == 0);
    }

    {
        FakeDdr4Bus bus;
        DDR4DirectAccessor acc(&bus, 0x50);
        ScopedTransferLock held(&bus);
        CHECK(acc.at(0x140) == 0x02);
        CHECK(bus.current_page == 0);
    }
}

#ifndef _WIN32
// A refused wait fails a JEDEC ID or part number read before any byte, never halfway.
static void test_wrapper_reads_whole_id_or_nothing()
{
    const char part[] = "NEXUS-TEST-PART";

    FakeDdr4Bus bus;
    for(int i = 0; i < 20; i++)
    {
        bus.eeprom[0x149 + i] = (i < (int)strlen(part)) ? part[i] : ' ';
    }
    SPDDetector det(&bus, 0x50, SPD_RESERVED);
    CHECK(det.is_valid());

    // One grant: the whole read runs under it.
    ScopedSmbusMutex::grants_left() = 1;
    SPDWrapper whole(det);
    CHECK(whole.jedec_id() == 0x021D);

    ScopedSmbusMutex::grants_left() = 1;
    std::string full = whole.part_number();
    CHECK(full.compare(0, strlen(part), part) == 0);
    CHECK(full.find('\xFF') == std::string::npos);

    // No grant: nothing is read and the module stays unreadable.
    ScopedSmbusMutex::grants_left() = 0;
    bus.transfers = 0;
    SPDWrapper refused(det);
    CHECK(refused.jedec_id() == 0x0000);
    CHECK(refused.part_number().empty());
    CHECK(refused.manufacturer_data(0) == 0xFF);
    CHECK(bus.transfers == 0);

    ScopedSmbusMutex::grants_left() = 1;
    CHECK(refused.part_number().empty());

    // A copy keeps the ID already read instead of reading it again.
    ScopedSmbusMutex::grants_left() = 0;
    SPDWrapper copy(whole);
    CHECK(copy.jedec_id() == 0x021D);

    ScopedSmbusMutex::grants_left() = -1;
    CHECK(bus.current_page == 0);
}
#endif

#ifdef _WIN32
// Takes the SMBus mutex inside each transfer, as i2c_smbus_pawnio does.
class LockingDdr4Bus : public FakeDdr4Bus
{
public:
    s32 i2c_smbus_xfer(u8 addr, char read_write, u8 command, int size, i2c_smbus_data* data) override
    {
        ScopedSmbusMutex guard;
        return FakeDdr4Bus::i2c_smbus_xfer(addr, read_write, command, size, data);
    }
};

static void test_windows_concurrent_transfer_does_not_deadlock()
{
    LockingDdr4Bus    bus;
    std::atomic<bool> stop{false};
    std::atomic<bool> done{false};

    std::thread device_thread([&]() {
        while(!stop)
        {
            bus.i2c_smbus_read_byte_data(0x27, 0x00);
        }
    });
    std::thread spd_thread([&]() {
        CHECK(DDR4DirectAccessor::isAvailable(&bus, 0x50));
        DDR4DirectAccessor acc(&bus, 0x50);
        for(int i = 0; i < 20; i++)
        {
            CHECK(acc.at(0x140) == 0x02);
        }
        done = true;
    });

    for(int i = 0; i < 100 && !done; i++)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if(!done)
    {
        // The threads cannot be joined once they deadlock.
        printf("FAIL: an SPD read deadlocked with another transfer on the same bus\n");
        fflush(stdout);
        _Exit(1);
    }

    spd_thread.join();
    stop = true;
    device_thread.join();
}

static const DWORD TEST_MUTEX_WAIT_MS         = 5000;
static const DWORD TEST_MUTEX_BUSY_TIMEOUT_MS = 50;

// A busy mutex stops the whole probe before any transfer, and an accessor waits for it once.
static void test_windows_busy_mutex_writes_nothing()
{
    HANDLE h           = CreateMutexA(NULL, FALSE, SPD_SMBUS_MUTEX_NAME);
    HANDLE held_evt    = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE release_evt = CreateEventA(NULL, TRUE, FALSE, NULL);
    std::thread holder([&]() {
        DWORD st = WaitForSingleObject(h, TEST_MUTEX_WAIT_MS);
        SetEvent(held_evt);
        WaitForSingleObject(release_evt, INFINITE);
        if(st == WAIT_OBJECT_0 || st == WAIT_ABANDONED)
        {
            ReleaseMutex(h);
        }
    });
    WaitForSingleObject(held_evt, TEST_MUTEX_WAIT_MS);

    {
        FakeDdr4Bus bus;
        SPDDetector det(&bus, 0x50, SPD_RESERVED);
        CHECK(!det.is_valid());
        CHECK(bus.transfers == 0);
    }

    {
        FakeDdr4Bus bus;
        DDR4DirectAccessor acc(&bus, 0x50);
        CHECK(acc.at(0x140) == 0xFF);
        auto start = std::chrono::steady_clock::now();
        CHECK(acc.at(0x141) == 0xFF);
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(SPD_SMBUS_MUTEX_TIMEOUT_MS / 2));
        CHECK(bus.transfers == 0);
    }

    SetEvent(release_evt);
    holder.join();
    CloseHandle(held_evt);
    CloseHandle(release_evt);
    CloseHandle(h);
}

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
    test_ddr5_failed_page_write();
    test_ddr5_probe_retries_page0_reset();
    test_ddr4_restores_page0_and_retries_spa0();
    test_ddr4_normal_write();
    test_ddr4_switches_without_ack();
    test_ddr4_write_fails_without_switching();
    test_ddr4_retries_transient_spa1_failure();
    test_ddr4_unreadable_page_still_reads();
    test_ddr4_other_device_acks_page0();
    test_ddr4_failed_restore_keeps_byte();
    test_detector_holds_lock_across_probe();
#ifndef _WIN32
    test_wrapper_reads_whole_id_or_nothing();
#endif
#ifdef _WIN32
    test_windows_busy_mutex_writes_nothing();
    test_windows_concurrent_transfer_does_not_deadlock();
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
