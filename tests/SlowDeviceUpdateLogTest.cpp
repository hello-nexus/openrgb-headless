/*---------------------------------------------------------*\
| SlowDeviceUpdateLogTest.cpp                               |
|                                                           |
|   Checks the device thread's slow-write warning: a        |
|   controller that keeps the default threshold is still    |
|   flagged past it, and one that overrides                 |
|   GetSlowUpdateThresholdMs() is flagged only past its     |
|   own threshold. Write times sit far from each threshold  |
|   so a busy machine does not change the outcome.          |
|                                                           |
|   Built and run by tests/run-tests.sh against the objects |
|   of a headless build.                                    |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "LogManager.h"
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

static std::mutex               log_mutex;
static std::vector<std::string> slow_warnings;

static void CaptureLog(void*, unsigned int, PLogMessage message)
{
    if((message->level == LL_WARNING) && (message->text.find(" took ") != std::string::npos))
    {
        std::lock_guard<std::mutex> lock(log_mutex);
        slow_warnings.push_back(message->text);
    }
}

/*---------------------------------------------------------*\
| A device whose write takes a set time; threshold 0 keeps  |
| the default one                                           |
\*---------------------------------------------------------*/
class TimedDevice : public RGBController
{
public:
    TimedDevice(const char* device_name, int write_ms_value, unsigned int threshold_ms_value)
        : writes(0), write_ms(write_ms_value), threshold_ms(threshold_ms_value)
    {
        name = device_name;
    }

    ~TimedDevice()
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

    unsigned int GetSlowUpdateThresholdMs()
    {
        return((threshold_ms == 0) ? RGBController::GetSlowUpdateThresholdMs() : threshold_ms);
    }

    /*-----------------------------------------------------*\
    | An update raised before the device thread ran is      |
    | lost, so raise it until one write has finished        |
    \*-----------------------------------------------------*/
    void WriteOnce()
    {
        while(writes.load() == 0)
        {
            UpdateLEDs();
            WaitForDeviceUpdate(5000);
        }
    }

    std::atomic<int>    writes;

private:
    int                 write_ms;
    unsigned int        threshold_ms;
};

static bool WarnedFor(const std::string& device_name)
{
    std::lock_guard<std::mutex> lock(log_mutex);

    for(const std::string& text : slow_warnings)
    {
        if(text.find(device_name + ": DeviceUpdateLEDs took ") != std::string::npos)
        {
            return(true);
        }
    }
    return(false);
}

static void RunCase(const char* device_name, int write_ms, unsigned int threshold_ms, bool expect_warning)
{
    TimedDevice device(device_name, write_ms, threshold_ms);
    device.WriteOnce();
    CHECK(WarnedFor(device_name) == expect_warning);
}

int main()
{
    LogManager::get()->RegisterLogManagerCallback(&CaptureLog, nullptr);

    /*-----------------------------------------------------*\
    | Default threshold, unchanged for every other device   |
    \*-----------------------------------------------------*/
    RunCase("default fast", 30, 0, false);
    RunCase("default slow", 450, 0, true);

    /*-----------------------------------------------------*\
    | A controller slow by design sets its own threshold    |
    \*-----------------------------------------------------*/
    RunCase("own threshold at expected time", 450, 1000, false);
    RunCase("own threshold exceeded", 1200, 1000, true);

    LogManager::get()->UnregisterLogManagerCallback(&CaptureLog, nullptr);

    if(failures == 0)
    {
        printf("PASS: all SlowDeviceUpdateLog tests passed\n");
        return 0;
    }

    printf("FAIL: %d failure(s)\n", failures);
    return 1;
}
