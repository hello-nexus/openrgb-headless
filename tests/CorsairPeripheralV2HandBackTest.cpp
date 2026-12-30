/*---------------------------------------------------------*\
| CorsairPeripheralV2HandBackTest.cpp                       |
|                                                           |
|   Checks how Corsair V2 devices go back to hardware mode  |
|   when their controller is deleted: the K70 Core SE RGB   |
|   repeats and checks the command within a time limit,     |
|   every other device sends its single command, and no     |
|   lighting frame follows the hand-back.                   |
|                                                           |
|   Linked with the objects of the headless build, minus    |
|   the one holding main(); the hid_* functions below take  |
|   the place of the shared hidapi library's.               |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>
#include <hidapi.h>
#include "CorsairPeripheralV2HardwareController.h"
#include "CorsairPeripheralV2SoftwareController.h"
#include "RGBController_CorsairV2Hardware.h"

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

typedef std::vector<unsigned char> Bytes;

/*---------------------------------------------------------*\
| Fake device: replies echo the command, as the K70 Core SE |
| RGB does, and hold the render mode                        |
\*---------------------------------------------------------*/
struct hid_device_
{
    std::mutex          mutex;
    std::vector<Bytes>  sent;
    std::deque<Bytes>   replies;
    int                 mode            = CORSAIR_V2_MODE_HW;
    int                 ignore_hw       = 0;        /* hardware mode commands to ignore  */
    int                 reverts         = 0;        /* hardware modes that do not hold   */
    std::chrono::steady_clock::time_point revert_at = std::chrono::steady_clock::time_point::max();
    bool                silent          = false;
    bool                refuse_mode_get = false;
    int                 fail_writes     = 0;        /* next writes to fail               */
    int                 write_ms        = 0;
    bool                closed          = false;
    int                 writes_closed   = 0;
};

extern "C"
{
    int HID_API_EXPORT_CALL hid_write(hid_device* dev, const unsigned char* data, size_t length)
    {
        if(dev->write_ms > 0)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(dev->write_ms));
        }

        std::lock_guard<std::mutex> lock(dev->mutex);

        if(dev->closed)
        {
            dev->writes_closed++;
        }

        dev->sent.emplace_back(data, data + length);

        if(dev->fail_writes > 0)
        {
            dev->fail_writes--;
            return(-1);
        }

        if(std::chrono::steady_clock::now() >= dev->revert_at)
        {
            dev->mode       = CORSAIR_V2_MODE_SW;
            dev->revert_at  = std::chrono::steady_clock::time_point::max();
        }

        Bytes reply(64, 0);
        reply[1] = data[2];

        if(data[2] == CORSAIR_V2_CMD_SET && data[3] == CORSAIR_V2_VALUE_MODE)
        {
            if(data[5] == CORSAIR_V2_MODE_HW && dev->ignore_hw > 0)
            {
                dev->ignore_hw--;
            }
            else
            {
                dev->mode = data[5];

                if(dev->mode == CORSAIR_V2_MODE_HW && dev->reverts > 0)
                {
                    dev->reverts--;
                    dev->revert_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(10);
                }
            }
        }
        else if(data[2] == CORSAIR_V2_CMD_GET && data[3] == CORSAIR_V2_VALUE_MODE)
        {
            reply[2] = dev->refuse_mode_get ? 5 : 0;
            reply[3] = dev->refuse_mode_get ? 0 : (unsigned char)dev->mode;
        }
        else if(data[2] == CORSAIR_V2_CMD_BLK_WN)
        {
            return((int)length);
        }

        if(!dev->silent)
        {
            dev->replies.push_back(reply);
        }

        return((int)length);
    }

    int HID_API_EXPORT_CALL hid_read_timeout(hid_device* dev, unsigned char* data, size_t length, int milliseconds)
    {
        {
            std::lock_guard<std::mutex> lock(dev->mutex);

            if(!dev->replies.empty())
            {
                size_t copied = std::min(length, dev->replies.front().size());
                memcpy(data, dev->replies.front().data(), copied);
                dev->replies.pop_front();
                return((int)copied);
            }
        }

        if(milliseconds > 0)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
        }

        return(0);
    }

    int HID_API_EXPORT_CALL hid_get_serial_number_string(hid_device*, wchar_t* string, size_t maxlen)
    {
        if(maxlen > 0)
        {
            string[0] = L'\0';
        }
        return(0);
    }

    void HID_API_EXPORT_CALL hid_close(hid_device* dev)
    {
        std::lock_guard<std::mutex> lock(dev->mutex);
        dev->closed = true;
    }
}

static bool IsSetHardware(const Bytes& packet)
{
    return(packet[2] == CORSAIR_V2_CMD_SET && packet[3] == CORSAIR_V2_VALUE_MODE && packet[5] == CORSAIR_V2_MODE_HW);
}

static bool IsGetMode(const Bytes& packet)
{
    return(packet[2] == CORSAIR_V2_CMD_GET && packet[3] == CORSAIR_V2_VALUE_MODE);
}

static int CountSetHardware(const hid_device_& dev)
{
    return((int)std::count_if(dev.sent.begin(), dev.sent.end(), IsSetHardware));
}

/*---------------------------------------------------------*\
| Controller with its own time limit, so a busy test PC     |
| cannot cut the number of tries short                      |
\*---------------------------------------------------------*/
class TestController : public CorsairPeripheralV2HWController
{
public:
    TestController(hid_device* dev, unsigned int limit) : CorsairPeripheralV2HWController(dev, "mock", "Corsair K70 Core SE RGB", 0x1B1C, CORSAIR_K70_CORE_SE_RGB_PID)
    {
        hand_back_limit = limit;
    }
};

static const unsigned int NO_LIMIT = 60000;

/*---------------------------------------------------------*\
| Builds a K70 Core SE RGB on dev, lets setup change the    |
| device, deletes the controller, and returns how long the  |
| delete took. dev.sent then holds only what it sent.       |
\*---------------------------------------------------------*/
template<typename Setup>
static int HandBackMs(hid_device_& dev, unsigned int limit, Setup setup)
{
    TestController* controller = new TestController(&dev, limit);

    CHECK(dev.mode == CORSAIR_V2_MODE_SW);

    dev.sent.clear();
    setup();

    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    delete controller;

    CHECK(dev.closed);
    CHECK(dev.writes_closed == 0);

    /*-----------------------------------------------------*\
    | Only the render mode is read or set: no profile save, |
    | firmware or other command                             |
    \*-----------------------------------------------------*/
    CHECK(std::all_of(dev.sent.begin(), dev.sent.end(), [](const Bytes& packet){ return(IsSetHardware(packet) || IsGetMode(packet)); }));

    return((int)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
}

static const int SLACK_MS = 1000;       /* room for a busy test PC */

static void TestConfirmedAfterTwoTries()
{
    hid_device_ dev;
    HandBackMs(dev, NO_LIMIT, []{});

    CHECK(CountSetHardware(dev) == 2);
    CHECK(dev.sent.size() == 5);
    CHECK(dev.mode == CORSAIR_V2_MODE_HW);
}

static void TestIgnoredCommandIsRepeated()
{
    hid_device_ dev;
    HandBackMs(dev, NO_LIMIT, [&dev]{ dev.ignore_hw = 2; });

    CHECK(CountSetHardware(dev) == 4);
    CHECK(dev.mode == CORSAIR_V2_MODE_HW);
}

static void TestModeThatDoesNotHoldIsRepeated()
{
    hid_device_ dev;
    HandBackMs(dev, NO_LIMIT, [&dev]{ dev.reverts = 3; });

    CHECK(CountSetHardware(dev) == 5);
    CHECK(dev.mode == CORSAIR_V2_MODE_HW);
}

static void TestStaleRepliesAreNotTheAnswer()
{
    hid_device_ dev;
    HandBackMs(dev, NO_LIMIT, [&dev]
    {
        dev.ignore_hw = 1;

        for(int i = 0; i < 4; i++)
        {
            Bytes stale(64, 0);
            stale[1] = CORSAIR_V2_CMD_GET;
            stale[3] = CORSAIR_V2_MODE_HW;
            dev.replies.push_back(stale);
        }
    });

    CHECK(CountSetHardware(dev) == 3);
    CHECK(dev.mode == CORSAIR_V2_MODE_HW);
}

static void TestTriesAreLimitedWithoutReadback()
{
    hid_device_ dev;
    HandBackMs(dev, NO_LIMIT, [&dev]{ dev.refuse_mode_get = true; });

    CHECK(CountSetHardware(dev) == CORSAIR_V2_HAND_BACK_TRIES);
}

static void TestFailedWriteIsRetried()
{
    hid_device_ dev;
    HandBackMs(dev, NO_LIMIT, [&dev]{ dev.fail_writes = 2; });

    CHECK(dev.mode == CORSAIR_V2_MODE_HW);
}

static void TestUnpluggedKeyboardStopsAfterItsTries()
{
    hid_device_ dev;
    HandBackMs(dev, NO_LIMIT, [&dev]{ dev.fail_writes = 1000; });

    CHECK(CountSetHardware(dev) == CORSAIR_V2_HAND_BACK_TRIES);
}

static void TestSilentKeyboardStaysInsideTheLimit()
{
    hid_device_ dev;
    int ms = HandBackMs(dev, CORSAIR_V2_HAND_BACK_LIMIT, [&dev]{ dev.silent = true; dev.replies.clear(); });

    CHECK(CountSetHardware(dev) >= 1);
    CHECK(CountSetHardware(dev) <= CORSAIR_V2_HAND_BACK_TRIES);
    CHECK(ms < CORSAIR_V2_HAND_BACK_LIMIT + SLACK_MS);
}

/*---------------------------------------------------------*\
| A write that blocks past the whole limit: the hardware    |
| mode command still goes out, once, and nothing after it   |
\*---------------------------------------------------------*/
static void TestBlockedWriteStillSendsTheCommandOnce()
{
    hid_device_ dev;
    HandBackMs(dev, 50, [&dev]{ dev.write_ms = 80; });

    CHECK(CountSetHardware(dev) == 1);
    CHECK(dev.sent.size() == 2);
    CHECK(dev.mode == CORSAIR_V2_MODE_HW);
}

/*---------------------------------------------------------*\
| Every other device in the list still sends its one        |
| command and nothing else, on both controller classes      |
\*---------------------------------------------------------*/
static void TestOtherDevicesSendOneCommand()
{
    int checked = 0;

    for(unsigned int i = 0; i < CORSAIR_V2_DEVICE_COUNT; i++)
    {
        uint16_t pid = corsair_v2_device_list[i]->pid;

        if(pid == CORSAIR_K70_CORE_SE_RGB_PID)
        {
            continue;
        }

        for(int software = 0; software < 2; software++)
        {
            hid_device_                     dev;
            CorsairPeripheralV2Controller*  controller;

            if(software)
            {
                controller = new CorsairPeripheralV2SWController(&dev, "mock", "Corsair", 0x1B1C, pid);
            }
            else
            {
                controller = new CorsairPeripheralV2HWController(&dev, "mock", "Corsair", 0x1B1C, pid);
            }

            dev.sent.clear();
            delete controller;

            CHECK(dev.sent.size() == 1);
            CHECK(dev.sent.size() == 1 && IsSetHardware(dev.sent[0]));
            checked++;
        }
    }

    CHECK(checked > 0);
}

/*---------------------------------------------------------*\
| The real device call thread and keepalive thread, with a  |
| client queueing frames until the delete: nothing but the  |
| hand-back may follow its first packet                     |
\*---------------------------------------------------------*/
static void TestNoFrameAfterTheHandBack()
{
    int late_frames     = 0;
    int streamed        = 0;

    for(int round = 0; round < 25; round++)
    {
        hid_device_                 dev;
        RGBController_CorsairV2HW*  device = new RGBController_CorsairV2HW(new CorsairPeripheralV2HWController(&dev, "mock", "Corsair K70 Core SE RGB", 0x1B1C, CORSAIR_K70_CORE_SE_RGB_PID));

        {
            std::lock_guard<std::mutex> lock(dev.mutex);
            dev.sent.clear();
        }

        for(int frame = 0; frame < 20 + round; frame++)
        {
            device->UpdateLEDs();
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }

        device->UpdateLEDs();
        delete device;

        std::vector<Bytes>::iterator first = std::find_if(dev.sent.begin(), dev.sent.end(), IsGetMode);

        streamed       += (int)std::count_if(dev.sent.begin(), dev.sent.end(), [](const Bytes& packet){ return(packet[2] == CORSAIR_V2_CMD_BLK_W1); });
        late_frames    += (int)std::count_if(first, dev.sent.end(), [](const Bytes& packet){ return(!IsGetMode(packet) && !IsSetHardware(packet)); });

        CHECK(first != dev.sent.end());
        CHECK(dev.mode == CORSAIR_V2_MODE_HW);
        CHECK(dev.writes_closed == 0);
    }

    CHECK(streamed > 0);
    CHECK(late_frames == 0);
}

int main()
{
    TestConfirmedAfterTwoTries();
    TestIgnoredCommandIsRepeated();
    TestModeThatDoesNotHoldIsRepeated();
    TestStaleRepliesAreNotTheAnswer();
    TestTriesAreLimitedWithoutReadback();
    TestFailedWriteIsRetried();
    TestUnpluggedKeyboardStopsAfterItsTries();
    TestSilentKeyboardStaysInsideTheLimit();
    TestBlockedWriteStillSendsTheCommandOnce();
    TestOtherDevicesSendOneCommand();
    TestNoFrameAfterTheHandBack();

    if(failures)
    {
        printf("%d failure(s)\n", failures);
        return(1);
    }

    printf("all Corsair V2 hand-back tests passed\n");
    return(0);
}
