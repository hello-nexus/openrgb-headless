/*---------------------------------------------------------*\
| GracefulExitDrainTest.cpp                                 |
|                                                           |
|   Checks RGBController::WaitForDeviceUpdate(timeout_ms),  |
|   the wait the graceful-exit packet is built on: it       |
|   returns only after every queued write has run through   |
|   the device thread, and gives up at its timeout while a  |
|   write is still running. The device writes block on a    |
|   gate the test opens, so nothing depends on timing.      |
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
#include <condition_variable>
#include <cstdio>
#include <mutex>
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

/*---------------------------------------------------------*\
| A device whose writes block until the test lets them go   |
\*---------------------------------------------------------*/
class GatedDevice : public RGBController
{
public:
    GatedDevice() : started(0), writes(0), permits(0)
    {
        name = "gated test device";

        /*-------------------------------------------------*\
        | With this flag the call flag is cleared before    |
        | the write, so an update raised during a write     |
        | runs another one; without it that update is       |
        | folded into the write in progress                 |
        \*-------------------------------------------------*/
        flags |= CONTROLLER_FLAG_RESET_BEFORE_UPDATE;
    }

    ~GatedDevice()
    {
        Release(1000);
        Shutdown();
    }

    void SetupZones() {}
    void DeviceUpdateLEDs()
    {
        std::unique_lock<std::mutex> lock(gate_mutex);
        started++;
        gate_cv.notify_all();
        gate_cv.wait(lock, [this]{ return(permits > 0); });
        permits--;
        writes++;
    }
    void DeviceUpdateZoneLEDs(int) {}
    void DeviceUpdateSingleLED(int) {}
    void DeviceUpdateMode() {}

    /*-----------------------------------------------------*\
    | The device thread clears the call flags as it starts, |
    | so an update raised before it ran is lost. Raise the  |
    | update until a write is seen to begin.                |
    \*-----------------------------------------------------*/
    void UpdateUntilStarted(int writes_started)
    {
        std::unique_lock<std::mutex> lock(gate_mutex);

        while(started < writes_started)
        {
            lock.unlock();
            UpdateLEDs();
            lock.lock();
            gate_cv.wait_for(lock, std::chrono::seconds(1), [this, writes_started]{ return(started >= writes_started); });
        }
    }

    void Release(int count)
    {
        std::lock_guard<std::mutex> lock(gate_mutex);
        permits += count;
        gate_cv.notify_all();
    }

    int                     started;
    std::atomic<int>        writes;

private:
    int                     permits;
    std::mutex              gate_mutex;
    std::condition_variable gate_cv;
};

int main()
{
    /*-----------------------------------------------------*\
    | Nothing queued: true at once                          |
    \*-----------------------------------------------------*/
    {
        GatedDevice device;

        CHECK(device.WaitForDeviceUpdate(60000));
        CHECK(device.writes == 0);
    }

    /*-----------------------------------------------------*\
    | A write in progress: the wait gives up at its timeout |
    | and reports it, then succeeds once the write is done  |
    \*-----------------------------------------------------*/
    {
        GatedDevice device;

        device.UpdateUntilStarted(1);

        CHECK(!device.WaitForDeviceUpdate(50));
        CHECK(device.writes == 0);

        device.Release(100);

        CHECK(device.WaitForDeviceUpdate(60000));
        CHECK(device.writes >= 1);
    }

    /*-----------------------------------------------------*\
    | A second update raised while the first is writing     |
    | counts too: the wait covers both                      |
    \*-----------------------------------------------------*/
    {
        GatedDevice device;

        device.UpdateUntilStarted(1);
        device.UpdateLEDs();
        device.Release(1);

        /*-------------------------------------------------*\
        | Block the second write too, so a wait that only   |
        | covered the first would return while it is held   |
        \*-------------------------------------------------*/
        CHECK(!device.WaitForDeviceUpdate(50));

        device.Release(100);

        CHECK(device.WaitForDeviceUpdate(60000));
        CHECK(device.writes >= 2);
    }

    /*-----------------------------------------------------*\
    | Holding device calls: the write in progress finishes, |
    | the update queued behind it never starts              |
    \*-----------------------------------------------------*/
    {
        GatedDevice device;

        device.UpdateUntilStarted(1);
        device.UpdateLEDs();

        CHECK(!device.WaitForDeviceUpdate(50));

        device.HoldDeviceCalls();

        CHECK(!device.WaitForDeviceCallEnd(50));

        device.Release(100);

        CHECK(device.WaitForDeviceCallEnd(60000));
        CHECK(device.writes == 1);
        CHECK(device.started == 1);
    }

    if(failures == 0)
    {
        printf("all passed\n");
    }

    return failures == 0 ? 0 : 1;
}
