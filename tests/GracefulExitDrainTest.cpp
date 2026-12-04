/*---------------------------------------------------------*\
| GracefulExitDrainTest.cpp                                 |
|                                                           |
|   Checks RGBController::WaitForDeviceUpdate(timeout_ms),  |
|   the wait the graceful-exit packet is built on: it       |
|   returns only after every queued write has run through   |
|   the device thread, and gives up at its timeout while a  |
|   write is still running.                                 |
|                                                           |
|   Build from the repository root after a normal build:    |
|     c++ -std=c++17 $(INCPATH of the generated Makefile)  |
|       tests/GracefulExitDrainTest.cpp RGBController.o ... |
|     linked with the objects of the headless build, minus  |
|     the one holding main().                               |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include "RGBController.h"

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

class SlowDevice : public RGBController
{
public:
    SlowDevice(unsigned int write_ms) : write_ms(write_ms), writes(0)
    {
        name = "slow test device";

        /*-------------------------------------------------*\
        | With this flag the call flag is cleared before    |
        | the write, so an update raised during a write     |
        | runs another one; without it that update is       |
        | folded into the write in progress                 |
        \*-------------------------------------------------*/
        flags |= CONTROLLER_FLAG_RESET_BEFORE_UPDATE;

        /*-------------------------------------------------*\
        | The device thread clears the call flags as it     |
        | starts, so an update raised before it ran is      |
        | lost. A real controller is never asked for one    |
        | this early.                                       |
        \*-------------------------------------------------*/
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    ~SlowDevice()
    {
        Shutdown();
    }

    void SetupZones() {}
    void DeviceUpdateLEDs()
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(write_ms));
        writes++;
    }
    void DeviceUpdateZoneLEDs(int) {}
    void DeviceUpdateSingleLED(int) {}
    void DeviceUpdateMode() {}

    unsigned int        write_ms;
    std::atomic<int>    writes;
};

static long long ElapsedMs(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
}

int main()
{
    /*-----------------------------------------------------*\
    | Nothing queued: returns at once, true                 |
    \*-----------------------------------------------------*/
    {
        SlowDevice device(100);
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

        CHECK(device.WaitForDeviceUpdate(1000));
        CHECK(ElapsedMs(start) < 100);
        CHECK(device.writes == 0);
    }

    /*-----------------------------------------------------*\
    | One queued write: the wait ends after it finished     |
    \*-----------------------------------------------------*/
    {
        SlowDevice device(200);
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

        device.UpdateLEDs();

        CHECK(device.WaitForDeviceUpdate(3000));
        CHECK(device.writes == 1);
        CHECK(ElapsedMs(start) >= 190);
        CHECK(ElapsedMs(start) < 1500);
    }

    /*-----------------------------------------------------*\
    | A second update queued while the first is writing     |
    | counts too: the wait covers both                      |
    \*-----------------------------------------------------*/
    {
        SlowDevice device(200);

        device.UpdateLEDs();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        device.UpdateLEDs();

        CHECK(device.WaitForDeviceUpdate(3000));
        CHECK(device.writes == 2);
    }

    /*-----------------------------------------------------*\
    | A write longer than the timeout: gives up at the      |
    | timeout and reports it                                |
    \*-----------------------------------------------------*/
    {
        SlowDevice device(800);
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

        device.UpdateLEDs();

        CHECK(!device.WaitForDeviceUpdate(100));
        CHECK(ElapsedMs(start) >= 90);
        CHECK(ElapsedMs(start) < 600);
        CHECK(device.WaitForDeviceUpdate(3000));
        CHECK(device.writes == 1);
    }

    if(failures == 0)
    {
        printf("all passed\n");
    }

    return failures == 0 ? 0 : 1;
}
